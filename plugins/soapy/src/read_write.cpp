// The read and the write of the soapy plugin (doc/plugins/soapy.md §4.2): the values a read reports, and the write whose
// entries act on the plugin's state in request order before the §3b derivation runs once over them.

#include "soapy_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

namespace {

// Numbers are equal when |lhs - rhs| <= value_tolerance_abs + value_tolerance_rel * |lhs| (the FSH's rule, fsh.md §2c).
constexpr double value_tolerance_abs = 1e-6;
constexpr double value_tolerance_rel = 1e-9;

// The equality of two values for an applied-or-coerced decision (the FSH's rule, fsh.md §2c).
bool values_equal(double lhs, double rhs) {
  return std::abs(lhs - rhs) <= value_tolerance_abs + (value_tolerance_rel * std::abs(lhs));
}

// A real out of a value: a double or an integer, nothing for the other alternatives.
std::optional<double> real_of(Value const &value) {
  if (auto const *number = std::get_if<double>(&value); number != nullptr) {
    return *number;
  }
  if (auto const *integer = std::get_if<std::int64_t>(&value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

// Value equality for the read-back comparison; the variant's own == needs one for Table, which the SDK does not declare.
bool value_equals(Value const &lhs, Value const &rhs) {
  if (lhs.index() != rhs.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &left) -> bool {
        using Alternative = std::decay_t<decltype(left)>;
        if constexpr (std::is_same_v<Alternative, Table>) {
          auto const &other = std::get<Table>(rhs);
          return left.columns == other.columns && left.rows == other.rows;
        } else {
          return left == std::get<Alternative>(rhs);
        }
      },
      lhs);
}

// The edge of the sweep window a write entry names (soapy.md §3b step 1).
WindowEdge window_edge_of(Id const &id) {
  if (id == "sweep.start") {
    return WindowEdge::start;
  }
  if (id == "sweep.stop") {
    return WindowEdge::stop;
  }
  if (id == "sweep.center") {
    return WindowEdge::center;
  }
  return WindowEdge::span;
}

} // namespace

// ---- read (§4.2) ----

Result<Values> SoapyDevice::read(std::span<const Id> ids, [[maybe_unused]] Progress &progress) {
  // Read from the device what it reports; fft_size, window and channel are plugin copies.
  frequency = sdr->get_frequency(soapysdr_rx, channel);
  sample_rate = sdr->get_sample_rate(soapysdr_rx, channel);
  bandwidth = sdr->get_bandwidth(soapysdr_rx, channel);
  gain = sdr->get_gain(soapysdr_rx, channel);
  for (std::string const &element : gain_elements) {
    element_gains[element] = sdr->get_gain(soapysdr_rx, channel, element);
  }
  antenna = sdr->get_antenna(soapysdr_rx, channel);
  provenance_valid = false; // the frames must carry what the read just reported (§3)

  Values out;
  if (ids.empty()) {
    for (Parameter const &param : built_schema.parameters) {
      if (param.access != Access::write) {
        out.emplace_back(param.id, value_of(param.id));
      }
    }
    return out;
  }
  for (Id const &id : ids) {
    bool const known = std::ranges::any_of(built_schema.parameters, [&](Parameter const &param) { return param.id == id; });
    if (!known) {
      return std::unexpected{Error{.code = Code::invalid_argument, .message = "soapy: not a parameter", .id = id}};
    }
    out.emplace_back(id, value_of(id));
  }
  return out;
}

// ---- write (§4.2) ----

Result<WriteReport> SoapyDevice::write(Values const &changes, Progress &progress) {
  // Only close/cancel abort a write (§4.1); pause and idle leave it to run.
  StopReason const stop = progress.stop_requested();
  if (stop == StopReason::close || stop == StopReason::cancel) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "soapy: the write was cancelled", .id = ""}};
  }
  WriteReport report;
  Values before;
  for (Parameter const &param : built_schema.parameters) {
    before.emplace_back(param.id, value_of(param.id));
  }
  // The window, RBW and sweep.points entries act on the plugin's state in request order (soapy.md §3b step 1); the
  // derivation of §3b runs once after the loop, and their results are filled in with what the plugin holds afterwards.
  WriteState state;
  state.center = center_hz;
  state.span = span_hz;
  state.rbw_target = rbw_target_hz;

  std::vector<WriteResult> results(changes.size());
  for (auto const &[entry_index, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
    auto applied = apply_change(index, entry.first, entry.second, state);
    if (!applied.has_value()) {
      return std::unexpected(applied.error());
    }
    results[index] = std::move(*applied);
  }

  std::string derive_error;
  bool const derived_ok = run_derivation(state, derive_error);
  fill_window_results(state, results, derived_ok, derive_error);
  fill_rbw_results(state, results, derived_ok, derive_error);
  fill_points_results(state, results);
  report.results = std::move(results);

  // A trace parameter change re-sizes the buffers (§3).
  if (state.trace_changed) {
    read_block = static_cast<std::size_t>(fft_size);
    prepare_trace();
  }
  // The buffered samples of a frequency, gain or antenna write carry the old settings: drop what is older than the stream
  // time now (§3). A rate write needs none of this — the driver restarts its own stream (Settings.cpp setSampleRate).
  if (state.settings_moved && stream != nullptr) {
    stale_before_ns = sdr->stream_time_ns(stream);
  }

  report_changes(report, before, state.channel_changed);
  return report;
}

// The write of one entry: the dispatch of soapy.md §3b step 1 and device model §4.2 — the unknown and the read-only ids
// are rejected here, every other id goes to the write of what it is.
Result<WriteResult> SoapyDevice::apply_change(std::size_t index, Id const &id, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = id;
  bool const known = std::ranges::any_of(built_schema.parameters, [&](Parameter const &param) { return param.id == id; });
  if (!known) {
    result.outcome = Outcome::rejected;
    result.message = "not a parameter";
    return result;
  }
  if (id.starts_with("info.") || id == "rf.frequency" || id == "rf.sample_rate" || id == "rf.bandwidth" ||
      id == "trace.fft_size") {
    result.outcome = Outcome::rejected;
    result.message = "read-only"; // the derived values of §3b show what the device does; they are not settings
    return result;
  }
  if (id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span") {
    return write_window_entry(index, id, value, state);
  }
  if (id == "rbw") {
    return write_rbw(index, value, state);
  }
  if (id == "ref_level" || id == "display.range") {
    return write_display_value(id, value);
  }
  if (id == "gain") {
    return write_gain(value, state);
  }
  if (id.starts_with("gain.")) {
    return write_element_gain(id, value, state);
  }
  if (id == "antenna") {
    return write_antenna(value, state);
  }
  if (id == "channel") {
    return write_channel(value, state);
  }
  if (id == "trace.window") {
    return write_trace_window(value, state);
  }
  if (id == "sweep.points") {
    return write_points(index, value, state);
  }
  if (id == "detector") {
    return write_detector(value);
  }
  if (id == "trace[1].mode") {
    return write_trace_mode(value);
  }
  if (id == "trace[1].average_count") {
    return write_average_count(value);
  }
  if (id == "sweep_time") {
    return write_sweep_time(value);
  }
  result.outcome = Outcome::rejected;
  result.message = "not writable";
  return result;
}

// The write of one sweep.start/stop/center/span entry: the request is clamped into the device's frequency range and
// recorded, and the window moves with it — a written edge wins and the other edge moves to it, a negative span rejects
// every window entry (soapy.md §3b step 1, device model §4.2).
WriteResult SoapyDevice::write_window_entry(std::size_t index, Id const &id, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = id;
  auto const number = real_of(value);
  WindowEdge const kind = window_edge_of(id);
  auto const freq_bounds = bounds_of(frequency_range);
  if (!number.has_value() || !std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  if (kind == WindowEdge::span && *number < 0) {
    state.window_rejected = true; // a negative span rejects every window entry (§3b step 1); the others follow below
    result.outcome = Outcome::rejected;
    result.message = "the window must end above its start";
    return result;
  }
  // Device model §4.2: a written edge outside the device's frequency range is coerced to the nearest limit; the
  // request stays as written in the entry, so the result comparison below reports the coercion.
  double const edge =
      kind != WindowEdge::span && freq_bounds.has_value() ? std::clamp(*number, freq_bounds->min, freq_bounds->max) : *number;
  state.window_entries.push_back(WindowEntry{.index = index, .wanted = *number, .kind = kind});
  state.window_touched = true;
  if (kind == WindowEdge::start) { // start keeps the stop
    double const stop_now = state.center + (state.span / 2);
    if (edge > stop_now) { // the written edge wins, the other edge moves to it (smallest span 0)
      state.span = 0;
      state.center = edge;
      state.window_coerced = true;
    } else {
      state.span = stop_now - edge;
      state.center = (edge + stop_now) / 2;
      state.window_coerced = false; // a later edge entry that lands as written ends the collapse
    }
  } else if (kind == WindowEdge::stop) { // stop keeps the start
    double const start_now = state.center - (state.span / 2);
    if (edge < start_now) {
      state.span = 0;
      state.center = edge;
      state.window_coerced = true;
    } else {
      state.span = edge - start_now;
      state.center = (start_now + edge) / 2;
      state.window_coerced = false;
    }
  } else if (kind == WindowEdge::center) { // center keeps the span
    state.center = edge;
  } else { // span keeps the center
    state.span = edge;
  }
  return result;
}

// The write of the rbw entry: the requested RBW, which the derivation resolves to the FFT size (§3b step 5).
WriteResult SoapyDevice::write_rbw(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "rbw";
  auto const number = real_of(value);
  if (!number.has_value() || !std::isfinite(*number) || *number <= 0) {
    result.outcome = Outcome::rejected;
    result.message = "not a positive number";
    return result;
  }
  state.rbw_entries.push_back(index);
  state.rbw_touched = true;
  state.rbw_target = *number;
  return result;
}

// The write of a plugin-side display value (ref_level, display.range, §4): no device call, no settings sequence.
WriteResult SoapyDevice::write_display_value(Id const &id, Value const &value) {
  WriteResult result;
  result.id = id;
  auto const number = real_of(value);
  if (!number.has_value() || !std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  if (id == "ref_level") {
    ref_level = *number;
  } else {
    display_range = *number;
  }
  result.outcome = Outcome::applied;
  result.value = Value{*number};
  return result;
}

// The write of the overall gain: clamped into the device's range (device model §4.2), set, and read back — the
// read-back decides applied or coerced.
WriteResult SoapyDevice::write_gain(Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "gain";
  auto const number = real_of(value);
  if (!number.has_value() || !std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  if (auto const set = sdr->set_gain(soapysdr_rx, channel, std::clamp(*number, gain_range.min, gain_range.max));
      !set.has_value()) {
    result.outcome = Outcome::rejected;
    result.message = set.error().message;
    return result;
  }
  gain = sdr->get_gain(soapysdr_rx, channel);
  result.outcome = std::abs(gain - *number) <= value_tolerance_abs ? Outcome::applied : Outcome::coerced;
  result.value = Value{gain};
  state.settings_moved = true;
  return result;
}

// The write of one gain element: its id maps to the device's element name, the request is clamped into the element's
// range (device model §4.2), set, and read back — the read-back decides applied or coerced.
WriteResult SoapyDevice::write_element_gain(Id const &id, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = id;
  auto const number = real_of(value);
  auto const found = gain_id_to_name.find(id);
  auto const element = found == gain_id_to_name.end() ? std::ranges::end(gain_elements) : std::ranges::find(gain_elements, found->second);
  auto const bounds = element == std::ranges::end(gain_elements)
                          ? SoapyRange{}
                          : gain_element_ranges[static_cast<std::size_t>(element - gain_elements.begin())];
  if (!number.has_value() || element == std::ranges::end(gain_elements)) {
    result.outcome = Outcome::rejected;
    result.message = "not a gain element";
    return result;
  }
  if (!std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  if (auto const set = sdr->set_gain(soapysdr_rx, channel, *element, std::clamp(*number, bounds.min, bounds.max));
      !set.has_value()) {
    // device model §4.2: a gain outside the element's range is coerced to the nearest limit
    result.outcome = Outcome::rejected;
    result.message = set.error().message;
    return result;
  }
  element_gains[*element] = sdr->get_gain(soapysdr_rx, channel, *element);
  result.outcome = std::abs(element_gains[*element] - *number) <= value_tolerance_abs ? Outcome::applied : Outcome::coerced;
  result.value = Value{element_gains[*element]};
  state.settings_moved = true;
  return result;
}

// The write of the antenna: the choice id maps to the device's antenna name, is set, and read back — the read-back
// decides applied or coerced (device model §4.2), not the request alone.
WriteResult SoapyDevice::write_antenna(Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "antenna";
  auto const *const text = std::get_if<std::string>(&value);
  if (text == nullptr || !antenna_id_to_name.contains(*text)) {
    result.outcome = Outcome::rejected;
    result.message = "not one of the antennas";
    return result;
  }
  if (auto const set = sdr->set_antenna(soapysdr_rx, channel, antenna_id_to_name[*text]); !set.has_value()) {
    result.outcome = Outcome::rejected;
    result.message = set.error().message;
    return result;
  }
  antenna = sdr->get_antenna(soapysdr_rx, channel);
  auto const found = antenna_name_to_id.find(antenna);
  result.outcome = found != antenna_name_to_id.end() && found->second == *text ? Outcome::applied : Outcome::coerced;
  result.value = found != antenna_name_to_id.end() ? Value{found->second} : Value{}; // as value_of reports it (§4)
  state.settings_moved = true;
  return result;
}

// The write of the channel: clamped into the device's channels (device model §4.2), and the stream is rebuilt here, so
// the entries after it in the same write reach the new channel (§4.2: in order).
Result<WriteResult> SoapyDevice::write_channel(Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "channel";
  auto const *const integer = std::get_if<std::int64_t>(&value);
  if (integer == nullptr) {
    result.outcome = Outcome::rejected;
    result.message = "not an integer";
    return result;
  }
  std::int64_t const clamped = std::clamp<std::int64_t>(*integer, 0, static_cast<std::int64_t>(num_channels) - 1);
  state.new_channel = static_cast<std::size_t>(clamped);
  result.outcome = clamped == *integer ? Outcome::applied : Outcome::coerced;
  result.value = Value{clamped};
  if (state.new_channel != channel) {
    if (auto const switched = switch_channel(state.new_channel); !switched.has_value()) {
      return std::unexpected(switched.error());
    }
    state.channel_changed = true;
  }
  return result;
}

// The write of the FFT window: one of the three the schema offers; a change re-sizes the buffers (§3).
WriteResult SoapyDevice::write_trace_window(Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "trace.window";
  auto const *const text = std::get_if<std::string>(&value);
  if (text == nullptr || (*text != "rectangle" && *text != "hann" && *text != "blackman_harris")) {
    result.outcome = Outcome::rejected;
    result.message = "not one of the windows";
    return result;
  }
  if (*text == "rectangle") {
    window = Window::rectangle;
  } else if (*text == "hann") {
    window = Window::hann;
  } else {
    window = Window::blackman_harris;
  }
  state.trace_changed = true;
  result.outcome = Outcome::applied;
  result.value = value_of(result.id);
  return result;
}

// The write of sweep.points: clamped into its range (device model §4.2); the request is then capped by the window's bin
// count — one bin per point above it — and the cap is filled in after the derivation, with the window and RBW entries,
// so a combined write reports the window it ends on (§3).
WriteResult SoapyDevice::write_points(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "sweep.points";
  auto const *const integer = std::get_if<std::int64_t>(&value);
  if (integer == nullptr) {
    result.outcome = Outcome::rejected;
    result.message = "not an integer";
    return result;
  }
  points = std::clamp<std::int64_t>(*integer, min_sweep_points, max_trace_points);
  state.points_entries.emplace_back(index, *integer);
  return result;
}

// The write of the detector: one of the four the schema offers; it combines the frame's bins into its points (§3).
WriteResult SoapyDevice::write_detector(Value const &value) {
  WriteResult result;
  result.id = "detector";
  auto const *const text = std::get_if<std::string>(&value);
  if (text == nullptr || (*text != "peak" && *text != "neg_peak" && *text != "sample" && *text != "rms")) {
    result.outcome = Outcome::rejected;
    result.message = "not one of the detectors";
    return result;
  }
  detector = *text;
  result.outcome = Outcome::applied;
  result.value = value_of(result.id);
  return result;
}

// The write of the trace mode: one of the four the schema offers; a mode write restarts the hold and average (§3).
WriteResult SoapyDevice::write_trace_mode(Value const &value) {
  WriteResult result;
  result.id = "trace[1].mode";
  auto const *const text = std::get_if<std::string>(&value);
  if (text == nullptr || (*text != "clear_write" && *text != "max_hold" && *text != "min_hold" && *text != "average")) {
    result.outcome = Outcome::rejected;
    result.message = "not one of the trace modes";
    return result;
  }
  trace_mode = *text;
  clear_trace_hold();
  result.outcome = Outcome::applied;
  result.value = value_of(result.id);
  return result;
}

// The write of the average count: clamped into its range (device model §4.2); the average mode combines that many
// frames' power (§3).
WriteResult SoapyDevice::write_average_count(Value const &value) {
  WriteResult result;
  result.id = "trace[1].average_count";
  auto const *const integer = std::get_if<std::int64_t>(&value);
  if (integer == nullptr) {
    result.outcome = Outcome::rejected;
    result.message = "not an integer";
    return result;
  }
  std::int64_t const clamped = std::clamp<std::int64_t>(*integer, 1, 1000);
  average_count = clamped;
  result.outcome = clamped == *integer ? Outcome::applied : Outcome::coerced;
  result.value = Value{clamped};
  return result;
}

// The write of the zero-span sweep time: clamped into its range (device model §4.2); it shapes the zero-span frame's
// x axis and its block count (§3).
WriteResult SoapyDevice::write_sweep_time(Value const &value) {
  WriteResult result;
  result.id = "sweep_time";
  auto const number = real_of(value);
  if (!number.has_value() || !std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  double const clamped = std::clamp(*number, min_sweep_time_s, max_sweep_time_s);
  sweep_time_s = clamped;
  result.outcome = values_equal(clamped, *number) ? Outcome::applied : Outcome::coerced;
  result.value = Value{clamped};
  return result;
}

// The derivation of §3b runs once per write that touched the window or the RBW; a rejected window with an RBW entry
// still derives, on the window the plugin holds. True when the device took the derivation's settings.
bool SoapyDevice::run_derivation(WriteState &state, std::string &derive_error) {
  bool const derives = state.rbw_touched || (!state.window_rejected && state.window_touched);
  if (!derives) {
    return false; // a write that moved neither the window nor the RBW sends nothing (§3b step 1)
  }
  Derivation const derived =
      state.window_rejected ? derive_window(center_hz, span_hz, state.rbw_target) : derive_window(state.center, state.span, state.rbw_target);
  if (!derived.ok) {
    derive_error = derived.rejection;
    return false;
  }
  if (!apply_derivation(derived, derive_error)) {
    // a failed Set rejects the entries; the settings are re-read, so a read shows what the device holds (§3b step 6)
    frequency = sdr->get_frequency(soapysdr_rx, channel);
    sample_rate = sdr->get_sample_rate(soapysdr_rx, channel);
    bandwidth = sdr->get_bandwidth(soapysdr_rx, channel);
    return false;
  }
  center_hz = derived.center;
  span_hz = derived.span;
  rbw_target_hz = state.rbw_target;
  stepped = derived.stepped;
  if (derived.fft_size != fft_size) {
    fft_size = derived.fft_size;
    read_block = static_cast<std::size_t>(fft_size);
    prepare_trace();
  }
  state.settings_moved = true; // the LO moved with the window: the buffered samples are stale (§3)
  return true;
}

// The window results: each entry is compared with what the plugin holds after the derivation (§3b).
void SoapyDevice::fill_window_results(WriteState const &state, std::vector<WriteResult> &results, bool derived_ok,
                                      std::string const &derive_error) const {
  double const final_start = center_hz - (span_hz / 2);
  double const final_stop = center_hz + (span_hz / 2);
  for (WindowEntry const &entry : state.window_entries) {
    WriteResult &result = results[entry.index];
    if (state.window_rejected) {
      result.outcome = Outcome::rejected;
      result.message = "the window must end above its start";
      continue;
    }
    if (!derived_ok) {
      result.outcome = Outcome::rejected;
      result.message = derive_error;
      continue;
    }
    double held = 0;
    switch (entry.kind) {
    case WindowEdge::start:
      held = final_start;
      break;
    case WindowEdge::stop:
      held = final_stop;
      break;
    case WindowEdge::center:
      held = center_hz;
      break;
    case WindowEdge::span:
      held = span_hz;
      break;
    }
    result.outcome = state.window_coerced || !values_equal(entry.wanted, held) ? Outcome::coerced : Outcome::applied;
    result.value = Value{held};
  }
}

// The RBW results: the entry applies when the resolved RBW is the request, and is coerced to the resolved one otherwise
// (§3b step 5).
void SoapyDevice::fill_rbw_results(WriteState const &state, std::vector<WriteResult> &results, bool derived_ok,
                                   std::string const &derive_error) {
  double const resolved_rbw = sample_rate > 0 && fft_size > 0 ? enbw_of(window) * sample_rate / static_cast<double>(fft_size) : 0.0;
  for (std::size_t const index : state.rbw_entries) {
    WriteResult &result = results[index];
    if (!derived_ok) {
      result.outcome = Outcome::rejected;
      result.message = derive_error;
      continue;
    }
    result.outcome = values_equal(resolved_rbw, state.rbw_target) ? Outcome::applied : Outcome::coerced;
    result.value = Value{resolved_rbw};
  }
}

// The sweep.points results: the cap is the window's bin count as the plugin holds it after the derivation, so a
// combined window write reports the count the delivered frame carries (device model: the value is as read back).
void SoapyDevice::fill_points_results(WriteState const &state, std::vector<WriteResult> &results) {
  for (auto const &[index, wanted] : state.points_entries) {
    WriteResult &result = results[index];
    std::int64_t const applied = std::min(points, static_cast<std::int64_t>(frame_bin_count()));
    result.outcome = applied == wanted ? Outcome::applied : Outcome::coerced;
    result.value = Value{applied};
  }
}

// Report what changed, by id: a channel write rebuilt the schema, so the old schema's order and size are not it (§4.2).
void SoapyDevice::report_changes(WriteReport &report, Values const &before, bool channel_changed) {
  bool shapes_changed = false;
  for (Parameter const &param : built_schema.parameters) {
    Value const now = value_of(param.id);
    Value const was = [&]() -> Value {
      auto const found = std::ranges::find_if(before, [&](auto const &entry) { return entry.first == param.id; });
      return found == before.end() ? Value{} : found->second;
    }();
    if (!value_equals(now, was)) {
      report.changed.emplace_back(param.id, now);
      shapes_changed = shapes_changed || param.shapes_data;
    }
  }
  report.schema_changed = channel_changed; // the new channel's ranges, gain elements and antennas are in the schema (§7)
  if (shapes_changed) {
    ++settings_sequence;
    provenance_valid = false; // the frames of the new run carry the new values (§3)
  }
  report.settings_sequence = settings_sequence;
}

Result<Values> SoapyDevice::run(Id const &action, [[maybe_unused]] Values const &arguments,
                                [[maybe_unused]] Progress &progress) {
  return std::unexpected{Error{.code = Code::unsupported, .message = "soapy: unknown action " + action, .id = action}};
}

} // namespace rfbench::plugins::soapy