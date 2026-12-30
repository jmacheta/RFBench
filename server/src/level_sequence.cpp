// K = dBm - dBFS. The input level never exceeds the limit, the generator ends switched off and both devices get their
// settings back.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <deque>
#include <format>
#include <iterator>
#include <map>
#include <utility>
#include <variant>

#include "jobs_internal.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/measure/deembed.hpp"
#include "rfbench/transport/contract.hpp"
#include "tone_calls_internal.hpp"

namespace rfbench::server {
namespace {

constexpr double default_settle_ms = 300;
constexpr double no_level = 200;            // dBm, beyond any generator
constexpr double start_input_dbm = -50;     // where the automatic level begins
constexpr double level_step_db = 10;        // of the automatic level and of the linearity check
constexpr double required_snr_db = 20;      // a tone below this above the noise is too weak
constexpr double clipped_dbfs = -3;         // a tone above this is taken as clipped
constexpr double tone_seen_db = 10;         // the rise when the output is switched on
constexpr double linearity_db = 1.5;        // how far a level step may read off
constexpr double refine_db = 0.5;           // a midpoint further from the line between its neighbours splits again
constexpr double narrowest_interval = 1.02; // as a ratio of its ends
constexpr double lowest_default_hz = 1e6;
constexpr double frequency_tolerance = 1e-6;
constexpr int level_tries = 8;
constexpr std::size_t max_gain_values = 9;
constexpr std::size_t spread_gain_values = 7;

using Table = std::vector<std::pair<double, double>>;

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

// None outside the table and where it gives no number.
std::optional<double> loss_at(Table const &loss, double freq_hz) RFBENCH_PRE(!loss.empty()) {
  auto const out = loss.size() == 1 ? std::optional<double>{loss.front().second} : measure::interpolate(loss, freq_hz, true);
  return out.has_value() && std::isfinite(*out) ? out : std::nullopt;
}

double smallest_loss(Table const &loss) RFBENCH_PRE(!loss.empty()) {
  return std::ranges::min(loss, {}, [](auto const &point) { return point.second; }).second;
}

// loss_db, a table loss = [[Hz, dB], ...], or loss_s2p, a Touchstone file.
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
    auto const bytes = file_of(*file);
    if(!bytes.has_value() || bytes->size() > max_file_bytes) {
      return std::unexpected("loss_s2p is not a file");
    }
    auto const points = measure::parse_touchstone(to_string(*bytes), 2);
    if(!points.has_value()) {
      return std::unexpected("loss_s2p: " + points.error());
    }
    for(auto const &point : *points) {
      // interpolation over log has no 0 Hz
      if(points->size() == 1 || point.f > 0) {
        out.emplace_back(point.f, -20 * std::log10(std::abs(point.s[1])));
      }
    }
    if(points->size() > 1 && out.size() < 2) {
      out.clear(); // one point left would hold everywhere
    }
  }
  bool const ascending = std::ranges::adjacent_find(out, [](auto const &low, auto const &high) { return !(low.first < high.first); }) == out.end();
  if(out.empty() || !ascending || (out.size() > 1 && !(out.front().first > 0)) ||
     !std::ranges::all_of(out, [](auto const &point) { return std::isfinite(point.first) && std::isfinite(point.second); })) {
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
  out.gain_points = std::min(out.gain_points, out.max_gain_points);
  out.points = std::min(out.points, out.max_points);
  out.settle = std::chrono::milliseconds{static_cast<int>(number("settle_ms", 0, longest_settle_ms).value_or(default_settle_ms))};
  if(!problem.empty()) {
    return std::unexpected(problem);
  }
  if(hand && (!out.start_hz.has_value() || !out.stop_hz.has_value())) {
    return std::unexpected("start_hz and stop_hz are needed with a generator set by hand");
  }
  return out;
}

// All of a short list, else some spread over the range.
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

class DeviceManager::Impl::LevelSequence {
public:
  LevelSequence(DeviceManager::Impl &manager, std::shared_ptr<Job> run, JobCalls::Entry sdr, JobCalls::Entry generator, LevelReceiver receiver,
                LevelRequest request, double limit_dbm)
      : tone(manager, std::move(run), std::move(sdr), std::move(generator), std::move(receiver), request.settle), request(std::move(request)),
        limit_dbm(limit_dbm) {}

  void operator()();

private:
  // At a level the receiver takes, or why there is none.
  struct Probe {
    double peak = 0;
    double level = 0; // the generator's
    std::string flag; // "" when usable
  };

  Result<nlohmann::json> calibrate();
  Result<void> prepare();
  Result<void> choose_range();
  Result<void> check_tone();
  Result<void> measure_points();
  Result<std::optional<double>> measure_point(double freq_hz);
  Result<void> measure_gains();
  // None where the reference reading fails.
  Result<std::vector<measure::GainTable>> measure_gains_at(double freq_hz);
  Result<void> measure_element(double freq_hz, device::Parameter const &gain, Probe const &reference);
  Result<nlohmann::json> save();

  // The level the generator really has, or nothing when it does not reach the frequency.
  Result<std::optional<double>> set_generator(double freq_hz, double level);
  Result<std::optional<double>> prompt(double freq_hz, double level, bool output);
  Result<void> set_output(double freq_hz, double level, bool enabled);
  Result<Probe> probe(double freq_hz, double level);
  [[nodiscard]] double highest_level(double freq_hz) const;
  void progress(std::string const &note, nlohmann::json point = {});

  ToneCalls tone;
  LevelRequest request;
  double limit_dbm;

  std::pair<double, double> range{0, 0};                     // of the calibration
  std::pair<double, double> levels{-no_level, no_level / 2}; // of the generator
  std::optional<double> last_hz;                             // where the generator is
  std::optional<double> level_now;                           // the last level asked of it
  double linear_up_to = no_level;                            // dBm, above this the generator or the receiver compresses
  std::optional<std::tuple<double, double, bool>> prompted;
  std::vector<measure::LevelPoint> points;
  std::vector<measure::GainTable> gains;
  nlohmann::json skipped = nlohmann::json::array();
  std::size_t steps_done = 0;
  std::size_t steps = 1;
};

void DeviceManager::Impl::LevelSequence::progress(std::string const &note, nlohmann::json point) {
  constexpr double almost = 0.99;
  double const fraction = std::min(almost, static_cast<double>(steps_done) / static_cast<double>(steps));
  nlohmann::json params{{"operation", tone.calls.run->operation}, {"fraction", fraction}, {"note", note}};
  if(!point.is_null()) {
    params["point"] = std::move(point);
  }
  tone.calls.tell_client("operation.progress", std::move(params));
}

// The range asked for, or all the generator and the receiver share.
Result<void> DeviceManager::Impl::LevelSequence::choose_range() {
  constexpr double unbounded = 1e12;
  std::pair<double, double> shared{0, unbounded};
  {
    device::Lock const lock{tone.calls.manager.mutex};
    if(auto const *const tune = device::find_parameter(tone.sdr->cache.schema.parameters, tone.receiver.tune); tune != nullptr) {
      shared = limits_of(*tune, shared.first, shared.second);
    }
  }
  if(!tone.source.output.empty()) {
    auto const offered = limits_of(tone.source.frequency, 0, unbounded);
    shared = {std::max(shared.first, offered.first), std::min(shared.second, offered.second)};
    levels = limits_of(tone.source.level, levels.first, levels.second);
  }
  range = {request.start_hz.value_or(std::max(shared.first, lowest_default_hz)), request.stop_hz.value_or(shared.second)};
  if(range.first >= range.second || range.first < shared.first || range.second > shared.second || range.second >= unbounded) {
    return failed(Code::invalid_argument, std::format("the range must lie within {:g} to {:g} Hz", shared.first, shared.second));
  }
  if(!loss_at(request.loss, range.first).has_value() || !loss_at(request.loss, range.second).has_value()) {
    return failed(Code::invalid_argument, "the loss table does not cover the range");
  }
  double loss = smallest_loss(request.loss);
  if(!(levels.first - loss <= limit_dbm)) {
    return failed(Code::invalid_argument,
                  std::format("the generator's lowest {:g} dBm less {:g} dB of loss is above the {:g} dBm limit: add attenuation", levels.first, loss,
                              limit_dbm));
  }
  return {};
}

Result<void> DeviceManager::Impl::LevelSequence::prepare() {
  if(tone.generator != nullptr) {
    if(auto const done = tone.prepare_generator(); !done) {
      return done;
    }
  }
  if(auto const done = tone.prepare_receiver(request.gain); !done) {
    return done;
  }
  return choose_range();
}

// Keeps the input at the limit also while the frequency changes from the last one.
double DeviceManager::Impl::LevelSequence::highest_level(double freq_hz) const {
  double const loss = loss_at(request.loss, freq_hz).value_or(smallest_loss(request.loss));
  double const before = last_hz.has_value() ? loss_at(request.loss, *last_hz).value_or(loss) : loss;
  return std::min({levels.second, linear_up_to, limit_dbm + std::min(loss, before)});
}

// Waits for calibration.level.continue; the same setting is asked once.
Result<std::optional<double>> DeviceManager::Impl::LevelSequence::prompt(double freq_hz, double level, bool output) {
  auto const asked = std::tuple{freq_hz, level, output};
  if(prompted == asked) {
    return std::optional<double>{level_now.value_or(level)};
  }
  {
    device::Lock const lock{tone.calls.manager.mutex};
    device::Lock const run_lock{tone.calls.run->mutex};
    tone.calls.run->prompting = true;
    tone.calls.run->answered_level_dbm.reset();
    if(auto const client = tone.calls.manager.clients.find(tone.calls.run->client); client != tone.calls.manager.clients.end()) {
      client->second->queue->push_text(
          event("calibration.level.prompt",
                {{"operation", tone.calls.run->operation}, {"frequency_hz", freq_hz}, {"level_dbm", level}, {"output", output}}));
    }
  }
  device::Lock lock{tone.calls.run->mutex};
  tone.calls.run->changed.wait(
      lock, [&]() RFBENCH_REQUIRES(tone.calls.run->mutex) { return !tone.calls.run->prompting || tone.calls.stopped_locked().has_value(); });
  if(auto error = tone.calls.stopped_locked(); error.has_value()) {
    return std::unexpected(std::move(*error));
  }
  prompted = asked;
  double const set = tone.calls.run->answered_level_dbm.value_or(level);
  if(output && !(set - loss_at(request.loss, freq_hz).value_or(smallest_loss(request.loss)) <= limit_dbm)) {
    return failed(Code::invalid_argument, std::format("{:g} dBm from the generator is above the input limit: switch it off", set));
  }
  return std::optional<double>{set};
}

Result<std::optional<double>> DeviceManager::Impl::LevelSequence::set_generator(double freq_hz, double level) {
  level = std::min(level, highest_level(freq_hz));
  if(tone.generator == nullptr) {
    auto set = prompt(freq_hz, level, true);
    if(set && set->has_value()) {
      level_now = *set;
    }
    return set;
  }
  // What the generator reads back is what counts.
  if(auto const written =
         tone.calls.write(tone.generator, {{tone.source.level.id, Value{level}}, {tone.source.frequency.id, Value{freq_hz}}}, Accept::coerced);
     !written) {
    return std::unexpected(written.error());
  }
  auto const has_hz = tone.read_number(tone.generator, tone.source.frequency.id);
  if(!has_hz) {
    return std::unexpected(has_hz.error());
  }
  auto const has_level = tone.read_number(tone.generator, tone.source.level.id);
  if(!has_level) {
    return std::unexpected(has_level.error());
  }
  last_hz = *has_hz;
  if(!(*has_level - loss_at(request.loss, *has_hz).value_or(smallest_loss(request.loss)) <= limit_dbm)) {
    return failed(Code::device_error, std::format("the generator set {:g} dBm, above the input limit", *has_level));
  }
  if(std::abs(*has_hz - freq_hz) > freq_hz * frequency_tolerance) {
    return std::optional<double>{};
  }
  level_now = *has_level;
  return std::optional<double>{*has_level};
}

Result<void> DeviceManager::Impl::LevelSequence::set_output(double freq_hz, double level, bool enabled) {
  if(tone.generator == nullptr) {
    auto const done = prompt(freq_hz, level, enabled);
    return done ? Result<void>{} : std::unexpected(done.error());
  }
  return taken(tone.calls.write(tone.generator, {{tone.source.output, Value{enabled}}}, Accept::exact));
}

// The level is lowered while the receiver clips, raised while the tone is in the noise.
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
    auto const now = tone.reading(freq_hz);
    if(!now) {
      return std::unexpected(now.error());
    }
    bool const clipped = now->clipped || now->raw_peak > clipped_dbfs;
    bool const weak = now->raw_peak - now->floor < required_snr_db;
    if(!clipped && !weak) {
      return Probe{.peak = now->raw_peak, .level = **set, .flag = ""};
    }
    flag = clipped ? "clipped" : "weak";
    double const next = std::min(std::max(level + (clipped ? -level_step_db : level_step_db), levels.first), highest_level(freq_hz));
    if(std::abs(next - **set) < frequency_tolerance) {
      break;
    }
    level = next;
  }
  return Probe{.peak = 0, .level = level, .flag = flag};
}

// It arrives when it rises as the output is switched on.
Result<void> DeviceManager::Impl::LevelSequence::check_tone() {
  double const freq_hz = std::sqrt(range.first * range.second);
  progress("checking that the tone arrives");
  if(auto const tuned = tone.tune(freq_hz); !tuned) {
    return tuned;
  }
  double level = std::min(request.level_dbm.value_or(start_input_dbm + loss_at(request.loss, freq_hz).value_or(0)), highest_level(freq_hz));
  level = std::max(level, levels.first);
  std::optional<double> off;
  double enabled = 0;
  for(double const tried : {level, std::max(level, highest_level(freq_hz))}) {
    if(tone.generator != nullptr) {
      if(auto const set = set_generator(freq_hz, tried); !set) {
        return std::unexpected(set.error());
      }
    }
    if(auto const done = set_output(freq_hz, tried, false); !done) {
      return done;
    }
    auto const quiet = tone.reading(freq_hz);
    if(!quiet) {
      return std::unexpected(quiet.error());
    }
    off = quiet->raw_peak;
    if(auto const done = set_output(freq_hz, tried, true); !done) {
      return done;
    }
    auto const heard = tone.reading(freq_hz);
    if(!heard) {
      return std::unexpected(heard.error());
    }
    enabled = heard->raw_peak;
    if(enabled - *off >= tone_seen_db) {
      level_now = tried;
      return {};
    }
  }
  return failed(Code::device_error, std::format("no tone arrives at the input: check the cable and the input (output on {:.1f} dBFS, off {:.1f} dBFS "
                                                "at {:g} Hz)",
                                                enabled, off.value_or(0), freq_hz));
}

// The linearity is checked where the server drives the generator. K, or nothing.
Result<std::optional<double>> DeviceManager::Impl::LevelSequence::measure_point(double freq_hz) {
  if(auto const tuned = tone.tune(freq_hz); !tuned) {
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
  while(tone.generator != nullptr && taken.level - level_step_db >= levels.first) {
    auto const lower = set_generator(freq_hz, taken.level - level_step_db);
    if(!lower) {
      return std::unexpected(lower.error());
    }
    auto const now = tone.reading(freq_hz);
    if(!now) {
      return std::unexpected(now.error());
    }
    if(!lower->has_value() || now->raw_peak - now->floor < tone_seen_db) {
      break;
    }
    linear = std::abs((taken.peak - now->raw_peak) - (taken.level - **lower)) <= linearity_db;
    if(linear || now->raw_peak - now->floor < required_snr_db) {
      break;
    }
    taken = {.peak = now->raw_peak, .level = **lower, .flag = ""};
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
  auto const grid = measure::log_grid(range.first, range.second, request.points);
  steps = request.max_points + (request.gain_points * tone.receiver.gains.size());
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
    return failed(Code::device_error, "fewer than two points could be measured: " + device::json_text(skipped));
  }
  return {};
}

// The others stay at the reference.
Result<void> DeviceManager::Impl::LevelSequence::measure_element(double freq_hz, device::Parameter const &gain, Probe const &reference) {
  double const set = tone.input.gains.at(gain.id);
  measure::GainTable table{.element = gain.id, .hz = freq_hz, .steps = {{set, 0}}};
  for(double const value : gain_values(gain)) {
    if(auto const written = tone.calls.write(tone.sdr, {{gain.id, Value{value}}}, Accept::coerced); !written) {
      return taken(written);
    }
    auto const taken = tone.read_number(tone.sdr, gain.id);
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
  return taken(tone.calls.write(tone.sdr, {{gain.id, Value{set}}}, Accept::coerced));
}

Result<std::vector<measure::GainTable>> DeviceManager::Impl::LevelSequence::measure_gains_at(double freq_hz) {
  if(auto const tuned = tone.tune(freq_hz); !tuned) {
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
  for(auto const &gain : tone.receiver.gains) {
    if(!tone.input.gains.contains(gain.id)) {
      continue;
    }
    if(auto const done = measure_element(freq_hz, gain, *reference); !done) {
      return std::unexpected(done.error());
    }
  }
  linear_up_to = ceiling;
  return std::vector<measure::GainTable>(gains.begin() + static_cast<std::ptrdiff_t>(before), gains.end());
}

// A grid, then the midpoints, and on where one lies off the line between its neighbours, the worst first, until the limit.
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
  device::Lock const lock{tone.calls.manager.mutex};
  std::string const key = level_key(tone.sdr->serial, tone.sdr->address);
  measure::LevelCalibration calibration;
  if(auto held = read_level(key, request.name); held.has_value()) {
    calibration = std::move(*held); // the other receivers and antennas stay
  }
  std::erase_if(calibration.curves,
                [&](measure::LevelCurve const &curve) { return curve.receiver == tone.input.receiver && curve.antenna == tone.input.antenna; });
  calibration.curves.push_back(
      {.receiver = tone.input.receiver, .antenna = tone.input.antenna, .reference = tone.input.gains, .points = points, .gains = gains});
  calibration.name = request.name;
  calibration.time = device::format_iso_utc(std::chrono::system_clock::now());
  calibration.source = tone.generator == nullptr ? "generator set by hand" : "generator " + tone.generator->label;
  if(auto const written = write_level(key, calibration); !written.has_value()) {
    return failed(Code::device_error, written.error());
  }
  nlohmann::json result = level_summary(calibration);
  result["skipped"] = skipped;
  if(tone.sdr->ready()) {
    tone.calls.manager.activate_level(*tone.sdr, std::make_shared<measure::LevelCalibration const>(std::move(calibration)));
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

void DeviceManager::Impl::LevelSequence::operator()() {
  auto result = JobCalls::guarded([this] { return calibrate(); });
  std::string const problem = tone.restore();
  tone.calls.finish(std::move(result), problem, {tone.sdr, tone.generator});
}

Answer DeviceManager::Impl::level_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  auto receiver = LevelReceiver::of(entry->cache.schema);
  if(!receiver.has_value()) {
    return refused("unsupported", entry->id + " has no IQ stream with a center it can tune");
  }
  auto request = parse_level_request(params);
  if(!request.has_value()) {
    return refused("bad_request", request.error());
  }
  if(level_input(*receiver, entry->cache.values).both) {
    return refused("bad_request", "set the receiver to one channel first");
  }
  double limit = input_limit_dbm;
  if(auto const *const damage = device::find_tagged(entry->cache.schema.parameters, "device.max_input_level"); damage != nullptr) {
    if(auto const value = number_in(entry->cache.values, damage->id); value.has_value()) {
      limit = std::min(limit, *value - damage_margin_db);
    }
  }
  double const loss = smallest_loss(request->loss);
  if(request->level_dbm.has_value() && !(*request->level_dbm - loss <= limit)) {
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
    if(generator == entry || !generates(generator->cache.schema)) {
      return refused("unsupported", generator->id + " is not a generator");
    }
    if(auto why = occupied(*generator); why.has_value()) {
      return std::unexpected(std::move(*why));
    }
  }
  auto run = new_job(client, entry, {.kind = "calibration", .stream = receiver->stream}, generator);
  // The thread needs the mutex for its first event, so the answer is queued before that.
  jobs.emplace_back(run, std::jthread{LevelSequence{*this, run, entry, generator, std::move(*receiver), std::move(*request), limit}});
  return nlohmann::json{{"operation", run->operation}};
}

} // namespace rfbench::server
