// The thread of one spurious search over several ranges (spurious.run): per range it writes the sweep window and the
// range's own settings, takes one sweep, or several where the points are too far apart for the RBW, and judges them
// with the spurious search of layer 2. The device gets its settings back however the run ends.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "calibration_internal.hpp"
#include "measure_requests_internal.hpp"
#include "rfbench/measure/measure.hpp"

namespace rfbench::server {
namespace {

constexpr std::size_t max_sweeps = 1000; // of one range
constexpr double seam_rbw = 2;           // what a sweep of a split range goes past its part on each side
constexpr double spacing_slack = 1 + 1e-6;
constexpr std::uint32_t most_peaks = 100;

// One range of the request: what is searched, and the settings it asks for.
struct RunRange {
  measure::SpurRange limits;
  std::optional<double> rbw;
  std::optional<double> attenuation;
  std::optional<double> ref_level;
};

struct SpurRequest {
  measure::MeasurementSpec spec;
  std::vector<RunRange> ranges;
};

// The settings a range may name: the request's field, the parameter's tag and what a refusal calls it.
struct Optional {
  char const *field;
  char const *tag;
  char const *name;
  std::optional<double> RunRange::*value;
};
constexpr std::array<Optional, 3> optional_settings{{
    {.field = "rbw", .tag = "spectrum.rbw", .name = "RBW", .value = &RunRange::rbw},
    {.field = "ref_level", .tag = "spectrum.ref_level", .name = "reference level", .value = &RunRange::ref_level},
    {.field = "attenuation", .tag = "spectrum.attenuation", .name = "attenuation", .value = &RunRange::attenuation},
}};

std::expected<SpurRequest, std::string> parse_spur_request(nlohmann::json const &params, std::vector<device::Id> const &channels) {
  nlohmann::json measurement{{"id", "spurious"}};
  for(char const *key : {"ranges", "margin", "carrier", "exclude", "peaks"}) {
    if(auto const found = params.find(key); found != params.end()) {
      measurement[key] = *found;
    }
  }
  nlohmann::json const wrapped{{"measurement", std::move(measurement)}};
  auto const settings = parse_settings({.json = wrapped, .scope = ""}, channels);
  if(!settings.has_value()) {
    return std::unexpected(settings.error());
  }
  SpurRequest out{.spec = settings->measurement.value_or(measure::MeasurementSpec{}), .ranges = {}};
  if(auto why = measure::check(*settings, channels); why.has_value()) {
    return std::unexpected(std::move(*why));
  }
  for(std::size_t index = 0; index < out.spec.ranges.size(); ++index) {
    nlohmann::json const &asked = params["ranges"][index];
    RunRange range{.limits = out.spec.ranges[index], .rbw = {}, .attenuation = {}, .ref_level = {}};
    for(auto const &setting : optional_settings) {
      if(auto const found = asked.find(setting.field); found != asked.end() && !found->is_null()) {
        if(!found->is_number()) {
          return std::unexpected(std::format("range {}: {} is not a number", index + 1, setting.field));
        }
        range.*setting.value = found->get<double>();
      }
    }
    out.ranges.push_back(range);
  }
  return out;
}

bool writable(device::Parameter const *parameter) { return parameter != nullptr && parameter->access != device::Access::read; }

std::optional<device::Parameter> tagged(device::Schema const &schema, char const *tag) {
  auto const *const found = device::find_tagged(schema.parameters, tag);
  return writable(found) ? std::optional{*found} : std::nullopt;
}

// The parameters a run touches, by their tags.
struct Sweeper {
  device::Id start;
  device::Id stop;
  std::optional<device::Parameter> center;
  std::optional<device::Parameter> span;
  std::optional<device::Parameter> points;
  std::optional<device::Parameter> continuous;
  std::map<std::string, device::Id> settings; // by the request's field: rbw, ref_level, attenuation
  std::map<device::Id, device::Id> automatic; // a setting's "auto" switch

  static std::optional<Sweeper> of(device::Schema const &schema) {
    auto const start = tagged(schema, "spectrum.start");
    auto const stop = tagged(schema, "spectrum.stop");
    if(!start || !stop) {
      return std::nullopt;
    }
    Sweeper out{.start = start->id,
                .stop = stop->id,
                .center = tagged(schema, "spectrum.center"),
                .span = tagged(schema, "spectrum.span"),
                .points = tagged(schema, "spectrum.points"),
                .continuous = tagged(schema, "spectrum.continuous"),
                .settings = {},
                .automatic = {}};
    for(auto const &setting : optional_settings) {
      if(auto const found = tagged(schema, setting.tag)) {
        out.settings.emplace(setting.field, found->id);
      }
    }
    for(auto const &parameter : schema.parameters) {
      if(!parameter.auto_of.empty() && parameter.type == device::Type::boolean && writable(&parameter)) {
        out.automatic.emplace(parameter.auto_of, parameter.id);
      }
    }
    return out;
  }
};

// The points to ask for, at least `wanted` where the device has that many.
double points_for(device::Parameter const &points, double wanted) {
  double top = 0;
  for(auto const &range : points.ranges) {
    top = std::max(top, range.max);
  }
  if(!points.allowed.empty()) {
    double best = std::numeric_limits<double>::infinity();
    for(double const value : points.allowed) {
      top = std::max(top, value);
      if(value >= wanted) {
        best = std::min(best, value);
      }
    }
    return std::isfinite(best) ? best : top;
  }
  return std::min(wanted, top);
}

std::pair<double, double> x_ends(device::Frame const &frame, std::size_t points) {
  auto const axis = frequencies_of(frame, points);
  return axis.empty() ? std::pair{0.0, 0.0} : std::pair{axis.front(), axis.back()};
}

std::size_t length_of(device::Channel const &channel) {
  return std::visit([](auto const &data) { return data.size(); }, channel.data);
}

} // namespace

class DeviceManager::Impl::SpurSequence : private DeviceManager::Impl::RunCalls {
public:
  SpurSequence(DeviceManager::Impl &manager, std::shared_ptr<CalibrationRun> run, Entry entry, Sweeper sweeper, SpurRequest request,
               measure::Settings layer)
      : RunCalls(manager, std::move(run)), entry(std::move(entry)), sweeper(std::move(sweeper)), request(std::move(request)),
        excursion(layer.excursion), corrections(std::move(layer)) {}

  // Runs the search, restores the device and reports the end.
  void operator()() {
    auto result = search();
    std::string const problem = restore();
    finish(std::move(result), problem, {entry});
  }

private:
  // One sweep and the part of its range it answers for.
  struct Sweep {
    std::size_t range = 0;
    double low = 0;
    double high = 0;
    std::shared_ptr<device::Frame const> frame;
    std::shared_ptr<device::Schema const> schema;
  };
  // What one range was swept with.
  struct Swept {
    std::map<std::string, double> used; // rbw, attenuation, ref_level as read back
    std::size_t sweeps = 0;
    bool covered = true;
  };

  Result<nlohmann::json> search() {
    if(auto const done = remember(); !done) {
      return std::unexpected(done.error());
    }
    for(std::size_t index = 0; index < request.ranges.size(); ++index) {
      if(auto const done = sweep_range(index); !done) {
        return std::unexpected(done.error());
      }
    }
    return judge();
  }

  // The settings as they were, and the continuous run on: without it no sweep comes.
  Result<void> remember() {
    std::vector<device::Id> ids{sweeper.start, sweeper.stop};
    auto const add = [&](device::Id const &id) {
      ids.push_back(id);
      if(auto const found = sweeper.automatic.find(id); found != sweeper.automatic.end()) {
        ids.push_back(found->second);
      }
    };
    for(auto const &[field, id] : sweeper.settings) {
      add(id);
    }
    for(auto const &parameter : {sweeper.points, sweeper.continuous}) {
      if(parameter) {
        add(parameter->id);
      }
    }
    auto held = read(entry, ids);
    if(!held) {
      return std::unexpected(held.error());
    }
    before = std::move(*held);
    if(sweeper.continuous) {
      return set({{sweeper.continuous->id, Value{true}}});
    }
    return {};
  }

  // A write whose sequence the next sweep must have reached.
  Result<void> set(Values changes, bool restoring = false, device::WriteReport *answered = nullptr) {
    device::WriteReport report;
    if(auto const done = apply(entry, std::move(changes), restoring, &report); !done) {
      return done;
    }
    sequence = std::max(sequence, report.settings_sequence);
    if(answered != nullptr) {
      *answered = std::move(report);
    }
    return {};
  }

  [[nodiscard]] std::optional<Value> held_value(device::Id const &id) const {
    Value const *const value = device::find_value(before, id);
    return value == nullptr || std::holds_alternative<std::monostate>(*value) ? std::nullopt : std::optional{*value};
  }

  [[nodiscard]] bool is_on(device::Id const &id) const {
    auto const value = held_value(id);
    bool const *const enabled = value ? std::get_if<bool>(&*value) : nullptr;
    return enabled != nullptr && *enabled;
  }

  // The change that puts a setting back: its auto switch where that was on, else its value.
  void put_back(Values &changes, device::Id const &id) const {
    if(auto const found = sweeper.automatic.find(id); found != sweeper.automatic.end() && is_on(found->second)) {
      changes.emplace_back(found->second, Value{true});
    } else if(auto const value = held_value(id)) {
      changes.emplace_back(id, *value);
    }
  }

  // Both edges, in one write with the other changes, so that no sweep runs with half of them. A device that does not
  // take a start above the stop it still has gets the edges again the other way round.
  Result<void> set_window(double start, double stop, Values changes = {}, bool restoring = false) {
    if(start == stop && sweeper.center && sweeper.span) {
      changes.emplace_back(sweeper.center->id, Value{start});
      changes.emplace_back(sweeper.span->id, Value{0.0});
      return set(std::move(changes), restoring);
    }
    changes.emplace_back(sweeper.start, Value{start});
    changes.emplace_back(sweeper.stop, Value{stop});
    device::WriteReport report;
    if(auto const done = set(changes, restoring, &report); !done) {
      return done;
    }
    if(std::ranges::all_of(report.results, [](auto const &one) { return one.outcome == device::Outcome::applied; })) {
      return {};
    }
    auto const now = read(entry, {sweeper.start, sweeper.stop}, restoring);
    if(!now) {
      return std::unexpected(now.error());
    }
    if(number_in(*now, sweeper.start) == start && number_in(*now, sweeper.stop) == stop) {
      return {};
    }
    return set({{sweeper.stop, Value{stop}}, {sweeper.start, Value{start}}}, restoring);
  }

  Result<std::optional<double>> number(device::Id const &id) {
    auto const values = read(entry, {id});
    if(!values) {
      return std::unexpected(values.error());
    }
    return number_in(*values, id);
  }

  [[nodiscard]] std::optional<device::Id> setting(char const *field) const {
    auto const found = sweeper.settings.find(field);
    return found == sweeper.settings.end() ? std::nullopt : std::optional{found->second};
  }

  // The settings of one range: what it names, and what another range names as it was before the run.
  Result<void> set_range(RunRange const &range) {
    Values changes;
    for(auto const &one : optional_settings) {
      auto const id = setting(one.field);
      if(!id) {
        continue;
      }
      if(auto const &wanted = range.*one.value; wanted.has_value()) {
        changes.emplace_back(*id, Value{*wanted});
      } else if(std::ranges::any_of(request.ranges, [&](RunRange const &other) { return (other.*one.value).has_value(); }) || pinned_rbw) {
        put_back(changes, *id);
      }
    }
    if(sweeper.points) {
      put_back(changes, sweeper.points->id);
    }
    pinned_rbw = false;
    return set_window(range.limits.start, range.limits.stop, std::move(changes));
  }

  // How many sweeps the range takes so that its points are no farther apart than the RBW: more points where the device
  // has them, else the range in parts, with the RBW held (an automatic one would follow the span).
  Result<std::size_t> plan(std::size_t index) {
    measure::SpurRange const &limits = request.ranges[index].limits;
    auto const rbw_id = setting("rbw");
    if(!rbw_id || !sweeper.points) {
      return 1;
    }
    auto const rbw = number(*rbw_id);
    if(!rbw) {
      return std::unexpected(rbw.error());
    }
    auto points = number(sweeper.points->id);
    if(!points) {
      return std::unexpected(points.error());
    }
    double const span = limits.stop - limits.start;
    double const resolution = rbw->value_or(0);
    double have = points->value_or(0);
    if(!(resolution > 0) || !(have > 1) || span / (have - 1) <= resolution * spacing_slack) {
      return 1;
    }
    double const wanted = points_for(*sweeper.points, std::ceil(span / resolution) + 1);
    if(wanted > have) {
      Values changes{{sweeper.points->id, Value{static_cast<std::int64_t>(wanted)}}};
      changes.emplace_back(*rbw_id, Value{resolution});
      pinned_rbw = true;
      if(auto const done = set(std::move(changes)); !done) {
        return std::unexpected(done.error());
      }
      points = number(sweeper.points->id);
      if(!points) {
        return std::unexpected(points.error());
      }
      have = points->value_or(have);
    }
    if(span / (have - 1) <= resolution * spacing_slack) {
      return 1;
    }
    double const part = resolution * (have - 1 - (2 * seam_rbw));
    if(!(part > 0) || std::ceil(span / part) > static_cast<double>(max_sweeps)) {
      return 1; // judge() warns from the frame
    }
    if(!pinned_rbw) {
      pinned_rbw = true;
      if(auto const done = set({{*rbw_id, Value{resolution}}}); !done) {
        return std::unexpected(done.error());
      }
    }
    pad = seam_rbw * resolution;
    return static_cast<std::size_t>(std::ceil(span / part));
  }

  // The first complete sweep with the settings written last.
  Result<std::shared_ptr<device::Frame const>> take_sweep() {
    device::Id sweep_time;
    {
      std::scoped_lock const lock{manager.mutex};
      if(auto const *const found = device::find_tagged(entry->cache.schema.parameters, "spectrum.sweep_time"); found != nullptr) {
        sweep_time = found->id;
      }
    }
    double seconds = 0;
    if(!sweep_time.empty()) {
      auto const value = number(sweep_time);
      if(!value) {
        return std::unexpected(value.error());
      }
      seconds = value->value_or(0);
    }
    {
      std::scoped_lock const lock{run->mutex};
      run->frames.clear();
    }
    // A device averages or holds over several sweeps: four times one, and the time a call may take.
    auto const deadline = std::chrono::steady_clock::now() + call_timeout +
                          std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(4 * seconds));
    for(;;) {
      auto const frames = take_frames(deadline, entry->id + " delivered no sweep");
      if(!frames) {
        return std::unexpected(frames.error());
      }
      for(auto const &frame : *frames) {
        if(frame->complete && frame->settings_sequence >= sequence && !frame->channels.empty()) {
          return frame;
        }
      }
      // Frames that keep coming from before the last write do not count.
      if(std::chrono::steady_clock::now() > deadline) {
        return failed(Code::timeout, entry->id + " delivered no sweep with the new settings");
      }
    }
  }

  // The optional settings as the device holds them now.
  Result<std::map<std::string, double>> read_settings() {
    std::map<std::string, double> used;
    for(auto const &one : optional_settings) {
      if(auto const id = setting(one.field)) {
        auto const value = number(*id);
        if(!value) {
          return std::unexpected(value.error());
        }
        if(value->has_value()) {
          used.emplace(one.field, **value);
        }
      }
    }
    return used;
  }

  // Keeps a sweep for judge(), corrected as the live trace is, and notes what the input and the device say of it.
  void keep(std::size_t index, double low, double high, std::shared_ptr<device::Frame const> const &frame) {
    std::shared_ptr<device::Schema const> schema;
    {
      std::scoped_lock const lock{manager.mutex};
      schema = std::make_shared<device::Schema const>(entry->cache.schema);
      if(auto const near = measure::input_warning(*frame, *schema, entry->cache.values)) {
        warn(index, near->state == measure::InputState::over ? "the input level is above the maximum safe input"
                                                             : "the input level is near the maximum safe input");
      }
    }
    if(frame->overload) {
      warn(index, "input overload, the ADC clipped");
    }
    if(frame->uncalibrated) {
      warn(index, "the device marks the sweep uncalibrated");
    }
    auto corrected = corrections.correct(frame, *schema);
    for(auto const &warning : corrected.warnings) {
      warn(index, warning);
    }
    sweeps.push_back({.range = index, .low = low, .high = high, .frame = std::move(corrected.frame), .schema = std::move(schema)});
  }

  Result<void> sweep_range(std::size_t index) {
    RunRange const &range = request.ranges[index];
    std::string const which = std::format("range {} of {}", index + 1, request.ranges.size());
    progress(index, 0, 1, which);
    pad = 0;
    if(auto const done = set_range(range); !done) {
      return done;
    }
    auto const count = plan(index);
    if(!count) {
      return std::unexpected(count.error());
    }
    auto used = read_settings();
    if(!used) {
      return std::unexpected(used.error());
    }
    Swept swept{.used = std::move(*used), .sweeps = *count, .covered = true};
    double const width = (range.limits.stop - range.limits.start) / static_cast<double>(*count);
    for(std::size_t part = 0; part < *count; ++part) {
      double const low = range.limits.start + (width * static_cast<double>(part));
      double const high = part + 1 == *count ? range.limits.stop : low + width;
      if(*count > 1) {
        progress(index, part, *count, std::format("{}: sweep {} of {}", which, part + 1, *count));
        if(auto const done = set_window(low - pad, high + pad); !done) {
          return done;
        }
      }
      auto frame = take_sweep();
      if(!frame) {
        return std::unexpected(frame.error());
      }
      keep(index, low, high, *frame);
    }
    results.push_back(std::move(swept));
    return {};
  }

  void progress(std::size_t index, std::size_t part, std::size_t parts, std::string const &note) {
    double const fraction =
        (static_cast<double>(index) + (static_cast<double>(part) / static_cast<double>(parts))) / static_cast<double>(request.ranges.size());
    tell_client("operation.progress", {{"operation", run->operation}, {"fraction", fraction}, {"note", note}});
  }

  void warn(std::size_t index, std::string const &what) {
    std::string text = std::format("range {}: {}", index + 1, what);
    if(!std::ranges::contains(warnings, text)) {
      warnings.push_back(std::move(text));
    }
  }

  // The highest point of all ranges, the carrier the harmonics are counted from where the request names none.
  [[nodiscard]] std::optional<double> highest_point() const {
    std::optional<std::pair<double, double>> best; // level, x
    for(auto const &sweep : sweeps) {
      auto const &channel = sweep.frame->channels.front();
      std::size_t const count = length_of(channel);
      auto const axis = frequencies_of(*sweep.frame, count);
      std::visit(
          [&](auto const &data) {
            if constexpr(std::is_arithmetic_v<std::decay_t<decltype(data.front())>>) {
              for(std::size_t point = 0; point < std::min(data.size(), axis.size()); ++point) {
                auto const level = static_cast<double>(data[point]);
                if(axis[point] >= sweep.low && axis[point] <= sweep.high && std::isfinite(level) && (!best || level > best->first)) {
                  best = std::pair{level, axis[point]};
                }
              }
            }
          },
          channel.data);
    }
    return best ? std::optional{best->second} : std::nullopt;
  }

  // Every sweep searched by layer 2's rule, the spurs of all of them in one list.
  Result<nlohmann::json> judge() {
    auto const carrier = request.spec.carrier.has_value() ? request.spec.carrier : highest_point();
    std::vector<measure::Spur> spurs;
    std::vector<bool> failing(request.ranges.size(), false);
    std::vector<std::uint32_t> found(request.ranges.size(), 0);
    std::string unit;
    for(auto const &sweep : sweeps) {
      std::size_t const points = length_of(sweep.frame->channels.front());
      auto const [first, last] = x_ends(*sweep.frame, points);
      double const spacing = points > 1 ? (last - first) / static_cast<double>(points - 1) : 0;
      Swept &swept = results[sweep.range];
      if(auto const rbw = swept.used.find("rbw"); rbw != swept.used.end() && spacing > rbw->second * spacing_slack) {
        warn(sweep.range, "the points are farther apart than the RBW, a narrow spur may read low or be missed");
      }
      double const low = std::max(sweep.low, first);
      double const high = std::min(sweep.high, last);
      if(low - sweep.low > spacing || sweep.high - high > spacing || !(high > low)) {
        swept.covered = false;
        warn(sweep.range, std::format("only {:g} to {:g} Hz was swept", first, last));
        if(!(high > low)) {
          continue;
        }
      }
      measure::MeasurementSpec spec = request.spec;
      spec.ranges = {{.start = low, .stop = high, .limit = request.ranges[sweep.range].limits.limit}};
      spec.carrier = carrier;
      spec.peaks = most_peaks;
      auto const result = measure::evaluate_measurement(*sweep.frame, *sweep.schema, spec, measure::TraceMode::clear_write, excursion);
      if(result.unit != "dB") {
        return failed(Code::invalid_argument, result.warnings.empty() ? "the sweep cannot be searched" : result.warnings.front());
      }
      for(auto const &warning : result.warnings) {
        warn(sweep.range, warning);
      }
      unit = sweep.frame->channels.front().unit;
      failing[sweep.range] = failing[sweep.range] || result.value.value_or(0) < 0;
      found[sweep.range] += result.found.value_or(0);
      double const same = swept.used.contains("rbw") ? swept.used.at("rbw") : spacing;
      merge(spurs, found[sweep.range], result.spurs, sweep.range, swept.sweeps > 1 ? same : -1);
    }
    return report(std::move(spurs), failing, found, carrier, unit);
  }

  // Adds a sweep's spurs to the list. A spur on the seam of two parts of a range is in both: within `same` of one
  // listed already it is once enough; `same` below 0: the range had one sweep.
  static void merge(std::vector<measure::Spur> &spurs, std::uint32_t &found, std::vector<measure::Spur> const &more, std::size_t range, double same) {
    for(auto spur : more) {
      spur.range = static_cast<std::uint32_t>(range + 1);
      auto const twin =
          std::ranges::find_if(spurs, [&](measure::Spur const &other) { return other.range == spur.range && std::abs(other.x - spur.x) <= same; });
      if(twin == spurs.end()) {
        spurs.push_back(spur);
      } else {
        --found;
        if(spur.level > twin->level) {
          *twin = spur;
        }
      }
    }
  }

  [[nodiscard]] nlohmann::json report(std::vector<measure::Spur> spurs, std::vector<bool> const &failing, std::vector<std::uint32_t> const &found,
                                      std::optional<double> carrier, std::string const &unit) const {
    nlohmann::json ranges = nlohmann::json::array();
    bool any_failed = false;
    bool all_passed = true;
    std::uint32_t total = 0;
    for(std::size_t index = 0; index < request.ranges.size(); ++index) {
      auto const &limits = request.ranges[index].limits;
      Swept const &swept = results[index];
      nlohmann::json one{{"start", limits.start}, {"stop", limits.stop},   {"limit", limits.limit},
                         {"passed", nullptr},     {"found", found[index]}, {"sweeps", swept.sweeps}};
      for(auto const &[field, value] : swept.used) {
        one[field] = value;
      }
      if(failing[index]) {
        one["passed"] = false;
        any_failed = true;
      } else if(swept.covered) {
        one["passed"] = true;
      }
      all_passed = all_passed && one["passed"] == true;
      total += found[index];
      ranges.push_back(std::move(one));
    }
    std::ranges::stable_sort(spurs, {}, &measure::Spur::margin);
    spurs.resize(std::min<std::size_t>(spurs.size(), request.spec.peaks));
    nlohmann::json list = nlohmann::json::array();
    for(auto const &spur : spurs) {
      list.push_back(
          {{"x", spur.x}, {"level", spur.level}, {"limit", spur.limit}, {"margin", spur.margin}, {"range", spur.range}, {"harmonic", spur.harmonic}});
    }
    nlohmann::json out{{"passed", nullptr}, {"ranges", std::move(ranges)}, {"spurs", std::move(list)}, {"found", total}, {"carrier", nullptr},
                       {"unit", unit},      {"warnings", warnings}};
    if(any_failed) {
      out["passed"] = false;
    } else if(all_passed) {
      out["passed"] = true;
    }
    if(carrier.has_value()) {
      out["carrier"] = *carrier;
    }
    return out;
  }

  // The device as it was; a lost one is skipped. Returns what could not be restored.
  std::string restore() {
    std::string problem;
    auto const report_problem = [&](Result<void> const &done) {
      if(!done && done.error().code != Code::disconnected) {
        logging::server_log(device::Level::warning, run->kind + " " + run->operation + ": restoring: " + done.error().message);
        problem += (problem.empty() ? "" : "; ") + done.error().message;
      }
    };
    // The restoring calls must run although the run was cancelled.
    {
      std::scoped_lock const lock{run->mutex};
      run->cancelled = false;
    }
    if(before.empty()) {
      return problem;
    }
    tell_client("operation.progress",
                {{"operation", run->operation}, {"fraction", nullptr}, {"note", "putting the settings back once the sweep has ended"}});
    Values changes;
    for(auto const &one : optional_settings) {
      if(auto const id = setting(one.field)) {
        put_back(changes, *id);
      }
    }
    for(auto const &parameter : {sweeper.points, sweeper.continuous}) {
      if(parameter) {
        put_back(changes, parameter->id);
      }
    }
    auto const start = number_in(before, sweeper.start);
    auto const stop = number_in(before, sweeper.stop);
    if(start && stop) {
      report_problem(set_window(*start, *stop, std::move(changes), true));
    }
    return problem;
  }

  Entry entry;
  Sweeper sweeper;
  SpurRequest request;
  double excursion;
  measure::Processor corrections; // the client's transducer chain of the stream

  Values before;
  std::uint64_t sequence = 0; // of the last write
  bool pinned_rbw = false;    // the run holds the RBW for a split range
  double pad = 0;             // what the sweeps of the split range go past their parts
  std::vector<Sweep> sweeps;  // ponytail: all frames held until the carrier is known; judge per sweep if memory counts
  std::vector<Swept> results;
  std::vector<std::string> warnings;
};

// spurious.run: checks the request against the device and starts the thread.
Answer DeviceManager::Impl::spurious_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(entry->calibrating != nullptr) {
    return refused("busy", entry->id + " is in use by a " + entry->calibrating->kind);
  }
  if(entry->manual != nullptr) {
    return refused("busy", "a manual calibration of " + entry->id + " is under way; finish or cancel it");
  }
  if(entry->recording) {
    return refused("busy", entry->id + " is recording");
  }
  auto const *const stream = trace_stream(entry->cache.schema, params);
  if(stream == nullptr) {
    return refused("bad_request", "stream names no trace stream of " + entry->id);
  }
  auto sweeper = Sweeper::of(entry->cache.schema);
  if(!sweeper || !stream->source.empty() || device::find_tagged(entry->cache.schema.parameters, "vna.parameters") != nullptr) {
    return refused("unsupported", entry->id + " has no swept spectrum with a start and a stop it can set");
  }
  auto request = parse_spur_request(params, stream->channels);
  if(!request.has_value()) {
    return refused("bad_request", request.error());
  }
  for(std::size_t index = 0; index < request->ranges.size(); ++index) {
    for(auto const &one : optional_settings) {
      if((request->ranges[index].*one.value).has_value() && !sweeper->settings.contains(one.field)) {
        return refused("bad_request", std::format("{} has no {} to set: leave it out of range {}", entry->id, one.name, index + 1));
      }
    }
  }
  auto const held = entry->measures.find(std::pair{client, stream->id});
  measure::Settings layer = held == entry->measures.end() ? measure::Settings{} : held->second.settings();

  auto run = new_run(client, entry);
  run->kind = "spurious search";
  run->corrected = true;
  {
    std::scoped_lock const lock{run->mutex};
    run->stream = stream->id;
  }
  // The thread needs the mutex for its first event, so the answer is queued before that.
  calibrations.emplace_back(run, std::jthread{SpurSequence{*this, run, entry, std::move(*sweeper), std::move(*request), std::move(layer)}});
  return nlohmann::json{{"operation", run->operation}};
}

void DeviceManager::Impl::do_spurious(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                      std::string const &device_id, // NOLINT(bugprone-easily-swappable-parameters)
                                      nlohmann::json const &params, RequestLog const &log) {
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    std::erase_if(calibrations, [](auto const &held) { return held.first->finished.load(); });
    answered = answer(
        who, id,
        [&]() -> Answer {
          auto const found = find_entry(device_id);
          if(!found.has_value()) {
            return std::unexpected(found.error());
          }
          return spurious_start(client, *found, params);
        }(),
        log);
  }
  write_answer(answered);
}

} // namespace rfbench::server
