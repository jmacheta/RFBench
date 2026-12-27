#include "sim_internal.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/transport/contract.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string_view>
#include <tuple>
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

/**
 * An edge outside the range is clamped first. An edge that would invert the window wins and the other collapses onto it:
 * the smallest span is 0.
 */
WindowPlan plan_window(Values const &changes, double current_start, double current_stop) {
  WindowPlan plan{.start = current_start, .stop = current_stop};
  for(auto const &[id, value] : changes) {
    auto wanted = as_number(value);
    if(wanted.has_value() && !std::isfinite(*wanted)) {
      wanted.reset(); // the write rejects the entry, so it moves nothing
    }
    if(id == "sweep.span" && wanted.has_value() && *wanted < 0) {
      plan.rejected = true; // the write inverts without a written edge entry
      continue;
    }
    if(!is_window_id(id) || !wanted.has_value()) {
      continue;
    }
    if(id == "sweep.start") {
      plan.start = std::clamp(*wanted, 0.0, max_frequency_hz);
    } else if(id == "sweep.stop") {
      plan.stop = std::clamp(*wanted, 0.0, max_frequency_hz);
    } else if(id == "sweep.center") {
      std::tie(plan.start, plan.stop) = window_around(*wanted, plan.stop - plan.start, 0.0, max_frequency_hz);
    } else { // the span keeps the current center
      double const middle = (plan.start + plan.stop) / 2;
      plan.start = std::clamp(middle - (*wanted / 2), 0.0, max_frequency_hz);
      plan.stop = std::clamp(middle + (*wanted / 2), 0.0, max_frequency_hz);
    }
    if(plan.start > plan.stop) { // only an edge entry can invert the window
      if(id == "sweep.start") {
        plan.stop = plan.start;
      } else {
        plan.start = plan.stop;
      }
      plan.coerced = true;
    } else if(id == "sweep.start" || id == "sweep.stop") {
      plan.coerced = false; // a later edge entry that lands as written ends the collapse
    }
  }
  return plan;
}

} // namespace rfbench::plugins::sim
