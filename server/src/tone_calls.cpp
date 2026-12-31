#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/measure/spectrum.hpp"
#include "rfbench/transport/contract.hpp"
#include "tone_calls_internal.hpp"

namespace rfbench::server {
namespace {

constexpr double span_hz = 4e6; // of the receiver
constexpr double sweep_span_hz = 1e6;
constexpr int tune_tries = 3;
constexpr std::size_t spectra = 3; // per reading, after one that is dropped
constexpr auto reading_timeout = std::chrono::seconds(5);
constexpr double window_part = 32; // of the rate: where the tone is looked for
constexpr double quarter = 4;

double median(std::vector<double> values) RFBENCH_PRE(!values.empty()) {
  std::ranges::sort(values);
  return values[values.size() / 2];
}

Values known(Values const &held, std::vector<device::Id> const &ids) {
  Values out;
  for(auto const &id : ids) {
    if(auto const *const value = device::find_value(held, id); value != nullptr && !std::holds_alternative<std::monostate>(*value)) {
      out.emplace_back(id, *value);
    }
  }
  return out;
}

// The id of a writable setting and of its choice with this meaning, "" without.
std::pair<std::string, std::string> choice_of(device::Schema const &schema, std::string_view tag, std::string const &meaning)
    RFBENCH_PRE(!tag.empty() && !meaning.empty()) {
  auto const *const found = device::find_tagged(schema.parameters, tag);
  if(!writable(found)) {
    return {};
  }
  auto const choice = std::ranges::find(found->choices, meaning, &device::Choice::tag_value);
  return choice == found->choices.end() ? std::pair<std::string, std::string>{} : std::pair{found->id, choice->id};
}

} // namespace

Result<double> DeviceManager::Impl::ToneCalls::read_number(Entry const &entry, std::string const &id) {
  auto const values = calls.read(entry, {id});
  if(!values) {
    return std::unexpected(values.error());
  }
  auto const number = number_in(*values, id);
  if(!number.has_value()) {
    return failed(Code::device_error, entry->id + " does not say its " + id);
  }
  return *number;
}

Result<double> DeviceManager::Impl::ToneCalls::read_rate() {
  auto const now = read_number(sdr, receiver.rate);
  if(now && *now <= 0) {
    return failed(Code::device_error, sdr->id + " does not say its " + receiver.rate);
  }
  return now;
}

Result<void> DeviceManager::Impl::ToneCalls::sleep(std::chrono::milliseconds duration) {
  RFBENCH_ASSERT(duration >= std::chrono::milliseconds::zero());
  device::Lock lock{calls.run->mutex};
  calls.run->changed.wait_for(lock, duration, [&]() RFBENCH_REQUIRES(calls.run->mutex) { return calls.stopped_locked().has_value(); });
  if(auto error = calls.stopped_locked(); error.has_value()) {
    return std::unexpected(std::move(*error));
  }
  return {};
}

// Switched off, its settings remembered.
Result<void> DeviceManager::Impl::ToneCalls::prepare_generator() {
  RFBENCH_ASSERT(generator != nullptr);
  device::Parameter mode;
  {
    device::Lock const lock{calls.manager.mutex};
    source = Generator::of(generator->cache.schema).value_or(Generator{});
    if(auto const *const found = Generator::mode_of(generator->cache.schema); source.output.empty() && found != nullptr) {
      mode = *found;
    }
  }
  if(source.output.empty() && mode.id.empty()) {
    return failed(Code::unsupported, generator->id + " has no generator"); // the schema changed since the request
  }
  if(source.output.empty()) {
    auto const held = calls.read(generator, {mode.id});
    if(!held) {
      return std::unexpected(held.error());
    }
    // A device that cannot say its mode yet goes back to its first one, the measuring mode.
    Value const *const before = device::find_value(*held, mode.id);
    bool const known = before != nullptr && !std::holds_alternative<std::monostate>(*before);
    mode_before = std::pair{mode.id, known ? *before : Value{mode.choices.front().id}};
    if(auto const written = calls.write(generator, {{mode.id, Value{std::string{"generator"}}}}, Accept::exact); !written) {
      return taken(written);
    }
    device::Lock const lock{calls.manager.mutex};
    source = Generator::of(generator->cache.schema).value_or(Generator{});
  }
  if(source.output.empty()) {
    return failed(Code::unsupported, generator->id + " has no generator");
  }
  generator_touched = true;
  if(auto const off = calls.write(generator, {{source.output, Value{false}}}, Accept::exact); !off) {
    return taken(off);
  }
  auto held = calls.read(generator, {source.level.id, source.frequency.id});
  if(!held) {
    return std::unexpected(held.error());
  }
  generator_before = std::move(*held);
  // what the device cannot say (never written) cannot be written back
  std::erase_if(generator_before, [](auto const &one) { return std::holds_alternative<std::monostate>(one.second); });
  return {};
}

// A narrow span, a manual gain and the reference gain, once the receiver's settings are remembered.
Result<void> DeviceManager::Impl::ToneCalls::prepare_receiver(std::optional<double> gain) {
  std::vector<device::Id> ids{receiver.tune};
  std::pair<std::string, std::string> agc; // and its manual choice
  std::string continuous;
  std::pair<std::string, std::string> trace_mode; // and its plain choice
  {
    device::Lock const lock{calls.manager.mutex};
    agc = choice_of(sdr->cache.schema, "iq.agc", "manual");
    if(auto const *const found = device::find_tagged(sdr->cache.schema.parameters, "spectrum.continuous"); found != nullptr) {
      continuous = found->id;
    }
    // a trace the device averages or holds does not follow the tone
    if(receiver.sweeps()) {
      trace_mode = choice_of(sdr->cache.schema, "spectrum.trace_mode", "clear_write");
    }
  }
  // the order they are written back in: the whole gain before its parts, the automatic gain last
  for(std::string const &id : {receiver.span, receiver.overall}) {
    if(!id.empty()) {
      ids.push_back(id);
    }
  }
  for(auto const &gain : receiver.gains) {
    ids.push_back(gain.id);
  }
  for(std::string const &id : {trace_mode.first, agc.first, continuous}) {
    if(!id.empty()) {
      ids.push_back(id);
    }
  }
  auto held = calls.read(sdr, ids);
  if(!held) {
    return std::unexpected(held.error());
  }
  sdr_before = known(*held, ids);
  Values settings;
  if(!agc.first.empty()) {
    settings.emplace_back(agc.first, Value{agc.second});
  }
  if(!continuous.empty()) {
    settings.emplace_back(continuous, Value{true});
  }
  if(!receiver.span.empty()) {
    settings.emplace_back(receiver.span, Value{receiver.sweeps() ? sweep_span_hz : span_hz});
  }
  if(!trace_mode.first.empty()) {
    settings.emplace_back(trace_mode.first, Value{trace_mode.second});
  }
  if(gain.has_value() && !receiver.gains.empty()) {
    settings.emplace_back(receiver.overall.empty() ? receiver.gains.front().id : receiver.overall, Value{*gain});
  }
  if(auto const written = calls.write(sdr, std::move(settings), Accept::coerced); !written) {
    return taken(written);
  }
  std::vector<device::Id> named;
  for(std::string const &id : {receiver.select ? receiver.select->id : "", receiver.antenna}) {
    if(!id.empty()) {
      named.push_back(id);
    }
  }
  for(auto const &gain : receiver.gains) {
    named.push_back(gain.id);
  }
  auto const set = calls.read(sdr, named);
  if(!set) {
    return std::unexpected(set.error());
  }
  input = level_input(receiver, *set);
  return {};
}

// The center goes a quarter of the rate away from the tone, clear of the offset spike.
Result<void> DeviceManager::Impl::ToneCalls::tune(double freq_hz) {
  RFBENCH_ASSERT(freq_hz > 0);
  if(receiver.sweeps()) {
    return taken(calls.write(sdr, {{receiver.tune, Value{std::max(freq_hz, sweep_span_hz / 2)}}}, Accept::coerced));
  }
  if(!rate.has_value()) {
    auto const now = read_rate();
    if(!now) {
      return std::unexpected(now.error());
    }
    rate = *now;
  }
  double const offset = std::min(*rate, span_hz) / quarter;
  double low = 0;
  {
    device::Lock const lock{calls.manager.mutex};
    if(auto const *const parameter = device::find_parameter(sdr->cache.schema.parameters, receiver.tune); parameter != nullptr) {
      low = limits_of(*parameter, 0, 0).first;
    }
  }
  // A receiver's filter tuning fails now and then: the write is tried again.
  Result<void> written;
  for(int attempt = 0; attempt < tune_tries; ++attempt) {
    written = taken(calls.write(sdr, {{receiver.tune, Value{freq_hz - offset >= low ? freq_hz - offset : freq_hz + offset}}}, Accept::coerced));
    if(written || written.error().code != Code::device_error) {
      break;
    }
  }
  if(!written) {
    return written;
  }
  auto const now = read_rate();
  if(!now) {
    return std::unexpected(now.error());
  }
  rate = *now;
  return {};
}

// The second sweep after the settling: the first may have begun before it.
Result<DeviceManager::Impl::ToneCalls::Reading> DeviceManager::Impl::ToneCalls::sweep_reading(double freq_hz) {
  std::uint64_t sequence = 0;
  auto deadline = std::chrono::steady_clock::now() + call_timeout;
  {
    device::Lock const lock{calls.manager.mutex};
    sequence = sdr->cache.settings_sequence;
    deadline += 2 * JobCalls::running_sweep(*sdr);
  }
  bool dropped = false;
  for(;;) {
    auto const frames = calls.take_frames(deadline, sdr->id + " delivered no sweep");
    if(!frames) {
      return std::unexpected(frames.error());
    }
    for(auto const &frame : *frames) {
      if(!frame->complete || frame->settings_sequence < sequence || frame->channels.empty() || !std::exchange(dropped, true)) {
        continue;
      }
      auto const &channel = frame->channels.front();
      auto const *const levels = std::get_if<std::vector<float>>(&channel.data);
      if(levels == nullptr || levels->empty() || !channel.unit.starts_with("dB")) {
        return failed(Code::invalid_argument, sdr->id + " delivers no spectrum in dB");
      }
      // only around the tone: the span also holds the line at 0 Hz and whatever else is received
      auto const tone = measure::find_tone(*frame, freq_hz, std::min(sweep_span_hz / 8, freq_hz / 2));
      if(!tone.has_value()) {
        return failed(Code::device_error, "the received band does not hold the tone's frequency");
      }
      return Reading{.raw_peak = tone->peak_db, .floor = tone->floor_db, .clipped = frame->overload, .level = tone->peak_db, .unit = channel.unit};
    }
  }
}

Result<DeviceManager::Impl::ToneCalls::Reading> DeviceManager::Impl::ToneCalls::reading(double freq_hz) {
  RFBENCH_ASSERT(freq_hz > 0 && (receiver.sweeps() || rate.has_value()));
  if(auto const waited = sleep(settle); !waited) {
    return std::unexpected(waited.error());
  }
  {
    device::Lock const lock{calls.run->mutex};
    calls.run->frames.clear();
  }
  return receiver.sweeps() ? sweep_reading(freq_hz) : iq_reading(freq_hz);
}

// The median of some spectra through a flat top window, which reads a tone's level wherever it lies between two bins.
Result<DeviceManager::Impl::ToneCalls::Reading> DeviceManager::Impl::ToneCalls::iq_reading(double freq_hz) {
  RFBENCH_ASSERT(rate.has_value());
  double const window_hz = *rate / window_part;
  std::shared_ptr<device::Schema const> schema;
  std::uint64_t sequence = 0;
  {
    device::Lock const lock{calls.manager.mutex};
    schema = sdr->cache.schema_of_iq;
    sequence = sdr->cache.settings_sequence;
  }
  measure::IqSpectrum spectrum{{.rbw = 0, .window = measure::SpectrumWindow::flat_top, .detector = measure::SpectrumDetector::average}};
  std::vector<double> peaks;
  std::vector<double> floors;
  std::shared_ptr<device::Frame const> last; // the last spectrum read
  double last_peak = 0;
  bool dropped = false;
  bool clipped = false;
  auto const deadline = std::chrono::steady_clock::now() + reading_timeout;
  while(peaks.size() < spectra) {
    auto const blocks = calls.take_frames(deadline, sdr->id + " delivered no IQ samples without gaps");
    if(!blocks) {
      return std::unexpected(blocks.error());
    }
    for(auto const &block : *blocks) {
      if(block->settings_sequence < sequence) {
        continue;
      }
      clipped = clipped || block->overload;
      for(auto const &frame : spectrum.add(*block, *schema)) {
        if(!std::exchange(dropped, true)) {
          continue;
        }
        auto const tone = measure::find_tone(*frame, freq_hz, window_hz);
        if(!tone.has_value()) {
          return failed(Code::device_error, "the received band does not hold the tone's frequency");
        }
        peaks.push_back(tone->peak_db);
        floors.push_back(tone->floor_db);
        last = frame;
        last_peak = tone->peak_db;
      }
    }
  }
  double offset = 0; // of the level calibration
  std::string unit;
  {
    device::Lock const lock{calls.manager.mutex};
    auto const calibrated = calls.manager.level_frame(*sdr, last);
    offset = measure::find_tone(*calibrated, freq_hz, window_hz).transform([&](auto const &tone) { return tone.peak_db - last_peak; }).value_or(0);
    unit = calibrated->channels.front().unit;
  }
  double const peak = median(std::move(peaks));
  return Reading{.raw_peak = peak, .floor = median(std::move(floors)), .clipped = clipped, .level = peak + offset, .unit = unit};
}

// Returns what could not be restored.
std::string DeviceManager::Impl::ToneCalls::restore() {
  return calls.restore_with([&](auto const &report) {
    if(generator_touched) {
      report(calls.write(generator, {{source.output, Value{false}}}, Accept::exact, When::restoring));
      if(!generator_before.empty()) {
        report(calls.write(generator, generator_before, Accept::coerced, When::restoring));
      }
    }
    if(mode_before.has_value()) {
      report(calls.write(generator, {*mode_before}, Accept::coerced, When::restoring));
    }
    if(!sdr_before.empty()) {
      report(calls.write(sdr, sdr_before, Accept::coerced, When::restoring));
    }
  });
}

} // namespace rfbench::server
