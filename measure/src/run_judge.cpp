// The traces of a run against its limits.

#include <algorithm>
#include <cmath>
#include <limits>

#include "rfbench/measure/run.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr double bandwidth_slack = 1.01;
constexpr double tone_db = 6;      // a point so far above the mean around it is a discrete tone
constexpr double around_rbws = 10; // what that mean is taken over

/** A point without a value counts as no power, so that a sum over it holds. */
Prepared prepare_trace(Trace const &trace) {
  Prepared out{.scale = Scale::db, .x = trace.x, .level = trace.level, .power = {}};
  for(double const level : trace.level) {
    out.power.push_back(std::isnan(level) ? 0 : to_power(level, Scale::db));
  }
  if(!out.x.empty()) {
    out.x_min = out.x.front();
    out.x_max = out.x.back();
  }
  return out;
}

/** Hz the limit's level is per; 0: the sweep's RBW. */
double per_of(RunLimit const &limit, JudgeRules const &rules) { return limit.limit.bandwidth.value_or(rules.asked_rbw); }

// The levels of a trace in the reference bandwidth of one limit.
class Referred {
public:
  Referred(Prepared const &trace, RunLimit const &limit, JudgeRules const &rules) : trace(trace), per(per_of(limit, rules)), rbw(rules.rbw) {
    double const slack = limit.limit.bandwidth ? 1 : bandwidth_slack;
    if(per > 0 && rbw > per * bandwidth_slack) {
      mean.emplace(trace, Bandwidths{.integration = around_rbws * rbw, .noise = around_rbws * rbw});
    } else if(per > rules.noise_bandwidth * slack) {
      power.emplace(trace, Bandwidths{.integration = per, .noise = rules.noise_bandwidth});
    }
    // A window as wide as the limit's own bandwidth stays inside the limit: one value.
    low = limit.limit.start + (per / 2);
    high = limit.limit.stop - (per / 2);
    whole = {.low = limit.limit.start, .high = limit.limit.stop};
  }

  [[nodiscard]] bool wide() const { return mean.has_value(); }

  [[nodiscard]] double at(std::size_t point) const {
    double const read = trace.level[point];
    if(mean) {
      // The mean is over the part of the window inside the trace.
      double const at_x = trace.x[point];
      double const inside = std::min(at_x + mean->half, trace.x_max) - std::max(at_x - mean->half, trace.x_min);
      double const around = mean->at(point) + (10 * std::log10(2 * mean->half / inside));
      return read - around < tone_db ? read + (10 * std::log10(per / rbw)) : read;
    }
    if(!power) {
      return read;
    }
    if(high < low) {
      return power->between(whole);
    }
    double const centre = std::clamp(trace.x[point], low, high);
    return power->between({.low = centre - (per / 2), .high = centre + (per / 2)});
  }

private:
  Prepared const &trace; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): lives for one judgement
  double per;
  double rbw;
  double low = 0;
  double high = 0;
  Extent whole;
  std::optional<Integrated> power;
  std::optional<Integrated> mean;
};

} // namespace

std::optional<double> level_of(RunLimit const &limit, std::optional<double> reference, double at_x) {
  Limit const &own = limit.limit;
  bool const relative = own.unit == "dBc";
  if(at_x < own.start || at_x > own.stop || (relative && !reference)) {
    return std::nullopt;
  }
  double out = own.level_at(at_x) + (relative ? reference.value_or(0) : 0);
  if(limit.or_dbm) {
    out = std::max(out, *limit.or_dbm);
  }
  return limit.or_dbc && reference ? std::max(out, *reference + *limit.or_dbc) : out;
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
    } else if(std::isnan(held[point])) {
      held[point] = levels[point];
    } else if(!std::isnan(levels[point])) {
      double const mean =
          to_power(held[point], Scale::db) + ((to_power(levels[point], Scale::db) - to_power(held[point], Scale::db)) / static_cast<double>(count));
      held[point] = from_power(mean, Scale::db);
    }
  }
}

Judged judge_trace(Trace const &trace, JudgeRules const &rules) {
  RFBENCH_ASSERT(trace.x.size() == trace.level.size());
  std::size_t const count = trace.x.size();
  Judged out{.x = trace.x,
             .level = trace.level,
             .limit = std::vector(count, none),
             .margin = std::vector(count, none),
             .margins = std::vector<std::optional<double>>(rules.limits.size())};
  if(count < 2) {
    return out;
  }
  Prepared const prepared = prepare_trace(trace);
  for(auto [place, limit] : enumerate(rules.limits)) {
    auto &smallest = out.margins[static_cast<std::size_t>(place)];
    Referred const levels{prepared, limit, rules};
    for(std::size_t point = 0; point < count; ++point) {
      auto const level = level_of(limit, rules.reference, trace.x[point]);
      if(!level || std::isnan(trace.level[point])) {
        continue;
      }
      out.wide = out.wide || levels.wide();
      double const read = levels.at(point);
      smallest = std::min(smallest.value_or(*level - read), *level - read);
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
  for(RunLimit const &limit : rules.limits) {
    if(auto const level = level_of(limit, rules.reference, at_x)) {
      out = std::min(out.value_or(*level), *level);
    }
  }
  return out;
}

std::optional<double> bandwidth_at(JudgeRules const &rules, double at_x) {
  std::optional<double> out;
  for(RunLimit const &limit : rules.limits) {
    if(double const per = per_of(limit, rules); per > 0 && level_of(limit, rules.reference, at_x)) {
      out = std::max(out.value_or(per), per);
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
    std::size_t const point = (peak.first + peak.last) / 2;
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

std::optional<Interval> occupied_window(Trace const &trace, double percent) {
  if(trace.x.size() < 2) {
    return std::nullopt;
  }
  auto const [lower, upper] = occupied_edges(prepare_trace(trace), percent);
  return lower && upper ? std::optional{Interval{.from = *lower, .to = *upper}} : std::nullopt;
}

std::optional<Interval> window_below_peak(Trace const &trace, double down_db) {
  if(trace.x.size() < 2) {
    return std::nullopt;
  }
  auto const [lower, upper] = edges_below_peak(prepare_trace(trace), down_db);
  return lower && upper ? std::optional{Interval{.from = *lower, .to = *upper}} : std::nullopt;
}

std::optional<double> highest_level(Trace const &trace) {
  std::optional<double> out;
  for(double const level : trace.level) {
    if(!std::isnan(level)) {
      out = std::max(out.value_or(level), level);
    }
  }
  return out;
}

double peak_near(Trace const &trace, double at_x, double half) {
  std::optional<std::size_t> best;
  for(std::size_t point = 0; point < trace.x.size(); ++point) {
    if(std::abs(trace.x[point] - at_x) <= half && !std::isnan(trace.level[point]) && (!best || trace.level[point] > trace.level[*best])) {
      best = point;
    }
  }
  return best ? trace.x[*best] : at_x;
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
