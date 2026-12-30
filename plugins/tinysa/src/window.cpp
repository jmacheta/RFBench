#include "tinysa_internal.hpp"

#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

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

// Sent as one window. An entry that fails the check is refused alone.
Result<void> TinySaDevice::apply_window(Values const &changes, WriteState &state) {
  std::vector<std::pair<Id, double>> asked;
  std::vector<std::size_t> indices; // of the asked ones
  for(auto const index : iota(std::size_t{0}, changes.size())) {
    auto const &[id, value] = changes[index];
    if(!is_window_id(id)) {
      continue;
    }
    if(auto reason = check_change(current_schema.parameters, id, value); reason.has_value()) { // also: the mode has no window
      state.results[index] = WriteResult{.id = id, .outcome = Outcome::rejected, .value = Value{}, .message = std::move(*reason)};
      continue;
    }
    asked.emplace_back(id, as_number(value).value_or(0));
    indices.push_back(index);
  }
  if(asked.empty()) {
    return {};
  }
  ModelInfo const model = info();
  auto const plan = plan_window(asked, start_hz, stop_hz, WindowLimits{.low_hz = model.f_min_hz, .high_hz = model.f_max_hz, .step_hz = 1});
  if(plan.rejected) {
    for(std::size_t const index : indices) {
      state.results[index] = WriteResult{
          .id = changes[index].first, .outcome = Outcome::rejected, .value = Value{}, .message = "a negative span leaves no edge to keep"};
    }
    return {};
  }
  if(auto const sent = send_window(plan, state.progress); !sent.has_value()) {
    return sent;
  }
  sweep_start_hz.reset(); // the window commands move the device's one sweep window
  sweep_stop_hz.reset();
  if(measuring()) { // the measurement follows the window's middle
    if(auto const again = ask(measure_command(), state.progress); !again.has_value()) {
      return std::unexpected(again.error());
    }
  }
  // The device recomputes the auto RBW and the sweep time from the span.
  state.read_back |= read_rbw | read_sweep_time;
  for(auto const entry : iota(std::size_t{0}, asked.size())) {
    auto const &[id, wanted] = asked[entry];
    constexpr double rounding_hz = 1; // the edges are whole Hz
    bool const moved = std::abs(as_number(value_of(id)).value_or(0) - wanted) > rounding_hz;
    std::string message;
    if(plan.collapsed) {
      message = "the window collapsed onto the written edge";
    } else if(moved) {
      message = "the window holds another value";
    }
    state.results[indices[entry]] = WriteResult{
        .id = id, .outcome = plan.collapsed || moved ? Outcome::coerced : Outcome::applied, .value = value_of(id), .message = std::move(message)};
  }
  return {};
}

} // namespace rfbench::plugins::tinysa
