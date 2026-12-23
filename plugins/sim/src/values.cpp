// The log-scale coercion and the window plan of a write.

#include "sim_internal.hpp"

#include "rfbench/device/helpers.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string_view>
#include <vector>

namespace rfbench::plugins::sim {

using namespace rfbench::device;

/**
 * Returns the nearest allowed value on a log scale; the simulator coerces RBW this way.
 *
 * @param wanted the requested value; a non-positive one gives the smallest allowed
 * @param allowed the ladder, ascending
 *
 * @return the entry of allowed nearest to wanted on a log scale
 */
double nearest_on_log_scale(double wanted, std::vector<double> const &allowed) {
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
 * The window a write would end with: its window entries applied in request order on the current window; entries the
 * branches reject move nothing. A written edge outside the range is clamped to the nearest limit first. An edge entry
 * that would invert the window wins and the other edge collapses onto it — the sim's smallest span is 0.
 *
 * @param changes the requested values, in request order
 * @param current_start the window the device holds now, in Hz
 * @param current_stop the window the device holds now, in Hz
 *
 * @return the window plan: the ends it would have, whether an edge collapsed onto the written one, and whether a
 * negative span rejected every window entry of the write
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
    } else if(id == "sweep.center") { // the center keeps the current span, clamped to the schema range
      double const width = plan.stop - plan.start;
      plan.start = std::clamp(*wanted - (width / 2), 0.0, max_frequency_hz);
      plan.stop = std::clamp(*wanted + (width / 2), 0.0, max_frequency_hz);
    } else { // the span keeps the current center
      double const middle = (plan.start + plan.stop) / 2;
      plan.start = std::clamp(middle - (*wanted / 2), 0.0, max_frequency_hz);
      plan.stop = std::clamp(middle + (*wanted / 2), 0.0, max_frequency_hz);
    }
    if(plan.start > plan.stop) { // only an edge entry can invert the window; it wins, the other edge moves to it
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
