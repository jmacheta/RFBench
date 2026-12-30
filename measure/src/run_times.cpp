// How long the sweeps of a run take.

#include <algorithm>
#include <cmath>
#include <utility>

#include "rfbench/measure/run.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::measure {
namespace {

constexpr double same_rbw = 1.01;
constexpr std::size_t remembered = 16; // sweeps of one RBW, older ones count for half
constexpr double spans_told = 10;      // a sweep tells the time of spans up to this many times its own
constexpr double narrow_span = 20;     // RBWs a remeasure sweep spans without zero span

/** Seconds of one sweep of a step, not less than the sweep time it asks. */
std::optional<double> one_sweep(SweepTimes const &times, ProfileStep const &step, double span, double rbw) {
  auto const known = times.seconds(span, rbw);
  return known ? std::optional{std::max(*known, step.conditions.sweep_time.value_or(0))} : std::nullopt;
}

} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the order of seconds() and then the time
void SweepTimes::add(double span, double rbw, double seconds) {
  if(!(seconds > 0)) {
    return;
  }
  quickest = std::min(quickest.value_or(seconds), seconds);
  if(!(span > 0) || !(rbw > 0)) {
    return;
  }
  auto found = known.lower_bound(rbw / same_rbw);
  if(found == known.end() || found->first > rbw * same_rbw) {
    found = known.emplace(rbw, Known{}).first;
  }
  Known &held = found->second;
  if(span > spans_told * held.widest) {
    held = {};
  } else if(span < held.widest / spans_told) {
    return;
  }
  if(held.count >= remembered) {
    held = {.widest = held.widest, .span = held.span / 2, .seconds = held.seconds / 2, .count = held.count / 2};
  }
  held.widest = std::max(held.widest, span);
  held.span += span;
  held.seconds += seconds;
  ++held.count;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): as add()
std::optional<double> SweepTimes::seconds(double span, double rbw) const {
  if(!(span > 0)) {
    return quickest;
  }
  std::optional<std::pair<double, double>> below; // RBW and seconds per Hz
  std::optional<std::pair<double, double>> above;
  for(auto const &[known_rbw, held] : known) {
    if(span > spans_told * held.widest) {
      continue;
    }
    std::pair const here{known_rbw, held.seconds / held.span};
    if(known_rbw < rbw) {
      below = here;
    } else if(!above) {
      above = here;
    }
  }
  if(!below && !above) {
    return std::nullopt;
  }
  double rate = below ? below->second : above->second;
  if(below && above) {
    double const place = std::log(rbw / below->first) / std::log(above->first / below->first);
    rate = std::exp(std::lerp(std::log(below->second), std::log(above->second), place));
  }
  return std::max(quickest.value_or(0), rate * span);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): as add()
bool SweepTimes::reaches(double span, double rbw) const {
  return std::ranges::any_of(known, [&](auto const &entry) { return entry.first <= rbw * same_rbw && span <= spans_told * entry.second.widest; });
}

std::vector<std::uint32_t> to_remeasure(RunResult const &run, std::size_t step) {
  RFBENCH_ASSERT(step < run.steps.size());
  std::vector<std::uint32_t> out;
  for(RunEmission const &one : run.emissions) {
    if(!one.final && one.prescan_margin < run.profile.steps[step].within) {
      out.push_back(one.id);
    }
  }
  return out;
}

std::optional<double> step_seconds(RunResult const &run, std::size_t step, SweepTimes const &times) {
  RFBENCH_ASSERT(step < run.steps.size());
  ProfileStep const &about = run.profile.steps[step];
  // A single sweep was timed with the move before it.
  double const move = about.conditions.sweeps > 1 ? times.change_seconds() : 0;
  double out = 0;
  if(about.action == StepAction::remeasure) {
    for(auto const id : to_remeasure(run, step)) {
      auto const emission = std::ranges::find(run.emissions, id, &RunEmission::id);
      double const rbw = run.asked_rbw(step).value_or(run.steps[emission->step].windows.front().rbw);
      auto const each = one_sweep(times, about, about.conditions.zero_span ? 0 : narrow_span * rbw, rbw);
      if(!each) {
        return std::nullopt;
      }
      out += move + (*each * static_cast<double>(about.conditions.sweeps));
    }
    return out;
  }
  for(RunWindow const &window : run.steps[step].windows) {
    auto const parts = static_cast<double>(window.parts);
    auto const each = one_sweep(times, about, window.span.width() / parts, window.rbw);
    if(!each) {
      return std::nullopt;
    }
    out += parts * (move + (*each * static_cast<double>(about.conditions.sweeps)));
  }
  return out;
}

} // namespace rfbench::measure
