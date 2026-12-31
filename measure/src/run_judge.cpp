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

/** A point without a value wins no search, level -inf, and counts as no power, so that a sum over it holds. */
Prepared prepare_trace(Trace const &trace) {
  Prepared out{.scale = Scale::db, .x = trace.x, .level = trace.level, .power = {}};
  for(double &level : out.level) {
    bool const gap = std::isnan(level);
    out.power.push_back(gap ? 0 : to_power(level, Scale::db));
    if(gap) {
      level = -std::numeric_limits<double>::infinity();
    }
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
    } else if(rules.noise_bandwidth > 0 && per > rules.noise_bandwidth * slack) {
      power.emplace(trace, Bandwidths{.integration = per, .noise = rules.noise_bandwidth});
    }
    // A window as wide as the limit's own bandwidth stays inside the limit and the trace: one value.
    allowed = {.from = std::max(limit.limit.start, trace.x_min), .to = std::min(limit.limit.stop, trace.x_max)};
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
    return level_within(*power, trace.x[point], per, allowed);
  }

private:
  Prepared const &trace; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): lives for one judgement
  double per;
  double rbw;
  Interval allowed;
  std::optional<Integrated> power;
  std::optional<Integrated> mean;
};

/** The mean power of the levels at or above `least`, dB. */
double mean_of(std::vector<double> const &levels, double least) {
  double sum = 0;
  std::size_t count = 0;
  for(double const level : levels) {
    if(level >= least) {
      sum += std::pow(10.0, level / 10.0);
      ++count;
    }
  }
  return count == 0 ? std::numeric_limits<double>::quiet_NaN() : 10 * std::log10(sum / static_cast<double>(count));
}

Finding finding_at(Judged const &judged, std::size_t point) RFBENCH_PRE(point < judged.x.size()) {
  return {.x = judged.x[point], .level = judged.level[point], .limit = judged.limit[point], .margin = judged.margin[point]};
}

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
  if(levels.size() != held.size() || (trace_mode != "max_hold" && trace_mode != "average")) {
    held = levels;
    counts.assign(levels.size(), 0);
    std::ranges::transform(levels, counts.begin(), [](double level) { return std::isnan(level) ? 0U : 1U; });
    return;
  }
  for(std::size_t point = 0; point < held.size(); ++point) {
    double const level = levels[point];
    if(trace_mode == "max_hold") {
      held[point] = std::fmax(held[point], level);
    } else if(!std::isnan(level)) {
      if(++counts[point] == 1) {
        held[point] = level;
      } else {
        double const sum = to_power(held[point], Scale::db);
        held[point] = from_power(sum + ((to_power(level, Scale::db) - sum) / static_cast<double>(counts[point])), Scale::db);
      }
    }
  }
}

Judged judge_trace(Trace const &trace, JudgeRules const &rules) {
  RFBENCH_ASSERT(trace.x.size() == trace.level.size()); // not a precondition: GCC 16 fails on one here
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
      if(!level) {
        continue;
      }
      if(std::isnan(trace.level[point])) {
        out.gaps = true;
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
  std::optional<std::size_t> worst;
  for(std::size_t point = 0; point < judged.x.size(); ++point) {
    if(!std::isnan(judged.margin[point]) && (!worst || judged.margin[point] < judged.margin[*worst])) {
      worst = point;
    }
  }
  return worst ? std::optional{finding_at(judged, *worst)} : std::nullopt;
}

Emissions emissions_of(Judged const &judged, JudgeRules const &rules, double within, double excursion) {
  std::vector<double> levels = judged.level;
  std::ranges::replace_if(levels, [](double level) { return std::isnan(level); }, -std::numeric_limits<double>::infinity());
  Emissions out;
  auto const near = [&rules](double at_x) { return std::max(rules.rbw, bandwidth_at(rules, at_x).value_or(0)); };
  auto const listed = [&out, &near](double at_x) {
    return std::ranges::any_of(out.found, [&](Finding const &one) { return std::abs(one.x - at_x) <= near(at_x); });
  };
  for(Peak const &peak : peaks_of(levels)) {
    std::size_t const point = (peak.first + peak.last) / 2;
    if(!(judged.margin[point] < within) || !stands_out(levels, peak, excursion) || listed(judged.x[point])) {
      continue;
    }
    out.found.push_back(finding_at(judged, point));
  }
  std::vector<Finding> rest; // what no such peak stands for
  if(auto const worst = worst_of(judged); worst && worst->margin < within) {
    rest.push_back(*worst);
  }
  std::vector<double> over = judged.margin;
  std::ranges::transform(over, over.begin(), [](double margin) { return margin < 0 ? -margin : -std::numeric_limits<double>::infinity(); });
  for(Peak const &peak : peaks_of(over)) {
    std::size_t const point = (peak.first + peak.last) / 2;
    if(judged.margin[point] < 0) {
      rest.push_back(finding_at(judged, point));
    }
  }
  std::ranges::stable_sort(rest, {}, &Finding::margin);
  std::size_t const most = out.found.size() + max_emissions + 1; // enough to know that some are left out
  for(Finding const &one : rest) {
    if(out.found.size() < most && !listed(one.x)) {
      out.found.push_back(one);
    }
  }
  std::ranges::stable_sort(out.found, {}, &Finding::margin);
  if(out.found.size() > max_emissions) {
    out.beyond = out.found[max_emissions];
    out.found.resize(max_emissions);
  }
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
  if(!(noise_bandwidth > 0)) {
    return std::nullopt;
  }
  if(trace.x.size() < 2) {
    return std::nullopt;
  }
  Prepared const prepared = prepare_trace(trace);
  double const power = Integrated{prepared, {.integration = 0, .noise = noise_bandwidth}}.between(window);
  return std::isfinite(power) ? std::optional{power} : std::nullopt;
}

namespace {

/** One level against every limit at `at_x`. An RBW below a limit's bandwidth may have read noise low: that level can fail, but not pass. */
FinalLevel judge_zero_span(double level, JudgeRules const &rules, double at_x) {
  FinalLevel out;
  bool unsure = false;
  for(RunLimit const &limit : rules.limits) {
    auto const allowed = level_of(limit, rules.reference, at_x);
    if(!allowed) {
      continue;
    }
    double const margin = *allowed - level;
    double const per = per_of(limit, rules);
    unsure = unsure || (per > rules.rbw * bandwidth_slack && margin < 10 * std::log10(per / rules.rbw));
    if(!out.found || margin < out.found->margin) {
      out.found = Finding{.x = at_x, .level = level, .limit = *allowed, .margin = margin};
    }
  }
  if(out.found && out.found->margin >= 0 && unsure) {
    out.found.reset();
    out.warnings.emplace_back("the RBW is below the reference bandwidth, a level near its limit is not decided");
  }
  return out;
}

} // namespace

FinalLevel final_level(Trace const &trace, JudgeRules const &rules, double at_x, FinalRead const &read) {
  auto const bandwidth = bandwidth_at(rules, at_x);
  if(read.zero_span) {
    auto const top = highest_level(trace);
    if(!top) {
      return {};
    }
    double const least = read.on_above ? *top + *read.on_above : -std::numeric_limits<double>::infinity();
    FinalLevel out = judge_zero_span(read.detector == "peak" ? *top : mean_of(trace.level, least), rules, at_x);
    if(bandwidth && rules.rbw > *bandwidth * bandwidth_slack) {
      out.warnings.emplace_back("the RBW is wider than the reference bandwidth, final levels of noise read high");
    }
    return out;
  }
  JudgeRules here = rules; // a limit that ends beside the emission does not hold it
  std::erase_if(here.limits, [&](RunLimit const &limit) { return !level_of(limit, rules.reference, at_x); });
  auto const judged = judge_trace(trace, here);
  double const near = std::max(rules.rbw, bandwidth.value_or(0) / 2);
  FinalLevel out;
  bool holed = false;
  for(std::size_t point = 0; point < judged.x.size(); ++point) {
    if(std::abs(judged.x[point] - at_x) > near) {
      continue;
    }
    holed = holed || (std::isnan(trace.level[point]) && std::ranges::any_of(here.limits, [&](RunLimit const &limit) {
                        return level_of(limit, rules.reference, trace.x[point]).has_value();
                      }));
    if(!std::isnan(judged.margin[point]) && (!out.found || judged.margin[point] < out.found->margin)) {
      out.found = finding_at(judged, point);
      out.found->x = at_x;
    }
  }
  if(holed && (!out.found || out.found->passed())) {
    out.found.reset();
    out.warnings.emplace_back("no level at points beside the emission, a passing level is not decided");
  }
  return out;
}

Occupied judge_occupied(ProfileStep const &step, Trace const &trace, RunInputs const &inputs) {
  Occupied out{.window = step.down_db ? window_below_peak(trace, *step.down_db) : occupied_window(trace, step.percent),
               .fits = {},
               .holed = std::ranges::any_of(trace.level, [](double level) { return std::isnan(level); })};
  if(out.window && !out.holed) { // a hole moves the edges outwards or hides power
    out.fits = fits_inside(step, *out.window, inputs);
  }
  return out;
}

} // namespace rfbench::measure
