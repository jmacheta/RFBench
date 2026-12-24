// The thread of one level calibration: it tunes the receiver to a tone of known level, from a generator it drives or one
// the operator sets, reads the tone off the IQ stream and keeps K = dBm - dBFS over frequency and over the gain steps.
// The input level never exceeds the limit, the generator ends switched off and both devices get their settings back.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <deque>
#include <format>
#include <iterator>
#include <map>
#include <mutex>
#include <utility>
#include <variant>

#include "level_internal.hpp"
#include "rfbench/measure/deembed.hpp"
#include "rfbench/measure/spectrum.hpp"

namespace rfbench::server {
namespace {

// The highest level into the receiver, and how far below its damage level.
constexpr double default_settle_ms = 300;
constexpr double no_level = 200; // dBm, beyond any generator
constexpr double input_limit_dbm = -20;
constexpr double damage_margin_db = 20;
constexpr double start_input_dbm = -50;     // where the automatic level begins
constexpr double level_step_db = 10;        // of the automatic level and of the linearity check
constexpr double required_snr_db = 20;      // a tone below this above the noise is too weak
constexpr double clipped_dbfs = -3;         // a tone above this is taken as clipped
constexpr double tone_seen_db = 10;         // the rise when the output is switched on
constexpr double linearity_db = 1.5;        // how far a level step may read off
constexpr double refine_db = 0.5;           // a midpoint further from the line between its neighbours splits again
constexpr double narrowest_interval = 1.02; // as a ratio of its ends
constexpr double lowest_default_hz = 1e6;
constexpr double span_hz = 4e6; // what the receiver is set to for the calibration
constexpr double frequency_tolerance = 1e-6;
constexpr int level_tries = 8;
constexpr int tune_tries = 3;
constexpr std::size_t spectra = 3; // per reading, after one that is dropped
constexpr auto reading_timeout = std::chrono::seconds(5);
constexpr std::size_t max_gain_values = 9;
constexpr std::size_t spread_gain_values = 7;

using Table = std::vector<std::pair<double, double>>;

// The request of calibration.level.run.
struct LevelRequest {
  std::string name;
  std::string generator; // a device id, "" for one the operator sets
  Table loss;            // Hz, dB between the generator and the receiver; one point: the same everywhere
  std::optional<double> start_hz;
  std::optional<double> stop_hz;
  std::optional<double> gain;
  std::optional<double> level_dbm;
  std::size_t points = 0;
  std::size_t max_points = 0;
  std::size_t gain_points = 0;     // frequencies the gain steps start at
  std::size_t max_gain_points = 0; // with the midpoints added where they miss
  std::chrono::milliseconds settle{300};
  bool check = false; // only whether the tone arrives: nothing is measured or saved
};

std::optional<double> loss_at(Table const &loss, double freq_hz) {
  return loss.size() == 1 ? std::optional<double>{loss.front().second} : measure::interpolate(loss, freq_hz, true);
}

double smallest_loss(Table const &loss) {
  return std::ranges::min(loss, {}, [](auto const &point) { return point.second; }).second;
}

// The loss a request names: loss_db, a table loss = [[Hz, dB], ...], or loss_s2p, a Touchstone file.
std::expected<Table, std::string> loss_of(nlohmann::json const &params) {
  Table out;
  if(auto const one = params.find("loss_db"); one != params.end() && one->is_number()) {
    out.emplace_back(0.0, one->get<double>());
  } else if(auto const table = params.find("loss"); table != params.end() && table->is_array()) {
    for(auto const &point : *table) {
      if(!point.is_array() || point.size() != 2 || !point[0].is_number() || !point[1].is_number()) {
        return std::unexpected("loss is not a list of [Hz, dB]");
      }
      out.emplace_back(point[0].get<double>(), point[1].get<double>());
    }
  } else if(auto const file = params.find("loss_s2p"); file != params.end()) {
    auto const decoded = device::value_from_json(*file, device::Type::bytes);
    if(!decoded.has_value() || std::get<device::Bytes>(*decoded).size() > max_file_bytes) {
      return std::unexpected("loss_s2p is not a file");
    }
    std::string text;
    std::ranges::transform(std::get<device::Bytes>(*decoded), std::back_inserter(text), [](std::byte byte) { return static_cast<char>(byte); });
    auto const points = measure::parse_s2p(text);
    if(!points.has_value()) {
      return std::unexpected("loss_s2p: " + points.error());
    }
    for(auto const &point : *points) {
      out.emplace_back(point.f, -20 * std::log10(std::abs(point.s[1])));
    }
  }
  if(out.empty() || !std::ranges::is_sorted(out, {}, [](auto const &point) { return point.first; }) ||
     !std::ranges::all_of(out, [](auto const &point) { return std::isfinite(point.second); })) {
    return std::unexpected("there is no loss between generator and receiver: loss_db, loss or loss_s2p (0 for none)");
  }
  return out;
}

std::expected<LevelRequest, std::string> parse_level_request(nlohmann::json const &params) {
  constexpr std::size_t auto_points = 15;
  constexpr std::size_t auto_max = 40;
  constexpr std::size_t hand_points = 8;
  constexpr std::size_t hand_max = 12;
  constexpr std::size_t auto_gain_points = 5;
  constexpr std::size_t auto_gain_max = 13;
  constexpr std::size_t hand_gain_points = 3; // every value of every element is one more setting by hand
  constexpr double most_points = 200;
  constexpr double most_gain_points = 50;
  constexpr double longest_settle_ms = 10000;
  LevelRequest out;
  auto const name = params.find("name");
  if(name == params.end() || !name->is_string() || !valid_level_name(name->get<std::string>())) {
    return std::unexpected("name is not 1-64 letters, digits, spaces, '_', '.' or '-'");
  }
  out.name = name->get<std::string>();
  auto const generator = params.find("generator");
  if(generator == params.end() || !generator->is_string()) {
    return std::unexpected("there is no generator: a device or \"manual\"");
  }
  out.generator = *generator == "manual" ? std::string{} : generator->get<std::string>();
  auto loss = loss_of(params);
  if(!loss.has_value()) {
    return std::unexpected(loss.error());
  }
  out.loss = std::move(*loss);
  std::string problem;
  auto const number = [&](char const *key, double low, double high) -> std::optional<double> {
    auto const found = params.find(key);
    if(found == params.end()) {
      return std::nullopt;
    }
    if(!found->is_number() || found->get<double>() < low || found->get<double>() > high) {
      problem = std::string{key} + " is out of range";
      return std::nullopt;
    }
    return found->get<double>();
  };
  constexpr double any = 1e12;
  out.start_hz = number("start_hz", 1, any);
  out.stop_hz = number("stop_hz", 1, any);
  out.gain = number("gain", -any, any);
  out.level_dbm = number("level_dbm", -any, any);
  out.check = params.contains("check") && params["check"] == true;
  bool const hand = out.generator.empty();
  out.points = static_cast<std::size_t>(number("points", 2, most_points).value_or(hand ? hand_points : auto_points));
  out.max_points = static_cast<std::size_t>(number("max_points", 2, most_points).value_or(hand ? hand_max : auto_max));
  out.gain_points = static_cast<std::size_t>(number("gain_points", 0, most_gain_points).value_or(hand ? hand_gain_points : auto_gain_points));
  out.max_gain_points =
      static_cast<std::size_t>(number("max_gain_points", 0, most_gain_points)
                                   .value_or(static_cast<double>(hand ? out.gain_points : std::max(out.gain_points, auto_gain_max))));
  out.settle = std::chrono::milliseconds{static_cast<int>(number("settle_ms", 0, longest_settle_ms).value_or(default_settle_ms))};
  if(!problem.empty()) {
    return std::unexpected(problem);
  }
  if(hand && (!out.start_hz.has_value() || !out.stop_hz.has_value())) {
    return std::unexpected("start_hz and stop_hz are needed with a generator set by hand");
  }
  return out;
}

// The generator's parameters by their tags, and its mode choice that brings them.
struct Generator {
  device::Parameter frequency;
  device::Parameter level;
  std::string output;

  static std::optional<Generator> of(device::Schema const &schema) {
    auto const *const frequency = device::find_tagged(schema.parameters, "generator.frequency");
    auto const *const level = device::find_tagged(schema.parameters, "generator.level");
    auto const *const output = device::find_tagged(schema.parameters, "generator.output");
    if(frequency == nullptr || level == nullptr || output == nullptr) {
      return std::nullopt;
    }
    return Generator{.frequency = *frequency, .level = *level, .output = output->id};
  }

  // The device.mode parameter that has a generator choice, or null.
  static device::Parameter const *mode_of(device::Schema const &schema) {
    auto const *const mode = device::find_tagged(schema.parameters, "device.mode");
    bool const offers = mode != nullptr && std::ranges::contains(mode->choices, std::string{"generator"}, &device::Choice::id);
    return offers ? mode : nullptr;
  }
};

std::pair<double, double> limits_of(device::Parameter const &parameter, double low, double high) {
  if(!parameter.ranges.empty()) {
    low = std::ranges::min(parameter.ranges, {}, &device::Range::min).min;
    high = std::ranges::max(parameter.ranges, {}, &device::Range::max).max;
  }
  return {low, high};
}

// The values of a gain element worth measuring: all of a short list, else some spread over its range.
std::vector<double> gain_values(device::Parameter const &gain) {
  if(!gain.allowed.empty() && gain.allowed.size() <= max_gain_values) {
    return gain.allowed;
  }
  auto const [low, high] = limits_of(gain, 0, 0);
  double const step = gain.ranges.empty() ? 0 : gain.ranges.front().step;
  std::size_t count = spread_gain_values;
  if(step > 0 && ((high - low) / step) + 1 <= static_cast<double>(max_gain_values)) {
    count = static_cast<std::size_t>(std::llround((high - low) / step)) + 1;
  }
  std::vector<double> out;
  for(std::size_t const index : iota(std::size_t{0}, count)) {
    out.push_back(count < 2 ? low : low + ((high - low) * static_cast<double>(index) / static_cast<double>(count - 1)));
  }
  return out;
}

} // namespace

class DeviceManager::Impl::LevelSequence : private DeviceManager::Impl::RunCalls {
public:
  LevelSequence(DeviceManager::Impl &manager, std::shared_ptr<CalibrationRun> run, Entry sdr, Entry generator, LevelReceiver receiver,
                LevelRequest request, double limit_dbm)
      : RunCalls(manager, std::move(run)), sdr(std::move(sdr)), generator(std::move(generator)), receiver(std::move(receiver)),
        request(std::move(request)), limit_dbm(limit_dbm) {}

  // Runs the operation, restores both devices and reports the end.
  void operator()();

private:
  // One reading of the tone.
  struct Reading {
    double peak = 0;
    double floor = 0;
    bool clipped = false;
  };
  // A reading at a level the receiver takes, or why there is none.
  struct Probe {
    double peak = 0;
    double level = 0; // the generator's
    std::string flag; // "" when usable
  };

  Result<nlohmann::json> calibrate();
  Result<void> prepare();
  Result<void> prepare_generator();
  Result<void> prepare_receiver();
  Result<void> choose_range();
  Result<void> check_tone();
  Result<void> measure_points();
  Result<std::optional<double>> measure_point(double freq_hz);
  Result<void> measure_gains();
  // The gain tables at one frequency, none where the reference reading fails.
  Result<std::vector<measure::GainTable>> measure_gains_at(double freq_hz);
  Result<void> measure_element(double freq_hz, device::Parameter const &gain, Probe const &reference);
  Result<nlohmann::json> save();
  [[nodiscard]] std::string restore();

  Result<void> apply(Entry const &entry, Values changes, bool restoring = false);
  Result<double> read_number(Entry const &entry, std::string const &id);
  Result<void> sleep(std::chrono::milliseconds duration);
  Result<void> tune(double freq_hz);
  // The level the generator really has, or nothing when it does not reach the frequency.
  Result<std::optional<double>> set_generator(double freq_hz, double level);
  Result<std::optional<double>> prompt(double freq_hz, double level, bool output);
  Result<void> set_output(double freq_hz, double level, bool enabled);
  Result<Reading> reading(double freq_hz);
  Result<Probe> probe(double freq_hz, double level);
  [[nodiscard]] double highest_level(double freq_hz) const;
  void progress(std::string const &note, nlohmann::json point = {});

  Entry sdr;
  Entry generator; // null: the operator sets it
  LevelReceiver receiver;
  LevelRequest request;
  double limit_dbm;

  Generator source; // without an output until the generator is prepared
  Values sdr_before;
  Values generator_before;
  std::optional<std::pair<std::string, Value>> mode_before;
  bool generator_touched = false;
  std::pair<double, double> range{0, 0};                     // of the calibration
  std::pair<double, double> levels{-no_level, no_level / 2}; // of the generator
  std::optional<double> last_hz;                             // where the generator is
  std::optional<double> level_now;                           // the last level asked of it
  double linear_up_to = no_level;                            // dBm, above this the generator or the receiver compresses
  std::optional<std::tuple<double, double, bool>> prompted;
  double rate = 0;
  LevelInput input;
  std::vector<measure::LevelPoint> points;
  std::vector<measure::GainTable> gains;
  nlohmann::json skipped = nlohmann::json::array();
  std::size_t steps_done = 0;
  std::size_t steps = 1;
};

// A write the device may coerce, but must not reject.
Result<void> DeviceManager::Impl::LevelSequence::apply(Entry const &entry, Values changes, bool restoring) {
  auto report = call<device::WriteReport>(entry, restoring,
                                          [&](device::DeviceRunner &runner, auto done) { runner.write(std::move(changes), std::move(done)); });
  if(!report) {
    return std::unexpected(report.error());
  }
  for(auto const &result : report->results) {
    if(result.outcome == device::Outcome::rejected) {
      return failed(Code::device_error, entry->id + " did not take " + result.id + ": " + result.message);
    }
  }
  return {};
}

Result<double> DeviceManager::Impl::LevelSequence::read_number(Entry const &entry, std::string const &id) {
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

Result<void> DeviceManager::Impl::LevelSequence::sleep(std::chrono::milliseconds duration) {
  std::unique_lock lock{run->mutex};
  run->changed.wait_for(lock, duration, [&] { return stopped_locked().has_value(); });
  if(auto error = stopped_locked(); error.has_value()) {
    return std::unexpected(std::move(*error));
  }
  return {};
}

void DeviceManager::Impl::LevelSequence::progress(std::string const &note, nlohmann::json point) {
  constexpr double almost = 0.99;
  double const fraction = std::min(almost, static_cast<double>(steps_done) / static_cast<double>(steps));
  nlohmann::json params{{"operation", run->operation}, {"fraction", fraction}, {"note", note}};
  if(!point.is_null()) {
    params["point"] = std::move(point);
  }
  std::scoped_lock const lock{manager.mutex};
  if(auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
    client->second->queue->push_text(event("operation.progress", std::move(params)));
  }
}

// The generator in its generator mode, switched off, its settings remembered.
Result<void> DeviceManager::Impl::LevelSequence::prepare_generator() {
  device::Parameter mode;
  {
    std::scoped_lock const lock{manager.mutex};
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
    std::scoped_lock const lock{manager.mutex};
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

// The receiver's settings remembered, then a narrow span, a manual gain and the reference gain.
Result<void> DeviceManager::Impl::LevelSequence::prepare_receiver() {
  std::vector<device::Id> ids{receiver.tune};
  std::string agc;
  std::string continuous;
  {
    std::scoped_lock const lock{manager.mutex};
    if(auto const *const found = device::find_parameter(sdr->cache.schema.parameters, "agc.mode"); found != nullptr) {
      agc = found->id;
    }
    if(auto const *const found = device::find_tagged(sdr->cache.schema.parameters, "spectrum.continuous"); found != nullptr) {
      continuous = found->id;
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
  for(std::string const &id : {agc, continuous}) {
    if(!id.empty()) {
      ids.push_back(id);
    }
  }
  auto held = read(sdr, ids);
  if(!held) {
    return std::unexpected(held.error());
  }
  for(auto const &id : ids) {
    if(auto const *const value = device::find_value(*held, id); value != nullptr && !std::holds_alternative<std::monostate>(*value)) {
      sdr_before.emplace_back(id, *value);
    }
  }
  Values settings;
  if(!agc.empty()) {
    settings.emplace_back(agc, Value{std::string{"manual"}});
  }
  if(!continuous.empty()) {
    settings.emplace_back(continuous, Value{true});
  }
  if(!receiver.span.empty()) {
    settings.emplace_back(receiver.span, Value{span_hz});
  }
  if(request.gain.has_value() && !receiver.gains.empty()) {
    settings.emplace_back(receiver.overall.empty() ? receiver.gains.front().id : receiver.overall, Value{*request.gain});
  }
  if(auto const written = apply(sdr, std::move(settings)); !written) {
    return written;
  }
  std::vector<device::Id> named{"receiver", "antenna"};
  for(auto const &gain : receiver.gains) {
    named.push_back(gain.id);
  }
  {
    std::scoped_lock const lock{manager.mutex};
    std::erase_if(named, [&](auto const &id) { return device::find_parameter(sdr->cache.schema.parameters, id) == nullptr; });
  }
  auto const set = read(sdr, named);
  if(!set) {
    return std::unexpected(set.error());
  }
  input = level_input(receiver, *set);
  return {};
}

// The range asked for, or all the generator and the receiver share.
Result<void> DeviceManager::Impl::LevelSequence::choose_range() {
  constexpr double unbounded = 1e12;
  std::pair<double, double> shared{0, unbounded};
  {
    std::scoped_lock const lock{manager.mutex};
    if(auto const *const tune = device::find_parameter(sdr->cache.schema.parameters, receiver.tune); tune != nullptr) {
      shared = limits_of(*tune, shared.first, shared.second);
    }
  }
  if(!source.output.empty()) {
    auto const offered = limits_of(source.frequency, 0, unbounded);
    shared = {std::max(shared.first, offered.first), std::min(shared.second, offered.second)};
    levels = limits_of(source.level, levels.first, levels.second);
  }
  range = {request.start_hz.value_or(std::max(shared.first, lowest_default_hz)), request.stop_hz.value_or(shared.second)};
  if(range.first >= range.second || range.first < shared.first || range.second > shared.second || range.second >= unbounded) {
    return failed(Code::invalid_argument, std::format("the range must lie within {:g} to {:g} Hz", shared.first, shared.second));
  }
  if(!loss_at(request.loss, range.first).has_value() || !loss_at(request.loss, range.second).has_value()) {
    return failed(Code::invalid_argument, "the loss table does not cover the range");
  }
  double loss = smallest_loss(request.loss);
  if(levels.first - loss > limit_dbm) {
    return failed(Code::invalid_argument,
                  std::format("the generator's lowest {:g} dBm less {:g} dB of loss is above the {:g} dBm limit: add attenuation", levels.first, loss,
                              limit_dbm));
  }
  return {};
}

Result<void> DeviceManager::Impl::LevelSequence::prepare() {
  if(generator != nullptr) {
    if(auto const done = prepare_generator(); !done) {
      return done;
    }
  }
  if(auto const done = prepare_receiver(); !done) {
    return done;
  }
  return choose_range();
}

// The receiver's center a quarter of its rate away from the tone, clear of the offset spike at the center.
Result<void> DeviceManager::Impl::LevelSequence::tune(double freq_hz) {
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
    std::scoped_lock const lock{manager.mutex};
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

// The highest generator level that keeps the input at the limit, also while the frequency changes from the last one.
double DeviceManager::Impl::LevelSequence::highest_level(double freq_hz) const {
  double const loss = loss_at(request.loss, freq_hz).value_or(smallest_loss(request.loss));
  double const before = last_hz.has_value() ? loss_at(request.loss, *last_hz).value_or(loss) : loss;
  return std::min({levels.second, linear_up_to, limit_dbm + std::min(loss, before)});
}

// Asks the operator to set the generator and waits for calibration.level.continue; the same setting is asked once.
Result<std::optional<double>> DeviceManager::Impl::LevelSequence::prompt(double freq_hz, double level, bool output) {
  auto const asked = std::tuple{freq_hz, level, output};
  if(prompted == asked) {
    return std::optional<double>{level_now.value_or(level)};
  }
  {
    std::scoped_lock const lock{manager.mutex, run->mutex};
    run->prompting = true;
    run->answered_level_dbm.reset();
    if(auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
      client->second->queue->push_text(
          event("calibration.level.prompt", {{"operation", run->operation}, {"frequency_hz", freq_hz}, {"level_dbm", level}, {"output", output}}));
    }
  }
  std::unique_lock lock{run->mutex};
  run->changed.wait(lock, [&] { return !run->prompting || stopped_locked().has_value(); });
  if(auto error = stopped_locked(); error.has_value()) {
    return std::unexpected(std::move(*error));
  }
  prompted = asked;
  double const set = run->answered_level_dbm.value_or(level);
  if(output && set - loss_at(request.loss, freq_hz).value_or(0) > limit_dbm) {
    return failed(Code::invalid_argument, std::format("{:g} dBm from the generator is above the input limit: switch it off", set));
  }
  return std::optional<double>{set};
}

Result<std::optional<double>> DeviceManager::Impl::LevelSequence::set_generator(double freq_hz, double level) {
  level = std::min(level, highest_level(freq_hz));
  if(generator == nullptr) {
    auto set = prompt(freq_hz, level, true);
    if(set && set->has_value()) {
      level_now = *set;
    }
    return set;
  }
  // Read back every write: what the generator has is what counts.
  if(auto const written = apply(generator, {{source.level.id, Value{level}}, {source.frequency.id, Value{freq_hz}}}); !written) {
    return std::unexpected(written.error());
  }
  auto const has_hz = read_number(generator, source.frequency.id);
  if(!has_hz) {
    return std::unexpected(has_hz.error());
  }
  auto const has_level = read_number(generator, source.level.id);
  if(!has_level) {
    return std::unexpected(has_level.error());
  }
  last_hz = *has_hz;
  if(*has_level - loss_at(request.loss, *has_hz).value_or(smallest_loss(request.loss)) > limit_dbm) {
    return failed(Code::device_error, std::format("the generator set {:g} dBm, above the input limit", *has_level));
  }
  if(std::abs(*has_hz - freq_hz) > freq_hz * frequency_tolerance) {
    return std::optional<double>{};
  }
  level_now = *has_level;
  return std::optional<double>{*has_level};
}

Result<void> DeviceManager::Impl::LevelSequence::set_output(double freq_hz, double level, bool enabled) {
  if(generator == nullptr) {
    auto const done = prompt(freq_hz, level, enabled);
    return done ? Result<void>{} : std::unexpected(done.error());
  }
  return write(generator, {{source.output, Value{enabled}}});
}

// The tone as the IQ stream reads it once everything has settled: the median of some spectra through a flat top window,
// which reads a tone's level wherever it lies between two bins.
Result<DeviceManager::Impl::LevelSequence::Reading> DeviceManager::Impl::LevelSequence::reading(double freq_hz) {
  if(auto const waited = sleep(request.settle); !waited) {
    return std::unexpected(waited.error());
  }
  std::shared_ptr<device::Schema const> schema;
  std::uint64_t sequence = 0;
  {
    std::scoped_lock const lock{manager.mutex};
    schema = sdr->cache.schema_of_iq;
    sequence = sdr->cache.settings_sequence;
  }
  {
    std::scoped_lock const lock{run->mutex};
    run->frames.clear();
  }
  measure::IqSpectrum spectrum{{.rbw = 0, .window = measure::SpectrumWindow::flat_top, .detector = measure::SpectrumDetector::average}};
  std::vector<double> peaks;
  std::vector<double> floors;
  bool dropped = false;
  bool clipped = false;
  auto const deadline = std::chrono::steady_clock::now() + reading_timeout;
  constexpr double window_part = 32;
  while(peaks.size() < spectra) {
    std::deque<std::shared_ptr<device::Frame const>> blocks;
    {
      std::unique_lock lock{run->mutex};
      if(!run->changed.wait_until(lock, deadline, [&] { return !run->frames.empty() || stopped_locked().has_value(); })) {
        return failed(Code::timeout, sdr->id + " delivered no IQ samples");
      }
      if(auto error = stopped_locked(); error.has_value()) {
        return std::unexpected(std::move(*error));
      }
      blocks.swap(run->frames);
    }
    for(auto const &block : blocks) {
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
        } else {
          return failed(Code::device_error, "the received band does not hold the tone's frequency");
        }
      }
    }
  }
  std::ranges::sort(peaks);
  std::ranges::sort(floors);
  return Reading{.peak = peaks[peaks.size() / 2], .floor = floors[floors.size() / 2], .clipped = clipped};
}

// A reading at a level the receiver takes: lowered while it clips, raised while the tone is in the noise.
Result<DeviceManager::Impl::LevelSequence::Probe> DeviceManager::Impl::LevelSequence::probe(double freq_hz, double level) {
  std::string flag = "weak";
  for(int attempt = 0; attempt < level_tries; ++attempt) {
    auto const set = set_generator(freq_hz, level);
    if(!set) {
      return std::unexpected(set.error());
    }
    if(!set->has_value()) {
      return Probe{.peak = 0, .level = level, .flag = "frequency"};
    }
    auto const now = reading(freq_hz);
    if(!now) {
      return std::unexpected(now.error());
    }
    bool const clipped = now->clipped || now->peak > clipped_dbfs;
    bool const weak = now->peak - now->floor < required_snr_db;
    if(!clipped && !weak) {
      return Probe{.peak = now->peak, .level = **set, .flag = ""};
    }
    flag = clipped ? "clipped" : "weak";
    double const next = std::clamp(level + (clipped ? -level_step_db : level_step_db), levels.first, highest_level(freq_hz));
    if(std::abs(next - **set) < frequency_tolerance) {
      break;
    }
    level = next;
  }
  return Probe{.peak = 0, .level = level, .flag = flag};
}

// Whether the tone arrives at all: it rises when the output is switched on.
Result<void> DeviceManager::Impl::LevelSequence::check_tone() {
  double const freq_hz = std::sqrt(range.first * range.second);
  progress("checking that the tone arrives");
  if(auto const tuned = tune(freq_hz); !tuned) {
    return tuned;
  }
  double level = std::min(request.level_dbm.value_or(start_input_dbm + loss_at(request.loss, freq_hz).value_or(0)), highest_level(freq_hz));
  level = std::max(level, levels.first);
  std::optional<double> off;
  double enabled = 0;
  for(double const tried : {level, std::max(level, highest_level(freq_hz))}) {
    if(generator != nullptr) {
      if(auto const set = set_generator(freq_hz, tried); !set) {
        return std::unexpected(set.error());
      }
    }
    if(auto const done = set_output(freq_hz, tried, false); !done) {
      return done;
    }
    auto const quiet = reading(freq_hz);
    if(!quiet) {
      return std::unexpected(quiet.error());
    }
    off = quiet->peak;
    if(auto const done = set_output(freq_hz, tried, true); !done) {
      return done;
    }
    auto const heard = reading(freq_hz);
    if(!heard) {
      return std::unexpected(heard.error());
    }
    enabled = heard->peak;
    if(enabled - *off >= tone_seen_db) {
      level_now = tried;
      return {};
    }
  }
  return failed(Code::device_error, std::format("no tone arrives at the input: check the cable and the input (output on {:.1f} dBFS, off {:.1f} dBFS "
                                                "at {:g} Hz)",
                                                enabled, off.value_or(0), freq_hz));
}

// One point of the curve, with its linearity checked where the server drives the generator; K, or nothing.
Result<std::optional<double>> DeviceManager::Impl::LevelSequence::measure_point(double freq_hz) {
  if(auto const tuned = tune(freq_hz); !tuned) {
    return std::unexpected(tuned.error());
  }
  double const loss = loss_at(request.loss, freq_hz).value_or(0);
  auto const found = probe(freq_hz, std::max(level_now.value_or(start_input_dbm + loss), levels.first));
  if(!found) {
    return std::unexpected(found.error());
  }
  ++steps_done;
  if(!found->flag.empty()) {
    skipped.push_back({{"hz", freq_hz}, {"why", found->flag}});
    progress(std::format("{:g} MHz: {}", freq_hz / 1e6, found->flag), {{"hz", freq_hz}, {"flags", {found->flag}}});
    return std::optional<double>{};
  }
  Probe taken = *found;
  bool linear = true;
  // A step down must read as that step: where it does not, the higher level compresses and the lower one counts.
  while(generator != nullptr && taken.level - level_step_db >= levels.first) {
    auto const lower = set_generator(freq_hz, taken.level - level_step_db);
    if(!lower) {
      return std::unexpected(lower.error());
    }
    auto const now = reading(freq_hz);
    if(!now) {
      return std::unexpected(now.error());
    }
    if(!lower->has_value() || now->peak - now->floor < tone_seen_db) {
      break;
    }
    linear = std::abs((taken.peak - now->peak) - (taken.level - **lower)) <= linearity_db;
    if(linear || now->peak - now->floor < required_snr_db) {
      break;
    }
    taken = {.peak = now->peak, .level = **lower, .flag = ""};
  }
  // Only a lower level confirmed linear bounds the later points: a spur that never follows the generator does not.
  if(!linear) {
    taken = *found;
  } else if(taken.level < found->level) {
    linear_up_to = std::min(linear_up_to, taken.level);
  }
  level_now = taken.level;
  measure::LevelPoint point{.hz = freq_hz, .k_db = taken.level - loss - taken.peak, .flags = {}};
  if(!linear) {
    point.flags.emplace_back("nonlinear");
  }
  double const k_db = point.k_db;
  progress(std::format("{:g} MHz: K {:.1f} dB", freq_hz / 1e6, k_db), {{"hz", freq_hz}, {"k_db", k_db}, {"flags", point.flags}});
  points.insert(std::ranges::upper_bound(points, freq_hz, {}, &measure::LevelPoint::hz), std::move(point));
  return std::optional<double>{k_db};
}

// The grid, then midpoints where the line between two points misses, until the point limit.
Result<void> DeviceManager::Impl::LevelSequence::measure_points() {
  auto const grid = measure::log_grid(range.first, range.second, std::min(request.points, request.max_points));
  steps = request.max_points + (std::min(request.gain_points, request.max_gain_points) * receiver.gains.size());
  std::deque<std::pair<std::pair<double, double>, std::pair<double, double>>> intervals; // (Hz, K) at both ends
  std::optional<std::pair<double, double>> last;
  for(double const freq_hz : grid) {
    auto const k_db = measure_point(freq_hz);
    if(!k_db) {
      return std::unexpected(k_db.error());
    }
    if(k_db->has_value()) {
      if(last.has_value()) {
        intervals.emplace_back(*last, std::pair{freq_hz, **k_db});
      }
      last = std::pair{freq_hz, **k_db};
    }
  }
  std::size_t tried = grid.size();
  while(!intervals.empty() && tried < request.max_points) {
    auto const [low, high] = intervals.front();
    intervals.pop_front();
    if(high.first / low.first < narrowest_interval) {
      continue;
    }
    double const middle = std::sqrt(low.first * high.first);
    auto const k_db = measure_point(middle);
    if(!k_db) {
      return std::unexpected(k_db.error());
    }
    ++tried;
    if(k_db->has_value() && std::abs(**k_db - ((low.second + high.second) / 2)) > refine_db) {
      intervals.emplace_back(low, std::pair{middle, **k_db});
      intervals.emplace_back(std::pair{middle, **k_db}, high);
    }
  }
  if(points.size() < 2) {
    return failed(Code::device_error, "fewer than two points could be measured: " + skipped.dump());
  }
  return {};
}

// One element stepped with the others at the reference: how far each value moves the reading.
Result<void> DeviceManager::Impl::LevelSequence::measure_element(double freq_hz, device::Parameter const &gain, Probe const &reference) {
  double const set = input.gains.at(gain.id);
  measure::GainTable table{.element = gain.id, .hz = freq_hz, .steps = {{set, 0}}};
  for(double const value : gain_values(gain)) {
    if(auto const written = apply(sdr, {{gain.id, Value{value}}}); !written) {
      return written;
    }
    auto const taken = read_number(sdr, gain.id);
    if(!taken) {
      return std::unexpected(taken.error());
    }
    if(std::ranges::contains(table.steps, *taken, [](auto const &step) { return step.first; })) {
      continue;
    }
    auto const found = probe(freq_hz, std::max(reference.level - (*taken - set), levels.first));
    if(!found) {
      return std::unexpected(found.error());
    }
    if(found->flag.empty()) {
      table.steps.emplace_back(*taken, (found->peak - found->level) - (reference.peak - reference.level));
    } else {
      skipped.push_back({{"hz", freq_hz}, {"element", gain.id}, {"value", *taken}, {"why", found->flag}});
    }
  }
  std::ranges::sort(table.steps);
  gains.push_back(std::move(table));
  ++steps_done;
  progress(std::format("{:g} MHz: gain steps of {}", freq_hz / 1e6, gain.id));
  return apply(sdr, {{gain.id, Value{set}}});
}

Result<std::vector<measure::GainTable>> DeviceManager::Impl::LevelSequence::measure_gains_at(double freq_hz) {
  if(auto const tuned = tune(freq_hz); !tuned) {
    return std::unexpected(tuned.error());
  }
  double const loss = loss_at(request.loss, freq_hz).value_or(0);
  auto const reference = probe(freq_hz, std::max(level_now.value_or(start_input_dbm + loss), levels.first));
  if(!reference) {
    return std::unexpected(reference.error());
  }
  std::size_t const before = gains.size();
  if(!reference->flag.empty()) {
    skipped.push_back({{"hz", freq_hz}, {"why", reference->flag}});
    return std::vector<measure::GainTable>{};
  }
  // Never above the reference's level: a step made up by a stronger generator would hide its compression.
  double const ceiling = std::exchange(linear_up_to, std::min(linear_up_to, reference->level));
  for(auto const &gain : receiver.gains) {
    if(!input.gains.contains(gain.id)) {
      continue;
    }
    if(auto const done = measure_element(freq_hz, gain, *reference); !done) {
      return std::unexpected(done.error());
    }
  }
  linear_up_to = ceiling;
  return std::vector<measure::GainTable>(gains.begin() + static_cast<std::ptrdiff_t>(before), gains.end());
}

// The steps over a grid, then at the midpoints, and on where a midpoint lies off the line between its neighbours, the
// worst first, until the limit.
Result<void> DeviceManager::Impl::LevelSequence::measure_gains() {
  std::vector<double> usable;
  for(auto const &point : points) {
    if(point.flags.empty()) {
      usable.push_back(point.hz);
    }
  }
  if(request.gain_points == 0 || usable.empty()) {
    return {};
  }
  using Measured = std::pair<double, std::vector<measure::GainTable>>;
  std::multimap<double, std::pair<Measured, Measured>, std::greater<>> intervals; // by how far the one around them missed
  std::optional<Measured> last;
  auto const grid = measure::log_grid(usable.front(), usable.back(), request.gain_points);
  for(double const freq_hz : grid) {
    auto tables = measure_gains_at(freq_hz);
    if(!tables) {
      return std::unexpected(tables.error());
    }
    Measured now{freq_hz, std::move(*tables)};
    if(!now.second.empty()) {
      if(last.has_value()) {
        intervals.emplace(no_level, std::pair{*last, now});
      }
      last = std::move(now);
    }
  }
  for(std::size_t tried = grid.size(); !intervals.empty() && tried < request.max_gain_points; ++tried) {
    auto const [low, high] = std::move(intervals.begin()->second);
    intervals.erase(intervals.begin());
    if(high.first / low.first < narrowest_interval) {
      continue;
    }
    auto tables = measure_gains_at(std::sqrt(low.first * high.first));
    if(!tables) {
      return std::unexpected(tables.error());
    }
    Measured const middle{std::sqrt(low.first * high.first), std::move(*tables)};
    double const miss = measure::gain_miss(low.second, middle.second, high.second);
    if(miss > refine_db) {
      intervals.emplace(miss, std::pair{low, middle});
      intervals.emplace(miss, std::pair{middle, high});
    }
  }
  // the interpolation over the frequency reads them in ascending order
  std::ranges::stable_sort(gains, {}, &measure::GainTable::hz);
  return {};
}

Result<nlohmann::json> DeviceManager::Impl::LevelSequence::save() {
  std::scoped_lock const lock{manager.mutex};
  std::string const key = level_key(sdr->serial, sdr->address);
  measure::LevelCalibration calibration;
  if(auto held = read_level(key, request.name); held.has_value()) {
    calibration = std::move(*held); // the other receivers and antennas stay
  }
  std::erase_if(calibration.curves,
                [&](measure::LevelCurve const &curve) { return curve.receiver == input.receiver && curve.antenna == input.antenna; });
  calibration.curves.push_back({.receiver = input.receiver, .antenna = input.antenna, .reference = input.gains, .points = points, .gains = gains});
  calibration.name = request.name;
  calibration.time = device::format_iso_utc(std::chrono::system_clock::now());
  calibration.source = generator == nullptr ? "generator set by hand" : "generator " + generator->label;
  if(auto const written = write_level(key, calibration); !written.has_value()) {
    return failed(Code::device_error, written.error());
  }
  nlohmann::json result = level_summary(calibration);
  result["skipped"] = skipped;
  if(sdr->ready()) {
    manager.activate_level(*sdr, std::make_shared<measure::LevelCalibration const>(std::move(calibration)));
  }
  return result;
}

Result<nlohmann::json> DeviceManager::Impl::LevelSequence::calibrate() {
  if(auto const done = prepare(); !done) {
    return std::unexpected(done.error());
  }
  if(auto const done = check_tone(); !done) {
    return std::unexpected(done.error());
  }
  if(request.check) {
    return nlohmann::json{{"tone", true}};
  }
  if(auto const done = measure_points(); !done) {
    return std::unexpected(done.error());
  }
  if(auto const done = measure_gains(); !done) {
    return std::unexpected(done.error());
  }
  return save();
}

// The generator off and as it was, the receiver as it was. A lost device is skipped.
// Returns what could not be restored, empty when both are back.
std::string DeviceManager::Impl::LevelSequence::restore() {
  std::string problem;
  auto const report = [&](Result<void> const &done) {
    if(!done && done.error().code != Code::disconnected) {
      logging::server_log(device::Level::warning, "calibration " + run->operation + ": restoring: " + done.error().message);
      problem += (problem.empty() ? "" : "; ") + done.error().message;
    }
  };
  // The restoring calls must run although the run was cancelled or the other device is gone.
  {
    std::scoped_lock const lock{run->mutex};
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

void DeviceManager::Impl::LevelSequence::operator()() {
  auto result = calibrate();
  std::string const problem = restore();
  nlohmann::json done{{"operation", run->operation}};
  if(result) {
    done["result"] = std::move(*result);
  } else {
    done["error"] = device::to_json(result.error());
  }
  if(!problem.empty()) {
    done["restore_problem"] = problem;
  }
  logging::server_log(result ? device::Level::info : device::Level::warning,
                      "calibration " + run->operation + ": " + (result ? "done" : result.error().message));
  {
    std::scoped_lock const lock{manager.mutex};
    for(auto const &entry : {sdr, generator}) {
      if(entry != nullptr && entry->calibrating == run) {
        entry->calibrating.reset();
      }
    }
    if(sdr->runner != nullptr && !sdr->dead) {
      sdr->runner->unwatch();
    }
    manager.operations.erase(run->operation);
    if(auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
      client->second->queue->push_text(event("operation.done", std::move(done)));
    }
  }
  run->finished = true;
}

// calibration.level.run: checks the request and the generator and starts the thread.
Answer DeviceManager::Impl::level_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  auto receiver = LevelReceiver::of(entry->cache.schema);
  if(!receiver.has_value()) {
    return refused("unsupported", entry->id + " has no IQ stream with a center it can tune");
  }
  auto request = parse_level_request(params);
  if(!request.has_value()) {
    return refused("bad_request", request.error());
  }
  if(level_input(*receiver, entry->cache.values).receiver == "both") {
    return refused("bad_request", "set the receiver to one channel first");
  }
  double limit = input_limit_dbm;
  if(auto const *const damage = device::find_tagged(entry->cache.schema.parameters, "device.max_input_level"); damage != nullptr) {
    if(auto const value = number_in(entry->cache.values, damage->id); value.has_value()) {
      limit = std::min(limit, *value - damage_margin_db);
    }
  }
  double const loss = smallest_loss(request->loss);
  if(request->level_dbm.has_value() && *request->level_dbm - loss > limit) {
    return refused("bad_request",
                   std::format("{:g} dBm less {:g} dB of loss is above the {:g} dBm the input may see", *request->level_dbm, loss, limit));
  }
  std::shared_ptr<DeviceEntry> generator;
  if(!request->generator.empty()) {
    auto const found = find_entry(request->generator);
    if(!found.has_value()) {
      return std::unexpected(found.error());
    }
    generator = *found;
    if(generator == entry || (!Generator::of(generator->cache.schema).has_value() && Generator::mode_of(generator->cache.schema) == nullptr)) {
      return refused("unsupported", generator->id + " is not a generator");
    }
    if(generator->calibrating != nullptr) {
      return refused("busy", generator->id + " is in use by a calibration");
    }
  }
  auto run = new_run(client, entry);
  {
    std::scoped_lock const lock{run->mutex};
    run->stream = receiver->stream;
  }
  if(generator != nullptr) {
    generator->calibrating = run;
  }
  // The thread needs the mutex for its first event, so the answer is queued before that.
  calibrations.emplace_back(run, std::jthread{LevelSequence{*this, run, entry, generator, std::move(*receiver), std::move(*request), limit}});
  return nlohmann::json{{"operation", run->operation}};
}

} // namespace rfbench::server
