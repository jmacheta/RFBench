// A range takes several sweeps where the points are too far apart for the RBW. The device gets its settings back however the
// run ends.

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

#include "measure_requests_internal.hpp"
#include "rfbench/measure/measure.hpp"
#include "rfbench/transport/contract.hpp"
#include "sweep_calls_internal.hpp"

namespace rfbench::server {
namespace {

constexpr std::size_t max_sweeps = 1000; // of one range
constexpr double seam_rbw = 2;           // what a sweep of a split range goes past its part on each side
constexpr double spacing_slack = 1 + 1e-6;
constexpr std::uint32_t most_peaks = 100;

struct RunRange {
  measure::Limit limits;
  std::optional<double> rbw;
  std::optional<double> attenuation;
  std::optional<double> ref_level;
};

struct SpurRequest {
  measure::MeasurementSpec spec;
  std::optional<double> carrier;
  std::vector<RunRange> ranges;
};

// One emission of the report.
struct Spur {
  double x = 0;
  double level = 0;
  double limit = 0;
  double margin = 0;
  std::uint32_t range = 0; // from 1
  std::uint32_t harmonic = 0;
};

// The request's field and what a refusal calls it.
struct Optional {
  char const *field;
  char const *name;
  std::optional<double> RunRange::*value;
};
constexpr std::array<Optional, 3> optional_settings{{
    {.field = "rbw", .name = "RBW", .value = &RunRange::rbw},
    {.field = "ref_level", .name = "reference level", .value = &RunRange::ref_level},
    {.field = "attenuation", .name = "attenuation", .value = &RunRange::attenuation},
}};

/** From zero, at its ends: a sweep of a part judges a part of a sloped line. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
measure::Limit swept_limit(measure::Limit const &limit, double carrier, double width) {
  double const unit = limit.from == "width" ? width : 1;
  if(limit.from == "zero") {
    return limit;
  }
  bool const lower = limit.side == "lower";
  return {.start = lower ? carrier - (limit.stop * unit) : carrier + (limit.start * unit),
          .stop = lower ? carrier - (limit.start * unit) : carrier + (limit.stop * unit),
          .level = lower ? limit.level_at(limit.stop) : limit.level,
          .level_stop = lower ? std::optional{limit.level} : limit.level_stop,
          .bandwidth = limit.bandwidth};
}

std::expected<SpurRequest, std::string> parse_spur_request(nlohmann::json const &params, std::vector<device::Id> const &channels) {
  nlohmann::json fields = nlohmann::json::object();
  for(char const *key : {"ranges", "margin", "carrier", "width", "exclude", "peaks"}) {
    if(auto const found = params.find(key); found != params.end()) {
      fields[key] = *found;
    }
  }
  nlohmann::json const wrapped{{"measurement", {{"id", "spurious"}, {"fields", std::move(fields)}}}};
  auto const settings = parse_settings({.json = wrapped, .scope = ""}, channels);
  if(!settings.has_value()) {
    return std::unexpected(settings.error());
  }
  SpurRequest out{.spec = settings->measurement.value_or(measure::MeasurementSpec{}), .carrier = {}, .ranges = {}};
  if(auto why = measure::check(*settings, channels); why.has_value()) {
    return std::unexpected(std::move(*why));
  }
  out.carrier = measure::optional_field(out.spec, "carrier");
  double const width = measure::number_of_field(out.spec, "width");
  std::size_t index = 0;
  for(measure::Limit const &limit : measure::limits_of(out.spec, "ranges")) {
    nlohmann::json const &asked = params["ranges"][index];
    ++index;
    // ponytail: a run sweeps windows it knows beforehand; dBc needs the carrier's level first
    if(limit.unit == "dBc") {
      return std::unexpected(std::format("range {}: a run takes no limit in dBc", index));
    }
    if(limit.from != "zero" && (!out.carrier.has_value() || limit.side == "both")) {
      return std::unexpected(std::format("range {}: a run needs the carrier and one side", index));
    }
    RunRange range{.limits = swept_limit(limit, out.carrier.value_or(0), width), .rbw = {}, .attenuation = {}, .ref_level = {}};
    for(auto const &setting : optional_settings) {
      if(auto const found = asked.find(setting.field); found != asked.end() && found->is_number()) {
        range.*setting.value = found->get<double>();
      }
    }
    out.ranges.push_back(range);
  }
  return out;
}

// At least `wanted` where the device has that many.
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

} // namespace

class DeviceManager::Impl::SpurSequence : private DeviceManager::Impl::SweepCalls {
public:
  SpurSequence(DeviceManager::Impl &manager, std::shared_ptr<CalibrationRun> run, Entry entry, Sweeper sweeper, SpurRequest request,
               measure::Settings layer)
      : SweepCalls(manager, std::move(run), std::move(entry), std::move(sweeper)), request(std::move(request)), excursion(layer.excursion),
        corrections(std::move(layer)) {}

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

  // What it names, and what another range names as it was before the run.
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

  // So many sweeps that the points are no farther apart than the RBW: more points where the device has them, else the range in
  // parts, with the RBW held (an automatic one would follow the span).
  Result<std::size_t> plan(std::size_t index) RFBENCH_PRE(index < request.ranges.size()) {
    measure::Limit const &limits = request.ranges[index].limits;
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
    RFBENCH_ASSERT(span / part <= static_cast<double>(max_sweeps));
    return static_cast<std::size_t>(std::ceil(span / part));
  }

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

  // Corrected as the live trace is.
  void keep(std::size_t index, double low, double high, std::shared_ptr<device::Frame const> const &frame) {
    std::shared_ptr<device::Schema const> schema;
    {
      device::Lock const lock{manager.mutex};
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

  // The carrier the harmonics are counted from where the request names none.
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

  Result<nlohmann::json> judge() {
    auto const carrier = request.carrier.has_value() ? request.carrier : highest_point();
    std::vector<Spur> spurs;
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
      auto const result = measure::evaluate_measurement(*sweep.frame, *sweep.schema, part_of(sweep.range, low, high, carrier),
                                                        measure::TraceMode::clear_write, excursion);
      if(result.unit != "dB") {
        return failed(Code::invalid_argument, result.warnings.empty() ? "the sweep cannot be searched" : result.warnings.front());
      }
      for(auto const &warning : result.warnings) {
        warn(sweep.range, warning);
      }
      unit = sweep.frame->channels.front().unit;
      failing[sweep.range] = failing[sweep.range] || result.value.value_or(0) < 0;
      found[sweep.range] += count_of(result);
      double const same = swept.used.contains("rbw") ? swept.used.at("rbw") : spacing;
      merge(spurs, found[sweep.range], spurs_of(result, carrier), sweep.range, swept.sweeps > 1 ? same : -1);
    }
    return report(std::move(spurs), failing, found, carrier, unit);
  }

  // The spurious measurement over one swept part of a range.
  [[nodiscard]] measure::MeasurementSpec part_of(std::size_t index, double low, double high, std::optional<double> carrier) const {
    measure::Limit const &limit = request.ranges[index].limits;
    nlohmann::json range{{"start", low}, {"stop", high}, {"level", limit.level_at(low)}, {"level_stop", limit.level_at(high)}};
    if(limit.bandwidth.has_value()) {
      range["bandwidth"] = *limit.bandwidth;
    }
    measure::MeasurementSpec spec = request.spec;
    spec.fields["ranges"] = nlohmann::json::array({std::move(range)});
    spec.fields["peaks"] = most_peaks;
    if(carrier.has_value()) {
      spec.fields["carrier"] = *carrier;
    }
    return spec;
  }

  static std::uint32_t count_of(measure::MeasurementResult const &result) {
    auto const row = std::ranges::find(result.rows, std::string_view{"found"}, &measure::Row::id);
    return row == result.rows.end() ? 0 : static_cast<std::uint32_t>(row->value.value_or(0));
  }

  static std::vector<Spur> spurs_of(measure::MeasurementResult const &result, std::optional<double> carrier) {
    std::vector<Spur> out;
    for(auto const &row : result.rows) {
      if(row.id.starts_with("spur") && row.x.has_value()) {
        double const multiple = carrier.has_value() && *carrier > 0 ? std::round(*row.x / *carrier) : 0;
        bool const harmonic = row.label.contains(" H");
        out.push_back({.x = *row.x,
                       .level = row.value.value_or(0),
                       .limit = row.limit.value_or(0),
                       .margin = row.margin.value_or(0),
                       .range = 0,
                       .harmonic = harmonic ? static_cast<std::uint32_t>(multiple) : 0});
      }
    }
    return out;
  }

  // A spur on the seam of two parts of a range is in both: within `same` of one listed already it counts once; below 0: the
  // range had one sweep.
  static void merge(std::vector<Spur> &spurs, std::uint32_t &found, std::vector<Spur> const &more, std::size_t range, double same) {
    for(auto spur : more) {
      spur.range = static_cast<std::uint32_t>(range + 1);
      auto const twin =
          std::ranges::find_if(spurs, [&](Spur const &other) { return other.range == spur.range && std::abs(other.x - spur.x) <= same; });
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

  [[nodiscard]] nlohmann::json report(std::vector<Spur> spurs, std::vector<bool> const &failing, std::vector<std::uint32_t> const &found,
                                      std::optional<double> carrier, std::string const &unit) const {
    nlohmann::json ranges = nlohmann::json::array();
    bool any_failed = false;
    bool all_passed = true;
    std::uint32_t total = 0;
    for(std::size_t index = 0; index < request.ranges.size(); ++index) {
      auto const &limits = request.ranges[index].limits;
      Swept const &swept = results[index];
      nlohmann::json one{{"start", limits.start}, {"stop", limits.stop},   {"limit", limits.level},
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
    std::ranges::stable_sort(spurs, {}, &Spur::margin);
    spurs.resize(std::min(spurs.size(), static_cast<std::size_t>(measure::number_of_field(request.spec, "peaks"))));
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

  SpurRequest request;
  double excursion;
  measure::Processor corrections; // the client's transducer chain of the stream

  bool pinned_rbw = false;   // the run holds the RBW for a split range
  double pad = 0;            // what the sweeps of the split range go past their parts
  std::vector<Sweep> sweeps; // ponytail: all frames held until the carrier is known; judge per sweep if memory counts
  std::vector<Swept> results;
  std::vector<std::string> warnings;
};

Answer DeviceManager::Impl::spurious_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) {
  if(auto why = occupied(*entry); why.has_value()) {
    return std::unexpected(std::move(*why));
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
    device::Lock const lock{run->mutex};
    run->stream = stream->id;
  }
  // The thread needs the mutex for its first event, so the answer is queued before that.
  calibrations.emplace_back(run, std::jthread{SpurSequence{*this, run, entry, std::move(*sweeper), std::move(*request), std::move(layer)}});
  return nlohmann::json{{"operation", run->operation}};
}

} // namespace rfbench::server
