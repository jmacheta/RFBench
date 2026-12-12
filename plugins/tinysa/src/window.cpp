// The sweep window of a write (doc/plugins/tinysa.md §2b, device model §4.2): the start/stop/center/span entries
// plan one candidate window, the two edges go to the device in a safe order, and the entries report what landed.

#include "tinysa_internal.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

namespace {

// The entries of one write that move the sweep window (device model §4.2).
bool is_window_id(Id const &id) {
  return id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span";
}

} // namespace

// The entries of a write whose window cannot be applied stay rejected with the reason (device model §4.2).
void reject_window_entries(Values const &changes, WindowPlan const &window, std::vector<WriteResult> &results) {
  std::string message;
  if (!window.valid_types) {
    message = "start, stop, center and span want numbers";
  } else if (window.nonfinite) {
    message = "not a number";
  } else {
    message = "a negative span leaves no edge to keep";
  }
  for (std::size_t const index : window.indices) {
    results[index] = WriteResult{.id = changes[index].first, .outcome = Outcome::rejected, .value = Value{},
                                 .message = message}; // stays rejected (§4.2)
  }
}

// Sends the window's two edges, reordered so no intermediate window is invalid, and lands them in the copies; on a
// failed edge the window is read back so the copy does not stay on the pre-write value (§2b, §4.2).
Result<void> TinySaDevice::send_window(WindowPlan const &window, Progress &progress) {
  auto const send_edge = [&](bool stop_first) -> Result<void> {
    auto const body =
        ask(stop_first ? "sweep stop " + format_hz(window.stop_hz) : "sweep start " + format_hz(window.start_hz), progress);
    if (!body.has_value()) {
      return std::unexpected(body.error());
    }
    return Result<void>{};
  };
  bool const stop_first = window.start_hz > start_hz;
  auto applied = send_edge(stop_first);
  if (applied.has_value()) {
    applied = send_edge(!stop_first);
  }
  if (!applied.has_value()) {
    // The first edge may have reached the device: read the window back so the copy does not stay on the pre-write
    // value (§2b source of truth, §4.2 read-back). A failed re-read keeps the original error.
    if (auto const back = ask("sweep", progress); back.has_value()) {
      if (auto const read_back = parse_window(value_line(*back)); read_back.has_value()) {
        start_hz = (*read_back)[0];
        stop_hz = (*read_back)[1];
      }
    }
    return std::unexpected(applied.error());
  }
  start_hz = window.start_hz;
  stop_hz = window.stop_hz;
  return Result<void>{};
}

// One window entry's place in the candidate window: a span keeps the middle, an edge lands as written, the center
// keeps the span; a value outside the model range is clamped to the nearest limit and tracked in the plan (device
// model §4.2). An entry that would invert the window collapses it onto the written edge — the device's own rule (§2b).
void TinySaDevice::place_window_entry(Id const &id, double wanted, std::size_t index, WindowPlan &plan) const {
  ModelInfo const model = info();
  if (id == "sweep.span") {
    if (wanted < 0) {
      plan.rejected = true; // a negative span: there is no edge to keep (§2b, device model §4.2)
      return;
    }
    double const middle = (plan.start_hz + plan.stop_hz) / 2;
    double const span = std::min(wanted, model.f_max_hz - model.f_min_hz); // a span above the model range is the largest one
    if (span != wanted) {
      plan.clamped.push_back(index);
    }
    plan.start_hz = std::clamp(middle - (span / 2), model.f_min_hz, model.f_max_hz);
    plan.stop_hz = std::clamp(middle + (span / 2), model.f_min_hz, model.f_max_hz);
  } else {
    double const edge = std::clamp(wanted, model.f_min_hz, model.f_max_hz); // a written edge outside the model range is coerced to the nearest limit
    if (edge != wanted) {
      plan.clamped.push_back(index);
    }
    if (id == "sweep.start") {
      plan.start_hz = edge;
    } else if (id == "sweep.stop") {
      plan.stop_hz = edge;
    } else { // the center keeps the current span
      double const width = plan.stop_hz - plan.start_hz;
      double const raw_start = edge - (width / 2);
      double const raw_stop = edge + (width / 2);
      plan.start_hz = std::clamp(raw_start, model.f_min_hz, model.f_max_hz);
      plan.stop_hz = std::clamp(raw_stop, model.f_min_hz, model.f_max_hz);
      if (plan.start_hz != raw_start || plan.stop_hz != raw_stop) {
        plan.clamped.push_back(index); // the derived window left the model range
      }
    }
  }
  if (plan.start_hz > plan.stop_hz) { // the entry inverted the window
    if (id == "sweep.start") {
      plan.stop_hz = plan.start_hz; // the written edge wins, the other edge moves to it
      plan.coerced = true;
    } else if (id == "sweep.stop") {
      plan.start_hz = plan.stop_hz;
      plan.coerced = true;
    } else {
      plan.rejected = true; // a negative span: there is no edge to keep (§2b)
    }
  } else if (id == "sweep.start" || id == "sweep.stop") {
    plan.coerced = false; // a later edge entry that lands as written ends the collapse
  }
}

// The window a write's start/stop/center/span entries end with: all of them set one candidate, applied in request
// order on the window the device holds now.
WindowPlan TinySaDevice::plan_window(Values const &changes) const {
  WindowPlan plan;
  plan.start_hz = start_hz; // the window the device holds now seeds the candidate
  plan.stop_hz = stop_hz;
  for (auto const &[entry_index, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(entry_index);
    auto const &[id, value] = entry;
    if (!is_window_id(id)) {
      continue;
    }
    plan.indices.push_back(index);
    auto const wanted = parse_scalar_real(value);
    if (!wanted.has_value()) {
      plan.valid_types = false;
      continue;
    }
    if (!std::isfinite(*wanted)) {
      plan.nonfinite = true; // device model §4.2: a non-finite number is rejected, never clamped or sent
      continue;
    }
    place_window_entry(id, *wanted, index, plan);
  }
  return plan;
}

// The entries of an applied window report the window the device holds; an entry clamped into the model range is
// coerced with the value applied (§2b, device model §4.2).
void TinySaDevice::report_window_entry(Id const &id, std::size_t index, WindowPlan const &window, WriteState &state) {
  bool const collapsed = window.coerced;
  bool const clamped = std::ranges::find(window.clamped, index) != window.clamped.end();
  std::string message;
  if (collapsed) {
    message = "the window collapsed onto the written edge";
  } else if (clamped) {
    message = "the window was clamped to the model range";
  }
  state.results[index] = WriteResult{.id = id,
                                     .outcome = collapsed || clamped ? Outcome::coerced : Outcome::applied,
                                     .value = value_of(id),
                                     .message = std::move(message)};
}

} // namespace rfbench::plugins::tinysa