// How long the sweeps of a run take.

#include <algorithm>
#include <cmath>
#include <iterator>

#include "rfbench/measure/run.hpp"

namespace rfbench::measure {
namespace {

constexpr double same_rbw = 1.01;
constexpr std::size_t remembered = 16; // sweeps of one RBW, older ones count for half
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
  if(held.count >= remembered) {
    held = {.span = held.span / 2, .seconds = held.seconds / 2, .count = held.count / 2};
  }
  held.span += span;
  held.seconds += seconds;
  ++held.count;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): as add()
std::optional<double> SweepTimes::seconds(double span, double rbw) const {
  if(!(span > 0) || known.empty()) {
    return quickest;
  }
  auto const per_hz = [](auto const &entry) { return entry.second.seconds / entry.second.span; };
  auto const above = known.lower_bound(rbw);
  double rate = 0;
  if(above == known.begin()) {
    rate = per_hz(*above);
  } else if(above == known.end()) {
    rate = per_hz(*std::prev(above));
  } else {
    auto const below = std::prev(above);
    double const place = std::log(rbw / below->first) / std::log(above->first / below->first);
    rate = std::exp(std::lerp(std::log(per_hz(*below)), std::log(per_hz(*above)), place));
  }
  return std::max(quickest.value_or(0), rate * span);
}

bool SweepTimes::reaches(double rbw) const { return !known.empty() && known.begin()->first <= rbw * same_rbw; }

std::vector<std::uint32_t> to_remeasure(RunResult const &run, std::size_t step) {
  std::vector<std::uint32_t> out;
  for(RunEmission const &one : run.emissions) {
    if(!one.final && one.prescan_margin < run.profile.steps[step].within) {
      out.push_back(one.id);
    }
  }
  return out;
}

std::optional<double> step_seconds(RunResult const &run, std::size_t step, SweepTimes const &times) {
  ProfileStep const &about = run.profile.steps[step];
  double out = 0;
  if(about.action == StepAction::remeasure) {
    for(auto const id : to_remeasure(run, step)) {
      auto const emission = std::ranges::find(run.emissions, id, &RunEmission::id);
      double const rbw = run.asked_rbw(step).value_or(run.steps[emission->step].windows.front().rbw);
      auto const each = one_sweep(times, about, about.conditions.zero_span ? 0 : narrow_span * rbw, rbw);
      if(!each) {
        return std::nullopt;
      }
      out += *each * static_cast<double>(about.conditions.sweeps);
    }
    return out;
  }
  for(RunWindow const &window : run.steps[step].windows) {
    auto const parts = static_cast<double>(window.parts);
    auto const each = one_sweep(times, about, (window.span.to - window.span.from) / parts, window.rbw);
    if(!each) {
      return std::nullopt;
    }
    out += *each * parts * static_cast<double>(about.conditions.sweeps);
  }
  return out;
}

} // namespace rfbench::measure
