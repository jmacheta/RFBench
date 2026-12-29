// The traces of a run against its limits.

#include <algorithm>
#include <cmath>
#include <limits>

#include "rfbench/measure/run.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr double none = std::numeric_limits<double>::quiet_NaN();

/** A point without a value counts as no power, so that a sum over it holds. */
Prepared prepare_trace(Trace const &trace) {
  Prepared out{.scale = Scale::db, .x = trace.x, .level = trace.level};
  for(double const level : trace.level) {
    out.power.push_back(std::isnan(level) ? 0 : to_power(level, Scale::db));
  }
  if(!out.x.empty()) {
    out.x_min = out.x.front();
    out.x_max = out.x.back();
  }
  return out;
}

/** nullopt: the limit does not judge `at_x`. */
std::optional<double> level_of(Limit const &limit, JudgeRules const &rules, double at_x) {
  if(at_x < limit.start || at_x > limit.stop || (limit.unit == "dBc" && !rules.reference)) {
    return std::nullopt;
  }
  return limit.level_at(at_x) + (limit.unit == "dBc" ? *rules.reference : 0);
}

} // namespace

std::optional<LevelUnit> LevelUnit::of(std::string_view unit) {
  auto const dbuv = to_dbuv(unit);
  if(!dbuv) {
    return std::nullopt;
  }
  return LevelUnit{unit, *dbuv - dbuv_per_dbm};
}

double LevelUnit::dbm(double value) const {
  return to_db(value, scale_of(unit)) + offset;
}

double LevelUnit::value(double dbm) const {
  return from_db(dbm - offset, scale_of(unit));
}

void Hold::add(std::vector<double> const &levels, std::string_view trace_mode) {
  if(levels.size() != held.size()) {
    count = 0;
  }
  ++count;
  if(count == 1 || (trace_mode != "max_hold" && trace_mode != "average")) {
    held = levels;
    return;
  }
  for(std::size_t point = 0; point < held.size(); ++point) {
    if(trace_mode == "max_hold") {
      held[point] = std::fmax(held[point], levels[point]);
    } else {
      double const mean = to_power(held[point], Scale::db) +
                          ((to_power(levels[point], Scale::db) - to_power(held[point], Scale::db)) / static_cast<double>(count));
      held[point] = from_power(mean, Scale::db);
    }
  }
}

Judged judge_trace(Trace const &trace, JudgeRules const &rules) {
  RFBENCH_ASSERT(trace.x.size() == trace.level.size());
  std::size_t const count = trace.x.size();
  Judged out{.x = trace.x, .level = trace.level, .limit = std::vector(count, none), .margin = std::vector(count, none)};
  if(count < 2) {
    return out;
  }
  Prepared const prepared = prepare_trace(trace);
  for(Limit const &limit : rules.limits) {
    // At or below the noise bandwidth a point is read as it is.
    double const wanted = limit.bandwidth.value_or(0);
    Integrated const levels{prepared, {.integration = wanted > rules.noise_bandwidth ? wanted : 0, .noise = rules.noise_bandwidth}};
    for(std::size_t point = 0; point < count; ++point) {
      auto const level = level_of(limit, rules, trace.x[point]);
      if(!level || std::isnan(trace.level[point])) {
        continue;
      }
      double const read = levels.at(point);
      if(!(out.margin[point] <= *level - read)) { // NaN: the first limit of this point
        out.level[point] = read;
        out.limit[point] = *level;
        out.margin[point] = *level - read;
      }
    }
  }
  return out;
}

std::optional<double> limit_at(JudgeRules const &rules, double at_x) {
  std::optional<double> out;
  for(Limit const &limit : rules.limits) {
    if(auto const level = level_of(limit, rules, at_x)) {
      out = std::min(out.value_or(*level), *level);
    }
  }
  return out;
}

std::optional<double> bandwidth_at(JudgeRules const &rules, double at_x) {
  std::optional<double> out;
  for(Limit const &limit : rules.limits) {
    if(limit.bandwidth && level_of(limit, rules, at_x)) {
      out = std::max(out.value_or(*limit.bandwidth), *limit.bandwidth);
    }
  }
  return out;
}

std::optional<Finding> worst_of(Judged const &judged) {
  std::optional<Finding> out;
  for(std::size_t point = 0; point < judged.x.size(); ++point) {
    if(!std::isnan(judged.margin[point]) && (!out || judged.margin[point] < out->margin)) {
      out = Finding{.x = judged.x[point], .level = judged.level[point], .limit = judged.limit[point], .margin = judged.margin[point]};
    }
  }
  return out;
}

std::vector<Finding> emissions_of(Judged const &judged, JudgeRules const &rules, double within, double excursion) {
  std::vector<double> levels = judged.level;
  std::ranges::replace_if(levels, [](double level) { return std::isnan(level); }, -std::numeric_limits<double>::infinity());
  std::vector<Finding> out;
  auto const near = [&rules](double at_x) { return std::max(rules.rbw, bandwidth_at(rules, at_x).value_or(0)); };
  auto const listed = [&out, &near](double at_x) {
    return std::ranges::any_of(out, [&](Finding const &one) { return std::abs(one.x - at_x) <= near(at_x); });
  };
  for(Peak const &peak : peaks_of(levels)) {
    std::size_t point = (peak.first + peak.last) / 2;
    if(!(judged.margin[point] < within) || !stands_out(levels, peak, excursion) || listed(judged.x[point])) {
      continue;
    }
    out.push_back({.x = judged.x[point], .level = judged.level[point], .limit = judged.limit[point], .margin = judged.margin[point]});
  }
  if(auto const worst = worst_of(judged); worst && worst->margin < within && !listed(worst->x)) {
    out.push_back(*worst);
  }
  std::ranges::stable_sort(out, {}, &Finding::margin);
  out.resize(std::min(out.size(), max_emissions));
  return out;
}

std::optional<double> noise_margin(Judged const &judged) {
  std::vector<double> margins;
  std::ranges::copy_if(judged.margin, std::back_inserter(margins), [](double margin) { return !std::isnan(margin); });
  if(margins.empty()) {
    return std::nullopt;
  }
  auto const middle = margins.begin() + static_cast<std::ptrdiff_t>(margins.size() / 2);
  std::ranges::nth_element(margins, middle);
  return *middle;
}

std::optional<double> window_power(Trace const &trace, Interval window, double noise_bandwidth) {
  if(trace.x.size() < 2) {
    return std::nullopt;
  }
  Prepared const prepared = prepare_trace(trace);
  double const power = Integrated{prepared, {.integration = 0, .noise = noise_bandwidth}}.between({.low = window.from, .high = window.to});
  return std::isfinite(power) ? std::optional{power} : std::nullopt;
}

} // namespace rfbench::measure
