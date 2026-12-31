// The verdicts of a run and the pieces of its limit lines.

#include <algorithm>
#include <cmath>
#include <limits>

#include "rfbench/measure/run.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::measure {
namespace {

constexpr double noise_under_limit_db = 12;

/** Whether an emission of this step, or one this step measures again, has no final level yet. */
bool awaits_again(RunResult const &run, std::size_t step) {
  for(std::size_t index = 0; index < run.steps.size(); ++index) {
    auto const &one = run.profile.steps[index];
    if(one.action != StepAction::remeasure || !run.steps[index].chosen) {
      continue;
    }
    if(std::ranges::any_of(run.emissions, [&](RunEmission const &emission) {
         return (index == step || emission.step == step) && !emission.final && emission.prescan_margin < one.within;
       })) {
      return true;
    }
  }
  return false;
}

/** Whether a window of this step, or one this step measures again, left a passing emission near its limit out of the list. */
bool leaves_out(RunResult const &run, std::size_t step) {
  for(std::size_t index = 0; index < run.steps.size(); ++index) {
    auto const &one = run.profile.steps[index];
    if(one.action != StepAction::remeasure || !run.steps[index].chosen) {
      continue;
    }
    for(std::size_t other = 0; other < run.steps.size(); ++other) {
      if((index == step || other == step) && std::ranges::any_of(run.steps[other].windows, [&one](RunWindow const &window) {
           return window.beyond.has_value() && window.beyond->passed() && window.beyond->margin < one.within;
         })) {
        return true;
      }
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
  bool const listed = out.has_value();
  for(RunWindow const &window : run.steps[step].windows) {
    if(auto const &one = listed ? window.beyond : window.worst) {
      take(*one);
    }
  }
  return out;
}

/** Whether a limit in dBc over the step's windows has no carrier level to count from. */
bool lacks_reference(RunResult const &run, std::size_t step) {
  return !run.reference() && std::ranges::any_of(run.limits, [&](RunLimit const &one) {
    return one.limit.unit == "dBc" && std::ranges::any_of(run.steps[step].windows, [&one](RunWindow const &window) {
             return one.limit.start < window.span.to && one.limit.stop > window.span.from;
           });
  });
}

/** Whether the emission's level counts in the bandwidth of `limit` too: the prescan's is in that of the limit it was judged by. */
bool counts_alike(RunResult const &run, RunEmission const &emission, std::size_t limit) {
  auto const judge =
      std::ranges::find_if(run.limits, [&](RunLimit const &one) { return level_of(one, run.reference(), emission.found.x) == emission.found.limit; });
  return emission.final || judge == run.limits.end() || judge->limit.bandwidth == run.limits[limit].limit.bandwidth;
}

/** The margin of one limit over one window; an emission stands for its piece, with the level measured last. */
std::optional<double> margin_of(RunResult const &run, LimitPiece const &piece, RunWindow const &window, std::size_t limit) {
  std::optional<double> out;
  auto const swept = limit < window.margins.size() ? window.margins[limit] : std::nullopt;
  auto const take = [&](RunEmission const &emission) {
    if(emission.step == piece.step && emission.found.x >= piece.from && emission.found.x <= piece.to) {
      auto const level = level_of(run.limits[limit], run.reference(), emission.found.x);
      if(level && counts_alike(run, emission, limit)) {
        double const margin = *level - emission.found.level;
        out = std::min(out.value_or(margin), margin);
      }
    }
  };
  std::ranges::for_each(run.emissions, take);
  // Not listed: it counts for its piece too.
  if(window.beyond.has_value()) {
    take({.step = piece.step, .found = *window.beyond});
  }
  return out ? out : swept;
}

/** Where a sloped limit crosses the level that holds it up within from…to: the drawn line bends there. */
std::optional<double> bend_of(RunLimit const &limit, std::optional<double> reference, Interval within) {
  std::optional<double> floor = limit.or_dbm;
  if(limit.or_dbc && reference) {
    floor = std::max(floor.value_or(*reference + *limit.or_dbc), *reference + *limit.or_dbc);
  }
  bool const relative = limit.limit.unit == "dBc";
  if(!floor || (relative && !reference)) {
    return std::nullopt;
  }
  double const above = (relative ? *reference : 0) - *floor;
  double const low = limit.limit.level_at(within.from) + above;
  double const high = limit.limit.level_at(within.to) + above;
  if(!(low * high < 0)) {
    return std::nullopt;
  }
  return std::lerp(within.from, within.to, low / (low - high));
}

// Where one limit line crosses one window, in two pieces where it bends.
struct Crossing {
  std::size_t step;
  std::size_t window;
  std::size_t limit;
};

void add_pieces(std::vector<LimitPiece> &out, RunResult const &run, Crossing const &cross, std::optional<double> carrier) {
  RunLimit const &line = run.limits[cross.limit];
  RunWindow const &window = run.steps[cross.step].windows[cross.window];
  Interval const held{.from = std::max(window.span.from, line.limit.start), .to = std::min(window.span.to, line.limit.stop)};
  LimitPiece piece{.step = cross.step, .from = held.from, .to = held.to, .margin = {}, .state = {}};
  auto const low = level_of(line, carrier, piece.from);
  auto const high = level_of(line, carrier, piece.to);
  if(!(piece.to > piece.from) || !low || !high) {
    return;
  }
  piece.margin = margin_of(run, piece, window, cross.limit);
  piece.state = line_state(piece.margin, run.within());
  piece.y = *low;
  piece.y2 = *high;
  if(auto const bend = bend_of(line, carrier, held)) {
    LimitPiece first = piece;
    first.to = *bend;
    first.y2 = level_of(line, carrier, *bend).value_or(*low);
    out.push_back(first);
    piece.from = *bend;
    piece.y = first.y2;
  }
  out.push_back(piece);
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
  RFBENCH_ASSERT(step < profile.steps.size());
  auto const &rbw = profile.steps[step].conditions.rbw;
  return rbw ? std::optional{edge_hz(*rbw, inputs)} : std::nullopt;
}

bool RunResult::takes_single_rbw(std::size_t step) const {
  RFBENCH_ASSERT(step < steps.size() && steps.size() == profile.steps.size());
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
  RFBENCH_ASSERT(step < profile.steps.size());
  auto const &one = profile.steps[step];
  return one.action == StepAction::sweep || (one.action == StepAction::obw && (!one.inside.empty() || one.min_width));
}

StepVerdict RunResult::step_verdict(std::size_t step) const {
  RFBENCH_ASSERT(step < steps.size() && steps.size() == profile.steps.size());
  StepVerdict out;
  auto const action = profile.steps[step].action;
  if(!judges(step) && action != StepAction::remeasure) {
    return out;
  }
  out.worst = worst_of_step(*this, step);
  bool const waits = awaits_again(*this, step);
  if(steps[step].state != StepState::measured || (waits && action != StepAction::remeasure)) {
    return out;
  }
  if(action == StepAction::obw) {
    // A window swept in part can only hide width: it can fail, not pass.
    if(steps[step].fits == false || steps[step].covered) {
      out.passed = steps[step].fits;
    }
  } else if(out.worst && !out.worst->passed()) {
    out.passed = false;
  } else if(out.worst && steps[step].covered && !waits && !leaves_out(*this, step) && !lacks_reference(*this, step)) {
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
      for(std::size_t limit = 0; limit < limits.size(); ++limit) {
        add_pieces(out, *this, {.step = index, .window = window, .limit = limit}, carrier);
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
  RFBENCH_ASSERT(into.empty() || into.size() == more.size());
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

std::optional<bool> fits_inside(ProfileStep const &step, Interval occupied, RunInputs const &inputs) {
  if(step.min_width && occupied.width() < edge_hz(*step.min_width, inputs)) {
    return false;
  }
  // parse_inputs guarantees what `inside` names.
  if(step.inside == "width") {
    return occupied.width() <= inputs.width.value_or(0);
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
