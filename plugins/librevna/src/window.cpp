// The window a write's start, stop, center and span entries end with (librevna.md §2c, device model §4.2).

#include "librevna_internal.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

bool is_window_id(Id const &id) { return id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span"; }

struct Edges {
  double start_hz;
  double stop_hz;
};

// The window one entry asks for, on the window `from`.
Edges requested(Id const &id, double wanted, Edges from) {
  if (id == "sweep.start") {
    return {.start_hz = wanted, .stop_hz = from.stop_hz};
  }
  if (id == "sweep.stop") {
    return {.start_hz = from.start_hz, .stop_hz = wanted};
  }
  if (id == "sweep.center") {
    double const half = (from.stop_hz - from.start_hz) / 2;
    return {.start_hz = wanted - half, .stop_hz = wanted + half};
  }
  double const center = (from.start_hz + from.stop_hz) / 2;
  return {.start_hz = center - (wanted / 2), .stop_hz = center + (wanted / 2)};
}

} // namespace

WindowPlan plan_window(Values const &changes, std::vector<bool> const &valid, HzRange held, HzRange allowed) {
  double const min_hz = allowed.low_hz;
  double const max_hz = allowed.high_hz;
  WindowPlan plan{.indices = {}, .start_hz = held.low_hz, .stop_hz = held.high_hz, .collapsed = false, .rejected = false};
  for (auto const &[index, change] : enumerate(changes)) {
    auto const &[id, value] = change;
    auto const wanted = number_of(value);
    if (!is_window_id(id) || !wanted.has_value() || (!valid.empty() && !valid.at(static_cast<std::size_t>(index)))) {
      continue;
    }
    plan.indices.push_back(static_cast<std::size_t>(index));
    if (id == "sweep.span" && wanted.value() < 0) {
      plan.rejected = true;
      continue;
    }
    auto edges = requested(id, wanted.value(), Edges{.start_hz = plan.start_hz, .stop_hz = plan.stop_hz});
    bool const clamped = edges.start_hz < min_hz || edges.stop_hz > max_hz || edges.start_hz > max_hz || edges.stop_hz < min_hz;
    edges.start_hz = std::round(std::clamp(edges.start_hz, min_hz, max_hz));
    edges.stop_hz = std::round(std::clamp(edges.stop_hz, min_hz, max_hz));
    bool const is_edge = id == "sweep.start" || id == "sweep.stop";
    bool const inverted = edges.start_hz > edges.stop_hz;
    if (inverted) {
      (id == "sweep.start" ? edges.stop_hz : edges.start_hz) = id == "sweep.start" ? edges.start_hz : edges.stop_hz; // the written edge wins
      plan.collapsed = true;
    } else if (is_edge && !clamped) {
      plan.collapsed = false;
    }
    plan.start_hz = edges.start_hz;
    plan.stop_hz = edges.stop_hz;
  }
  return plan;
}

} // namespace rfbench::plugins::librevna
