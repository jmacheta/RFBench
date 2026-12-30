// The sweeps a window takes on a device.

#include <algorithm>
#include <cmath>
#include <limits>

#include "rfbench/measure/run.hpp"

namespace rfbench::measure {
namespace {

constexpr double spacing_slack = 1 + 1e-6;
constexpr double points_per_rbw = 2;      // or an emission between two points is missed
constexpr double most_points_per_rbw = 4; // a tone between two of them reads less than 0.2 dB low
constexpr double fewest_points = 101;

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
  double const apart = rbw / points_per_rbw;
  if(!(rbw > 0) || !(have > 1)) {
    return out;
  }
  if(span / (have - 1) <= apart * spacing_slack) {
    if(points != nullptr) {
      double const enough = points_for(*points, std::max(std::ceil(span / rbw * most_points_per_rbw) + 1, fewest_points));
      out.points = enough < have ? std::optional{enough} : std::nullopt;
    }
    return out;
  }
  if(points != nullptr) {
    if(double const wanted = points_for(*points, std::ceil(span / apart) + 1); wanted > have) {
      out.points = wanted;
      have = wanted;
    }
  }
  double const parts = std::ceil(span / (apart * (have - 1) * spacing_slack));
  if(parts > static_cast<double>(max_parts)) {
    out.too_wide = true;
  } else {
    out.parts = static_cast<std::size_t>(std::max(parts, 1.0));
  }
  return out;
}

} // namespace rfbench::measure
