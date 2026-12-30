// The verdicts of a run, the pieces of its limit lines and the levels measured again.

#include <algorithm>
#include <cmath>
#include <limits>

#include "rfbench/measure/run.hpp"

namespace rfbench::measure {
namespace {

constexpr double noise_under_limit_db = 12;
constexpr double bandwidth_slack = 1.01;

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

/** Whether the profile measures emissions again and that is still to come for one of this step. */
bool awaits_again(RunResult const &run, std::size_t step) {
  for(std::size_t index = 0; index < run.steps.size(); ++index) {
    auto const &one = run.profile.steps[index];
    if(one.action != StepAction::remeasure || !run.steps[index].chosen) {
      continue;
    }
    if(std::ranges::any_of(run.emissions, [&](RunEmission const &emission) {
         return emission.step == step && !emission.final && emission.prescan_margin < one.within;
       })) {
      return true;
    }
  }
  return false;
}

/** The smallest margin of the step's emissions, else of its traces; of a remeasure step: of the final levels. */
std::optional<Finding> worst_of_step(RunResult const &run, std::size_t step) {
  bool const again = run.profile.steps[step].action == StepAction::remeasure;
  std::optional<Finding> out;
  auto const take = [&out](Finding const &one) {
    if(!out || one.margin < out->margin) {
      out = one;
    }
  };
  for(RunEmission const &emission : run.emissions) {
    if(again ? emission.final : emission.step == step) {
      take(emission.found);
    }
  }
  if(!out) {
    for(RunWindow const &window : run.steps[step].windows) {
      if(window.worst) {
        take(*window.worst);
      }
    }
  }
  return out;
}

/** The margin of one limit over one window; an emission stands for its piece, with the level measured last. */
std::optional<double> margin_of(RunResult const &run, LimitPiece const &piece, RunWindow const &window, std::size_t limit) {
  std::optional<double> out;
  for(RunEmission const &emission : run.emissions) {
    if(emission.step == piece.step && emission.found.x >= piece.from && emission.found.x <= piece.to) {
      if(auto const level = level_of(run.limits[limit], run.reference(), emission.found.x)) {
        double const margin = *level - emission.found.level;
        out = std::min(out.value_or(margin), margin);
      }
    }
  }
  return out || limit >= window.margins.size() ? out : window.margins[limit];
}

/** Where a sloped limit in dBc crosses its absolute one within from…to: the drawn line bends there. */
std::optional<double> bend_of(RunLimit const &limit, std::optional<double> reference, Interval within) {
  if(!limit.or_dbm || !reference) {
    return std::nullopt;
  }
  double const low = limit.limit.level_at(within.from) + *reference - *limit.or_dbm;
  double const high = limit.limit.level_at(within.to) + *reference - *limit.or_dbm;
  if(!(low * high < 0)) {
    return std::nullopt;
  }
  return std::lerp(within.from, within.to, low / (low - high));
}

} // namespace

std::optional<double> RunResult::reference() const {
  for(std::size_t index = 0; index < steps.size(); ++index) {
    if(profile.steps[index].action == StepAction::power && steps[index].power) {
      return steps[index].power;
    }
  }
  return std::nullopt;
}

double RunResult::within() const {
  auto const found = std::ranges::find(profile.steps, StepAction::remeasure, &ProfileStep::action);
  return found == profile.steps.end() ? ProfileStep{}.within : found->within;
}

std::optional<double> RunResult::asked_rbw(std::size_t step) const {
  auto const &rbw = profile.steps[step].conditions.rbw;
  return rbw ? std::optional{edge_hz(*rbw, inputs)} : std::nullopt;
}

bool RunResult::takes_single_rbw(std::size_t step) const {
  auto const &about = profile.steps[step];
  auto const asked = asked_rbw(step);
  if(about.action != StepAction::sweep || about.conditions.detector != "rms" || !asked || !(*asked > single_rbw)) {
    return false;
  }
  return std::ranges::all_of(limits, [&](RunLimit const &one) {
    bool const held = std::ranges::any_of(
        steps[step].windows, [&one](RunWindow const &window) { return one.limit.start < window.span.to && one.limit.stop > window.span.from; });
    return !held || one.limit.bandwidth.value_or(*asked) >= single_rbw;
  });
}

bool RunResult::judges(std::size_t step) const {
  auto const &one = profile.steps[step];
  return one.action == StepAction::sweep || (one.action == StepAction::obw && (!one.inside.empty() || one.min_width));
}

StepVerdict RunResult::step_verdict(std::size_t step) const {
  StepVerdict out;
  auto const action = profile.steps[step].action;
  if(!judges(step) && action != StepAction::remeasure) {
    return out;
  }
  out.worst = worst_of_step(*this, step);
  if(steps[step].state != StepState::measured || awaits_again(*this, step)) {
    return out;
  }
  if(action == StepAction::obw) {
    out.passed = steps[step].fits;
  } else if(out.worst && out.worst->margin < 0) {
    out.passed = false;
  } else if(out.worst && steps[step].covered) {
    out.passed = true;
  }
  return out;
}

RunVerdict RunResult::verdict() const {
  RunVerdict out;
  std::size_t chosen = 0;
  std::size_t passing = 0;
  for(std::size_t index = 0; index < steps.size(); ++index) {
    if(!judges(index)) {
      continue;
    }
    ++out.total;
    chosen += steps[index].chosen ? 1U : 0U;
    auto const passed = step_verdict(index).passed;
    out.judged += passed ? 1U : 0U;
    passing += passed == true ? 1U : 0U;
    if(passed == false) {
      out.passed = false;
    }
  }
  if(!out.passed && chosen > 0 && passing == chosen) {
    out.passed = true;
  }
  return out;
}

std::vector<LimitPiece> RunResult::limit_pieces() const {
  std::vector<LimitPiece> out;
  auto const carrier = reference();
  for(std::size_t index = 0; index < steps.size(); ++index) {
    if(profile.steps[index].action != StepAction::sweep || !steps[index].chosen) {
      continue;
    }
    for(std::size_t window = 0; window < steps[index].windows.size(); ++window) {
      Interval const span = steps[index].windows[window].span;
      for(std::size_t limit = 0; limit < limits.size(); ++limit) {
        Interval const held{.from = std::max(span.from, limits[limit].limit.start), .to = std::min(span.to, limits[limit].limit.stop)};
        LimitPiece piece{.step = index, .from = held.from, .to = held.to, .margin = {}, .state = {}};
        auto const low = level_of(limits[limit], carrier, piece.from);
        auto const high = level_of(limits[limit], carrier, piece.to);
        if(!(piece.to > piece.from) || !low || !high) {
          continue;
        }
        piece.margin = margin_of(*this, piece, steps[piece.step].windows[window], limit);
        piece.state = line_state(piece.margin, within());
        piece.y = *low;
        piece.y2 = *high;
        if(auto const bend = bend_of(limits[limit], carrier, held)) {
          LimitPiece first = piece;
          first.to = *bend;
          first.y2 = level_of(limits[limit], carrier, *bend).value_or(*low);
          out.push_back(first);
          piece.from = *bend;
          piece.y = first.y2;
        }
        out.push_back(piece);
      }
    }
  }
  return out;
}

std::optional<std::size_t> RunResult::limit_without_reference() const {
  auto const relative = [](ProfileLimit const &one) { return one.limit.unit == "dBc" || one.or_dbc.has_value(); };
  auto const place = std::ranges::find_if(profile.limits, relative);
  if(place == profile.limits.end() || reference()) {
    return std::nullopt;
  }
  for(std::size_t index = 0; index < steps.size(); ++index) {
    auto const action = profile.steps[index].action;
    if(steps[index].chosen && action == StepAction::power) {
      return std::nullopt;
    }
    if(steps[index].chosen && action == StepAction::sweep) {
      break;
    }
  }
  return static_cast<std::size_t>(place - profile.limits.begin());
}

void take_smallest(std::vector<std::optional<double>> &into, std::vector<std::optional<double>> const &more) {
  into.resize(more.size());
  for(std::size_t place = 0; place < more.size(); ++place) {
    if(auto const &one = more[place]) {
      into[place] = std::min(into[place].value_or(*one), *one);
    }
  }
}

bool noise_near_limit(Judged const &judged) {
  auto const margin = noise_margin(judged);
  return margin && *margin < noise_under_limit_db;
}

FinalLevel final_level(Trace const &trace, JudgeRules const &rules, double at_x, FinalRead const &read) {
  FinalLevel out;
  auto const bandwidth = bandwidth_at(rules, at_x);
  double level = -std::numeric_limits<double>::infinity();
  if(read.zero_span) {
    if(bandwidth && rules.rbw * bandwidth_slack < *bandwidth) {
      out.warnings.emplace_back("the RBW is below the reference bandwidth, final levels read low");
    }
    if(bandwidth && rules.rbw > *bandwidth * bandwidth_slack) {
      out.warnings.emplace_back("the RBW is wider than the reference bandwidth, final levels of noise read high");
    }
    if(!trace.level.empty()) {
      double const top = std::ranges::max(trace.level);
      double const least = read.on_above ? top + *read.on_above : -std::numeric_limits<double>::infinity();
      level = read.detector == "peak" ? top : mean_of(trace.level, least);
    }
  } else {
    auto const judged = judge_trace(trace, rules);
    double const near = std::max(rules.rbw, bandwidth.value_or(0) / 2);
    for(std::size_t point = 0; point < judged.x.size(); ++point) {
      if(std::abs(judged.x[point] - at_x) <= near && judged.level[point] > level) {
        level = judged.level[point];
      }
    }
  }
  if(std::isfinite(level)) {
    out.level = level;
  }
  return out;
}

std::optional<bool> fits_inside(ProfileStep const &step, Interval occupied, RunInputs const &inputs) {
  if(step.min_width && occupied.to - occupied.from < edge_hz(*step.min_width, inputs)) {
    return false;
  }
  if(step.inside == "width") {
    return occupied.to - occupied.from <= inputs.width.value_or(0);
  }
  if(step.inside == "channel") {
    double const half = inputs.width.value_or(0) / 2;
    return occupied.from >= inputs.carrier.value_or(0) - half && occupied.to <= inputs.carrier.value_or(0) + half;
  }
  if(step.inside == "band") {
    return occupied.from >= inputs.band_start.value_or(0) && occupied.to <= inputs.band_stop.value_or(0);
  }
  return step.min_width ? std::optional{true} : std::nullopt;
}

} // namespace rfbench::measure
