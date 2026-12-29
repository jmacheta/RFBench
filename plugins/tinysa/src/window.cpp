#include "tinysa_internal.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

void reject_window_entries(Values const &changes, WindowPlan const &window, std::vector<WriteResult> &results) {
  std::string message;
  if(!window.valid_types) {
    message = "start, stop, center and span want numbers";
  } else if(window.nonfinite) {
    message = "not a number";
  } else {
    message = "a negative span leaves no edge to keep";
  }
  for(std::size_t const index : window.indices) {
    results[index] = WriteResult{.id = changes[index].first, .outcome = Outcome::rejected, .value = Value{}, .message = message};
  }
}

// The generator mode has a window of its own, and the device has its analyzer window back with `mode low input`.
Result<void> TinySaDevice::confirm_window(Progress &progress) {
  if(!window_unsure) {
    return {};
  }
  auto const body = ask("sweep", progress);
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  if(auto const window = parse_window(value_line(*body)); window.has_value()) {
    window_replaced = start_hz != (*window)[0] || stop_hz != (*window)[1];
    start_hz = (*window)[0];
    stop_hz = (*window)[1];
  }
  window_unsure = false;
  return {};
}

// Reordered so that no intermediate window is invalid.
Result<void> TinySaDevice::send_window(WindowPlan const &window, Progress &progress) {
  auto const send_edge = [&](bool stop_first) -> Result<void> {
    auto const body = ask(stop_first ? "sweep stop " + format_hz(window.stop_hz) : "sweep start " + format_hz(window.start_hz), progress);
    if(!body.has_value()) {
      return std::unexpected(body.error());
    }
    return Result<void>{};
  };
  bool const stop_first = window.start_hz > start_hz;
  auto applied = send_edge(stop_first);
  if(applied.has_value()) {
    applied = send_edge(!stop_first);
  }
  if(!applied.has_value()) {
    // The first edge may have reached the device. A failed re-read keeps the original error.
    if(auto const back = ask("sweep", progress); back.has_value()) {
      if(auto const read_back = parse_window(value_line(*back)); read_back.has_value()) {
        start_hz = (*read_back)[0];
        stop_hz = (*read_back)[1];
      }
    }
    return std::unexpected(applied.error());
  }
  start_hz = window.start_hz;
  stop_hz = window.stop_hz;
  window_unsure = false;
  return Result<void>{};
}

// An entry that would invert the window collapses it onto the written edge: the device's own rule.
void TinySaDevice::place_window_entry(Id const &id, double wanted, std::size_t index, WindowPlan &plan) const {
  ModelInfo const model = info();
  if(id == "sweep.span") {
    if(wanted < 0) {
      plan.rejected = true; // no edge to keep
      return;
    }
    double const middle = (plan.start_hz + plan.stop_hz) / 2;
    double const span = std::min(wanted, model.f_max_hz - model.f_min_hz);
    if(span != wanted) {
      plan.clamped.push_back(index);
    }
    plan.start_hz = std::clamp(middle - (span / 2), model.f_min_hz, model.f_max_hz);
    plan.stop_hz = std::clamp(middle + (span / 2), model.f_min_hz, model.f_max_hz);
  } else {
    double const edge = std::clamp(wanted, model.f_min_hz, model.f_max_hz);
    if(edge != wanted) {
      plan.clamped.push_back(index);
    }
    if(id == "sweep.start") {
      plan.start_hz = edge;
    } else if(id == "sweep.stop") {
      plan.stop_hz = edge;
    } else {
      double const span = plan.stop_hz - plan.start_hz;
      std::tie(plan.start_hz, plan.stop_hz) = window_around(edge, span, model.f_min_hz, model.f_max_hz);
      if(plan.stop_hz - plan.start_hz < span && edge == wanted) {
        plan.clamped.push_back(index); // the span did not fit around the center
      }
    }
  }
  if(plan.start_hz > plan.stop_hz) {
    if(id == "sweep.start") {
      plan.stop_hz = plan.start_hz; // the written edge wins
      plan.coerced = true;
    } else if(id == "sweep.stop") {
      plan.start_hz = plan.stop_hz;
      plan.coerced = true;
    } else {
      plan.rejected = true; // no edge to keep
    }
  } else if(id == "sweep.start" || id == "sweep.stop") {
    plan.coerced = false; // a later edge entry that lands as written ends the collapse
  }
}

WindowPlan TinySaDevice::plan_window(Values const &changes) const {
  WindowPlan plan;
  plan.start_hz = start_hz;
  plan.stop_hz = stop_hz;
  for(auto const &[entry_index, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(entry_index);
    auto const &[id, value] = entry;
    if(!is_window_id(id)) {
      continue;
    }
    plan.indices.push_back(index);
    auto const wanted = as_number(value);
    if(!wanted.has_value()) {
      plan.valid_types = false;
      continue;
    }
    if(!std::isfinite(*wanted)) {
      plan.nonfinite = true; // rejected, never clamped or sent
      continue;
    }
    place_window_entry(id, *wanted, index, plan);
  }
  return plan;
}

// Coerced when the value was clamped into the model range.
void TinySaDevice::report_window_entry(Id const &id, std::size_t index, WindowPlan const &window, WriteState &state) {
  bool const collapsed = window.coerced;
  bool const clamped = std::ranges::find(window.clamped, index) != window.clamped.end();
  std::string message;
  if(collapsed) {
    message = "the window collapsed onto the written edge";
  } else if(clamped) {
    message = "the window was clamped to the model range";
  }
  state.results[index] = WriteResult{
      .id = id, .outcome = collapsed || clamped ? Outcome::coerced : Outcome::applied, .value = value_of(id), .message = std::move(message)};
}

} // namespace rfbench::plugins::tinysa
