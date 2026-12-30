#include "sim_internal.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/transport/contract.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

namespace rfbench::plugins::sim {

using namespace rfbench::device;

/** `allowed` ascends; a value that is not positive gives its first entry. */
double nearest_on_log_scale(double wanted, std::vector<double> const &allowed) {
  RFBENCH_ASSERT(!allowed.empty());
  double best = allowed.front();
  if(wanted > 0) {
    double best_distance = std::numeric_limits<double>::infinity();
    for(double const value : allowed) {
      double const distance = std::abs(std::log(value) - std::log(wanted));
      if(distance < best_distance) {
        best = value;
        best_distance = distance;
      }
    }
  }
  return best;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the edges of one window
void settle_window(std::vector<WriteResult> &results, double &start_hz, double &stop_hz) {
  constexpr double rounding_hz = 1e-3; // of a center or a span made from two edges
  std::vector<std::pair<Id, double>> asked;
  for(WriteResult const &entry : results) {
    if(is_window_id(entry.id) && entry.outcome != Outcome::rejected) {
      asked.emplace_back(entry.id, as_number(entry.value).value_or(0));
    }
  }
  WindowPlan const plan = plan_window(asked, start_hz, stop_hz, WindowLimits{.low_hz = 0, .high_hz = max_frequency_hz});
  if(!plan.rejected) {
    start_hz = plan.start_hz;
    stop_hz = plan.stop_hz;
  }
  auto const held = [&](Id const &id) {
    if(id == "sweep.start") {
      return start_hz;
    }
    if(id == "sweep.stop") {
      return stop_hz;
    }
    return id == "sweep.center" ? (start_hz + stop_hz) / 2 : stop_hz - start_hz;
  };
  auto wanted = asked.cbegin();
  for(WriteResult &result : results) {
    if(!is_window_id(result.id) || result.outcome == Outcome::rejected) {
      continue;
    }
    double const now = held(result.id);
    result.value = Value{now};
    if(plan.rejected) {
      result.outcome = Outcome::rejected;
      result.message = "the window must end above its start";
    } else if(plan.collapsed) {
      result.outcome = Outcome::coerced;
      result.message = "the window collapsed onto the written edge";
    } else {
      result.outcome = std::abs(now - wanted->second) < rounding_hz ? Outcome::applied : Outcome::coerced;
    }
    ++wanted;
  }
}

} // namespace rfbench::plugins::sim
