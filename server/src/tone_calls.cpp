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

Values known(Values const &held, std::vector<device::Id> const &ids) {
  Values out;
  for(auto const &id : ids) {
    if(auto const *const value = device::find_value(held, id); value != nullptr && !std::holds_alternative<std::monostate>(*value)) {
      out.emplace_back(id, *value);
    }
  }
  return out;
}

} // namespace

Result<double> DeviceManager::Impl::ToneCalls::read_number(Entry const &entry, std::string const &id) {
  auto const values = read(entry, {id});
  if(!values) {
    return std::unexpected(values.error());
  }
  auto const number = number_in(*values, id);
  if(!number.has_value()) {
    return failed(Code::device_error, entry->id + " does not say its " + id);
  }
  return *number;
}

Result<void> DeviceManager::Impl::ToneCalls::sleep(std::chrono::milliseconds duration) {
  device::Lock lock{run->mutex};
  run->changed.wait_for(lock, duration, [&]() RFBENCH_REQUIRES(run->mutex) { return stopped_locked().has_value(); });
  if(auto error = stopped_locked(); error.has_value()) {
    return std::unexpected(std::move(*error));
  }
  return {};
}

// Switched off, its settings remembered.
Result<void> DeviceManager::Impl::ToneCalls::prepare_generator() {
  device::Parameter mode;
  {
    device::Lock const lock{manager.mutex};
    source = Generator::of(generator->cache.schema).value_or(Generator{});
    if(auto const *const found = Generator::mode_of(generator->cache.schema); source.output.empty() && found != nullptr) {
      mode = *found;
    }
  }
  if(source.output.empty()) {
    auto const held = read(generator, {mode.id});
    if(!held) {
      return std::unexpected(held.error());
    }
    // A device that cannot say its mode yet goes back to its first one, the measuring mode.
    Value const *const before = device::find_value(*held, mode.id);
    bool const known = before != nullptr && !std::holds_alternative<std::monostate>(*before);
    mode_before = std::pair{mode.id, known ? *before : Value{mode.choices.front().id}};
    if(auto const written = write(generator, {{mode.id, Value{std::string{"generator"}}}}); !written) {
      return written;
    }
    device::Lock const lock{manager.mutex};
    source = Generator::of(generator->cache.schema).value_or(Generator{});
  }
  if(source.output.empty()) {
    return failed(Code::unsupported, generator->id + " has no generator");
  }
  generator_touched = true;
  if(auto const off = write(generator, {{source.output, Value{false}}}); !off) {
    return off;
  }
  auto held = read(generator, {source.level.id, source.frequency.id});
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
    device::Lock const lock{manager.mutex};
    if(auto const *const found = device::find_tagged(sdr->cache.schema.parameters, "iq.agc"); found != nullptr) {
      if(auto const manual = std::ranges::find(found->choices, std::string{"manual"}, &device::Choice::tag_value); manual != found->choices.end()) {
        agc = std::pair{found->id, manual->id};
      }
    }
    if(auto const *const found = device::find_tagged(sdr->cache.schema.parameters, "spectrum.continuous"); found != nullptr) {
      continuous = found->id;
    }
    // a trace the device averages or holds does not follow the tone
    if(auto const *const found = device::find_tagged(sdr->cache.schema.parameters, "spectrum.trace_mode"); receiver.sweeps() && writable(found)) {
      if(auto const plain = std::ranges::find(found->choices, std::string{"clear_write"}, &device::Choice::tag_value);
         plain != found->choices.end()) {
        trace_mode = std::pair{found->id, plain->id};
      }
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
  auto held = read(sdr, ids);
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
  if(auto const written = apply(sdr, std::move(settings)); !written) {
    return written;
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
  auto const set = read(sdr, named);
  if(!set) {
    return std::unexpected(set.error());
  }
  input = level_input(receiver, *set);
  return {};
}

// The center goes a quarter of the rate away from the tone, clear of the offset spike.
Result<void> DeviceManager::Impl::ToneCalls::tune(double freq_hz) {
  if(receiver.sweeps()) {
    return apply(sdr, {{receiver.tune, Value{std::max(freq_hz, sweep_span_hz / 2)}}});
  }
  constexpr double quarter = 4;
  if(rate == 0) {
    auto const now = read_number(sdr, receiver.rate);
    if(!now) {
      return std::unexpected(now.error());
    }
    rate = *now;
  }
  double const offset = std::min(rate, span_hz) / quarter;
  double low = 0;
  {
    device::Lock const lock{manager.mutex};
    if(auto const *const parameter = device::find_parameter(sdr->cache.schema.parameters, receiver.tune); parameter != nullptr) {
      low = limits_of(*parameter, 0, 0).first;
    }
  }
  // A receiver's filter tuning fails now and then: the write is tried again.
  Result<void> written;
  for(int attempt = 0; attempt < tune_tries; ++attempt) {
    written = apply(sdr, {{receiver.tune, Value{freq_hz - offset >= low ? freq_hz - offset : freq_hz + offset}}});
    if(written || written.error().code != Code::device_error) {
      break;
    }
  }
  if(!written) {
    return written;
  }
  auto const now = read_number(sdr, receiver.rate);
  if(!now) {
    return std::unexpected(now.error());
  }
  rate = *now;
  return {};
}

// The second sweep after the settling: the first may have begun before it.
Result<DeviceManager::Impl::ToneCalls::Reading> DeviceManager::Impl::ToneCalls::sweep_reading() {
  std::uint64_t sequence = 0;
  auto deadline = std::chrono::steady_clock::now() + call_timeout;
  {
    device::Lock const lock{manager.mutex};
    sequence = sdr->cache.settings_sequence;
    deadline += 2 * running_sweep(*sdr);
  }
  bool dropped = false;
  for(;;) {
    auto const frames = take_frames(deadline, sdr->id + " delivered no sweep");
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
      auto sorted = *levels;
      std::ranges::sort(sorted);
      return Reading{
          .peak = sorted.back(), .floor = sorted[sorted.size() / 2], .clipped = frame->overload, .level = sorted.back(), .unit = channel.unit};
    }
  }
}

// The median of some spectra through a flat top window, which reads a tone's level wherever it lies between two bins.
Result<DeviceManager::Impl::ToneCalls::Reading> DeviceManager::Impl::ToneCalls::reading(double freq_hz) {
  if(auto const waited = sleep(settle); !waited) {
    return std::unexpected(waited.error());
  }
  std::shared_ptr<device::Schema const> schema;
  std::uint64_t sequence = 0;
  {
    device::Lock const lock{manager.mutex};
    schema = sdr->cache.schema_of_iq;
    sequence = sdr->cache.settings_sequence;
  }
  {
    device::Lock const lock{run->mutex};
    run->frames.clear();
  }
  if(receiver.sweeps()) {
    return sweep_reading();
  }
  measure::IqSpectrum spectrum{{.rbw = 0, .window = measure::SpectrumWindow::flat_top, .detector = measure::SpectrumDetector::average}};
  std::vector<double> peaks;
  std::vector<double> floors;
  bool dropped = false;
  bool clipped = false;
  double offset = 0; // of the level calibration
  std::string unit;
  auto const deadline = std::chrono::steady_clock::now() + reading_timeout;
  constexpr double window_part = 32;
  while(peaks.size() < spectra) {
    auto const blocks = take_frames(deadline, sdr->id + " delivered no IQ samples without gaps");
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
        if(auto const tone = measure::find_tone(*frame, 0, freq_hz, rate / window_part); tone.has_value()) {
          peaks.push_back(tone->peak_db);
          floors.push_back(tone->floor_db);
          device::Lock const lock{manager.mutex};
          auto const calibrated = manager.level_frame(*sdr, frame);
          offset = measure::find_tone(*calibrated, 0, freq_hz, rate / window_part).value_or(*tone).peak_db - tone->peak_db;
          unit = calibrated->channels.front().unit;
        } else {
          return failed(Code::device_error, "the received band does not hold the tone's frequency");
        }
      }
    }
  }
  std::ranges::sort(peaks);
  std::ranges::sort(floors);
  double const peak = peaks[peaks.size() / 2];
  return Reading{.peak = peak, .floor = floors[floors.size() / 2], .clipped = clipped, .level = peak + offset, .unit = unit};
}

// A lost device is skipped. Returns what could not be restored.
std::string DeviceManager::Impl::ToneCalls::restore() {
  std::string problem;
  auto const report = [&](Result<void> const &done) {
    if(!done && done.error().code != Code::disconnected) {
      logging::server_log(device::Level::warning, run->kind + " " + run->operation + ": restoring: " + done.error().message);
      problem += (problem.empty() ? "" : "; ") + done.error().message;
    }
  };
  // The restoring calls must run although the run was cancelled or the other device is gone.
  {
    device::Lock const lock{run->mutex};
    run->cancelled = false;
    run->lost.clear();
  }
  if(generator_touched) {
    report(write(generator, {{source.output, Value{false}}}, true));
    if(!generator_before.empty()) {
      report(apply(generator, generator_before, true));
    }
  }
  if(mode_before.has_value()) {
    report(apply(generator, {*mode_before}, true));
  }
  if(!sdr_before.empty()) {
    report(apply(sdr, sdr_before, true));
  }
  return problem;
}

} // namespace rfbench::server
