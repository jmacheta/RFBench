// The sweeps a window takes on a device.

#include <algorithm>
#include <cmath>
#include <limits>

#include "rfbench/measure/run.hpp"

namespace rfbench::measure {
namespace {

constexpr double spacing_slack = 1 + 1e-6;

/** At least `wanted` where the device has that many, else its most. */
double points_for(device::Parameter const &points, double wanted) {
  double top = 0;
  for(auto const &range : points.ranges) {
    top = std::max(top, range.max);
  }
  if(points.allowed.empty()) {
    return std::min(wanted, top);
  }
  double best = std::numeric_limits<double>::infinity();
  for(double const value : points.allowed) {
    top = std::max(top, value);
    if(value >= wanted) {
      best = std::min(best, value);
    }
  }
  return std::isfinite(best) ? best : top;
}

} // namespace

SweepSplit split_sweep(double span, double rbw, double have, device::Parameter const *points) {
  SweepSplit out;
  if(!(rbw > 0) || !(have > 1) || span / (have - 1) <= rbw * spacing_slack) {
    return out;
  }
  if(points != nullptr) {
    if(double const wanted = points_for(*points, std::ceil(span / rbw) + 1); wanted > have) {
      out.points = wanted;
      have = wanted;
    }
  }
  double const parts = std::ceil(span / (rbw * (have - 1) * spacing_slack));
  if(parts > static_cast<double>(max_parts)) {
    out.too_wide = true;
  } else {
    out.parts = static_cast<std::size_t>(std::max(parts, 1.0));
  }
  return out;
}

} // namespace rfbench::measure
