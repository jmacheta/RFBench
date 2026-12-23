// The read and the write of the soapy plugin: the values a read reports, and the write whose entries act on the
// plugin's state in request order before the derivation runs once over them.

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

// Numbers are equal when |lhs - rhs| <= value_tolerance_abs + value_tolerance_rel * |lhs| (the same tolerance as the
// fsh plugin).
constexpr double value_tolerance_abs = 1e-6;
constexpr double value_tolerance_rel = 1e-9;

// The equality of two values for an applied-or-coerced decision (the same tolerance as the fsh plugin).
bool values_equal(double lhs, double rhs) { return std::abs(lhs - rhs) <= value_tolerance_abs + (value_tolerance_rel * std::abs(lhs)); }

// A real out of a value: a double or an integer, nothing for the other alternatives.
std::optional<double> real_of(Value const &value) {
  if(auto const *number = std::get_if<double>(&value); number != nullptr) {
    return *number;
  }
  if(auto const *integer = std::get_if<std::int64_t>(&value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

// Value equality for the read-back comparison; the variant's own == needs one for Table, which the SDK does not declare.
bool value_equals(Value const &lhs, Value const &rhs) {
  if(lhs.index() != rhs.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &left) -> bool {
        using Alternative = std::decay_t<decltype(left)>;
        if constexpr(std::is_same_v<Alternative, Table>) {
          auto const &other = std::get<Table>(rhs);
          return left.columns == other.columns && left.rows == other.rows;
        } else {
          return left == std::get<Alternative>(rhs);
        }
      },
      lhs);
}

// The edge of the sweep window a write entry names.
WindowEdge window_edge_of(Id const &id) {
  if(id == "sweep.start") {
    return WindowEdge::start;
  }
  if(id == "sweep.stop") {
    return WindowEdge::stop;
  }
  if(id == "sweep.center") {
    return WindowEdge::center;
  }
  return WindowEdge::span;
}

} // namespace

// ---- read ----

Result<Values> SoapyDevice::read(std::span<Id const> ids, [[maybe_unused]] Progress &progress) {
  // Read from the device what it reports; fft_size, window and channel are plugin copies. The receive controls and the
  // sensors are refreshed with it.
  read_settings();
  refresh_sensors();

  Values out;
  if(ids.empty()) {
    for(Parameter const &param : built_schema.parameters) {
      if(param.access != Access::write) {
        out.emplace_back(param.id, value_of(param.id));
      }
    }
    return out;
  }
  for(Id const &id : ids) {
    bool const known = std::ranges::any_of(built_schema.parameters, [&](Parameter const &param) { return param.id == id; });
    if(!known) {
      return std::unexpected{Error{.code = Code::invalid_argument, .message = "soapy: not a parameter", .id = id}};
    }
    out.emplace_back(id, value_of(id));
  }
  return out;
}

// ---- write ----

Result<WriteReport> SoapyDevice::write(Values const &changes, Progress &progress) {
  // Only close/cancel abort a write; pause and idle leave it to run.
  StopReason const stop = progress.stop_requested();
  if(stop == StopReason::close || stop == StopReason::cancel) {
    return std::unexpected{Error{.code = Code::cancelled, .message = "soapy: the write was cancelled", .id = ""}};
  }
  WriteReport report;
  Values before;
  for(Parameter const &param : built_schema.parameters) {
    before.emplace_back(param.id, value_of(param.id));
    // A fault may have switched the output off since the clients were told: this write reports it then.
    if(param.id == "generator.output") {
      before.back().second = Value{reported_output};
    } else if(param.id == "generator.fault") {
      before.back().second = Value{reported_fault};
    }
  }
  // The window, RBW and sweep.points entries act on the plugin's state in request order; the derivation runs once after
  // the loop, and their results are filled in with what the plugin holds afterwards.
  WriteState state;
  state.center = center_hz;
  state.span = span_hz;
  state.rbw_target = rbw_target_hz;

  bool const held_sample_rate_auto = sample_rate_auto;
  bool const held_bandwidth_auto = bandwidth_auto;
  double const held_fixed_sample_rate = fixed_sample_rate;
  double const held_fixed_bandwidth = fixed_bandwidth;

  std::vector<WriteResult> results(changes.size());
  for(auto const &[entry_index, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
    auto applied = apply_change(index, entry.first, entry.second, state);
    if(!applied.has_value()) {
      if(generator != nullptr) {
        (void)generator->off(); // NOLINT(bugprone-unused-return-value): the write's own error is the one to report
      }
      return std::unexpected(applied.error());
    }
    results[index] = std::move(*applied);
  }

  std::string derive_error;
  bool const derived_ok = run_derivation(state, derive_error);
  if(!derived_ok) {
    // A refused write leaves the autos and the fixed values as they were.
    sample_rate_auto = held_sample_rate_auto;
    bandwidth_auto = held_bandwidth_auto;
    fixed_sample_rate = held_fixed_sample_rate;
    fixed_bandwidth = held_fixed_bandwidth;
  }
  fill_window_results(state, results, derived_ok, derive_error);
  fill_rbw_results(state, results, derived_ok, derive_error);
  fill_points_results(state, results);
  fill_rate_results(state, results, derived_ok, derive_error);
  fill_bandwidth_results(state, results, derived_ok, derive_error);
  fill_auto_results(state, results);
  apply_receive_chain(state, results); // the ratio and the LPF follow the rate, after the derivation
  switch_output_on(state, results);    // last: on the rate the whole write ends on
  report.results = std::move(results);

  // A trace parameter change re-sizes the buffers.
  if(state.trace_changed) {
    read_block = static_cast<std::size_t>(fft_size);
    prepare_trace();
  }
  // The buffered samples of a frequency, gain or antenna write carry the old settings: drop what is older than the
  // stream time now.
  if(state.settings_moved && stream != nullptr) {
    mark_stale();
  }

  report_changes(report, before, state.channel_changed || state.mimo_changed);
  return report;
}

// The write of one entry: the unknown and the read-only ids are rejected here, every other id goes to the write of what
// it is.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): a flat id-to-handler dispatch, one branch per parameter; splitting it would only scatter the table
Result<WriteResult> SoapyDevice::apply_change(std::size_t index, Id const &id, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = id;
  bool const known = std::ranges::any_of(built_schema.parameters, [&](Parameter const &param) { return param.id == id; });
  if(!known) {
    result.outcome = Outcome::rejected;
    result.message = "not a parameter";
    return result;
  }
  if(id == "generator.underruns" || id == "generator.fault") {
    result.outcome = Outcome::rejected;
    result.message = "read-only";
    return result;
  }
  if(id.starts_with("generator.")) {
    return write_generator(index, id, value, state);
  }
  if(id.starts_with("info.") || id.starts_with("status.") || id == "rf.frequency" || id == "trace.fft_size" || id == "clock.master_rate" ||
     id == "rf.rssi") {
    result.outcome = Outcome::rejected;
    result.message = "read-only"; // the derived values show what the device does; they are not settings
    return result;
  }
  if(id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span") {
    return write_window_entry(index, id, value, state);
  }
  if(id == "rf.sample_rate") {
    return write_sample_rate(index, value, state);
  }
  if(id == "rf.bandwidth") {
    return write_bandwidth(index, value, state);
  }
  if(id == "rf.sample_rate.auto" || id == "rf.bandwidth.auto") {
    return write_auto(index, id, value, state);
  }
  if(id == "rf.oversampling") {
    return write_oversampling(index, value, state);
  }
  if(id == "rf.gfir") {
    return write_gfir(index, value, state);
  }
  if(id == "rf.dc_offset_mode") {
    return write_dc_offset_mode(value, state);
  }
  if(id == "rf.dc_offset.re" || id == "rf.dc_offset.im") {
    return write_dc_offset_component(id, value, state);
  }
  if(id == "rf.iq_balance.re" || id == "rf.iq_balance.im") {
    return write_iq_balance_component(id, value, state);
  }
  if(id == "rf.iq_tracking") {
    return write_iq_tracking(value, state);
  }
  if(id == "agc.mode") {
    return write_agc_mode(value, state);
  }
  if(id == "rf.freq_correction") {
    return write_freq_correction(value, state);
  }
  if(id == "clock.source") {
    return write_clock_source(value);
  }
  if(id == "clock.reference_rate") {
    return write_clock_reference_rate(value);
  }
  if(id == "rbw") {
    return write_rbw(index, value, state);
  }
  if(id == "ref_level" || id == "display.range") {
    return write_display_value(id, value);
  }
  if(id == "gain") {
    return write_gain(value, state);
  }
  if(id.starts_with("gain.")) {
    return write_element_gain(id, value, state);
  }
  if(id == "antenna") {
    return write_antenna(value, state);
  }
  if(id == "rf.mimo") {
    return write_mimo(value, state);
  }
  if(id == "channel") {
    return write_channel(value, state);
  }
  if(id == "trace.window") {
    return write_trace_window(value, state);
  }
  if(id == "sweep.points") {
    return write_points(index, value, state);
  }
  if(id == "detector") {
    return write_detector(value);
  }
  if(id == "trace[1].mode") {
    return write_trace_mode(value);
  }
  if(id == "trace[1].average_count") {
    return write_average_count(value);
  }
  if(id == "sweep_time") {
    return write_sweep_time(value);
  }
  result.outcome = Outcome::rejected;
  result.message = "not writable";
  return result;
}

WriteResult SoapyDevice::write_generator(std::size_t index, Id const &id, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = id;
  state.settings_moved = true; // a receiver looped back to the output sees the change: the buffered samples are stale
  if(id != "generator.output") {
    return generator->write(id, value);
  }
  auto const *const wanted = std::get_if<bool>(&value);
  if(wanted == nullptr) {
    result.outcome = Outcome::rejected;
    result.message = "not a boolean";
    return result;
  }
  if(*wanted) {
    state.output_on_entry = index;
    return result;
  }
  state.output_on_entry.reset();
  if(auto const stopped = generator->off(); !stopped.has_value()) {
    result.outcome = Outcome::rejected;
    result.message = stopped.error().message;
    return result;
  }
  result.outcome = Outcome::applied;
  result.value = Value{false};
  return result;
}

// Switches the output on at the receiver's rate. An idle receiver has not been given the window's rate yet, so it is
// written first: the two share it.
void SoapyDevice::switch_output_on(WriteState &state, std::vector<WriteResult> &results) {
  if(!state.output_on_entry.has_value()) {
    return;
  }
  WriteResult &result = results[*state.output_on_entry];
  Result<void> done{};
  if(!generator->is_on()) {
    if(stream == nullptr || !stream_active) {
      done = apply_stream_settings();
    }
    if(done.has_value()) {
      done = switch_generator_on();
    }
  }
  result.outcome = done.has_value() ? Outcome::applied : Outcome::rejected;
  result.value = Value{generator->reads_on()};
  if(!done.has_value()) {
    result.message = done.error().message;
  }
}

// The write of one sweep.start/stop/center/span entry: the request is clamped into the device's frequency range and
// recorded, and the window moves with it — a written edge wins and the other edge moves to it, a negative span rejects
// every window entry.
WriteResult SoapyDevice::write_window_entry(std::size_t index, Id const &id, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = id;
  auto const number = real_of(value);
  WindowEdge const kind = window_edge_of(id);
  auto const freq_bounds = bounds_of(frequency_range);
  if(!number.has_value() || !std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  if(kind == WindowEdge::span && *number < 0) {
    state.window_rejected = true; // a negative span rejects every window entry; the others follow below
    result.outcome = Outcome::rejected;
    result.message = "the window must end above its start";
    return result;
  }
  // A written edge outside the device's frequency range is coerced to the nearest limit; the request stays as written
  // in the entry, so the result comparison below reports the coercion.
  double const edge = kind != WindowEdge::span && freq_bounds.has_value() ? std::clamp(*number, freq_bounds->min, freq_bounds->max) : *number;
  state.window_entries.push_back(WindowEntry{.index = index, .wanted = *number, .kind = kind});
  state.window_touched = true;
  if(kind == WindowEdge::start) { // start keeps the stop
    double const stop_now = state.center + (state.span / 2);
    if(edge > stop_now) { // the written edge wins, the other edge moves to it (smallest span 0)
      state.span = 0;
      state.center = edge;
      state.window_coerced = true;
    } else {
      state.span = stop_now - edge;
      state.center = (edge + stop_now) / 2;
      state.window_coerced = false; // a later edge entry that lands as written ends the collapse
    }
  } else if(kind == WindowEdge::stop) { // stop keeps the start
    double const start_now = state.center - (state.span / 2);
    if(edge < start_now) {
      state.span = 0;
      state.center = edge;
      state.window_coerced = true;
    } else {
      state.span = edge - start_now;
      state.center = (start_now + edge) / 2;
      state.window_coerced = false;
    }
  } else if(kind == WindowEdge::center) { // center keeps the span
    state.center = edge;
  } else { // span keeps the center
    state.span = edge;
  }
  return result;
}

// The write of the rbw entry: the requested RBW, which the derivation resolves to the FFT size.
WriteResult SoapyDevice::write_rbw(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "rbw";
  auto const number = real_of(value);
  if(!number.has_value() || !std::isfinite(*number) || *number <= 0) {
    result.outcome = Outcome::rejected;
    result.message = "not a positive number";
    return result;
  }
  state.rbw_entries.push_back(index);
  state.rbw_touched = true;
  state.rbw_target = *number;
  return result;
}

// The write of a plugin-side display value (ref_level, display.range): no device call, no settings sequence.
WriteResult SoapyDevice::write_display_value(Id const &id, Value const &value) {
  WriteResult result;
  result.id = id;
  auto const number = real_of(value);
  if(!number.has_value() || !std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  if(id == "ref_level") {
    ref_level = *number;
  } else {
    display_range = *number;
  }
  result.outcome = Outcome::applied;
  result.value = Value{*number};
  return result;
}

// The write of the overall gain: clamped into the device's range, set on every channel of the stream, and read back
// from all of them — the first channel's read-back decides applied or coerced, and the channels that read back
// differently make it coerced.
WriteResult SoapyDevice::write_gain(Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "gain";
  auto const number = real_of(value);
  if(!number.has_value() || !std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  std::vector<std::size_t> const channels = stream_channels();
  for(std::size_t const channel_index : channels) {
    if(auto const set = sdr->set_gain(soapysdr_rx, channel_index, std::clamp(*number, gain_range.min, gain_range.max)); !set.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = set.error().message;
      return result;
    }
  }
  gain = sdr->get_gain(soapysdr_rx, channels.front());
  bool channels_agree = true;
  if(mimo) {
    for(std::size_t const channel_index : channels) {
      channels_agree = channels_agree && values_equal(sdr->get_gain(soapysdr_rx, channel_index), gain);
    }
  }
  result.outcome = channels_agree && std::abs(gain - *number) <= value_tolerance_abs ? Outcome::applied : Outcome::coerced;
  result.value = Value{gain};
  state.settings_moved = true;
  return result;
}

// The write of one gain element: its id maps to the device's element name, the request is clamped into the element's
// range, set on every channel of the stream, and read back from all of them — the first channel's read-back decides
// applied or coerced, and the channels that read back differently make it coerced.
WriteResult SoapyDevice::write_element_gain(Id const &id, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = id;
  auto const number = real_of(value);
  auto const found = gain_id_to_name.find(id);
  auto const element = found == gain_id_to_name.end() ? std::ranges::end(gain_elements) : std::ranges::find(gain_elements, found->second);
  auto const bounds =
      element == std::ranges::end(gain_elements) ? SoapyRange{} : gain_element_ranges[static_cast<std::size_t>(element - gain_elements.begin())];
  if(!number.has_value() || element == std::ranges::end(gain_elements)) {
    result.outcome = Outcome::rejected;
    result.message = "not a gain element";
    return result;
  }
  if(!std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  std::vector<std::size_t> const channels = stream_channels();
  for(std::size_t const channel_index : channels) {
    if(auto const set = sdr->set_gain(soapysdr_rx, channel_index, *element, std::clamp(*number, bounds.min, bounds.max)); !set.has_value()) {
      // A gain outside the element's range is coerced to the nearest limit
      result.outcome = Outcome::rejected;
      result.message = set.error().message;
      return result;
    }
  }
  element_gains[*element] = sdr->get_gain(soapysdr_rx, channels.front(), *element);
  bool channels_agree = true;
  if(mimo) {
    for(std::size_t const channel_index : channels) {
      channels_agree = channels_agree && values_equal(sdr->get_gain(soapysdr_rx, channel_index, *element), element_gains[*element]);
    }
  }
  result.outcome = channels_agree && std::abs(element_gains[*element] - *number) <= value_tolerance_abs ? Outcome::applied : Outcome::coerced;
  result.value = Value{element_gains[*element]};
  state.settings_moved = true;
  return result;
}

// The write of the antenna: the choice id maps to the device's antenna name, is set on every channel of the stream, and
// read back from all of them — the first channel's read-back decides applied or coerced, not the request alone, and
// the channels that read back differently make it coerced.
WriteResult SoapyDevice::write_antenna(Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "antenna";
  auto const *const text = std::get_if<std::string>(&value);
  if(text == nullptr || !antenna_id_to_name.contains(*text)) {
    result.outcome = Outcome::rejected;
    result.message = "not one of the antennas";
    return result;
  }
  std::vector<std::size_t> const channels = stream_channels();
  for(std::size_t const channel_index : channels) {
    if(auto const set = sdr->set_antenna(soapysdr_rx, channel_index, antenna_id_to_name[*text]); !set.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = set.error().message;
      return result;
    }
  }
  antenna = sdr->get_antenna(soapysdr_rx, channels.front());
  bool channels_agree = true;
  if(mimo) {
    for(std::size_t const channel_index : channels) {
      channels_agree = channels_agree && sdr->get_antenna(soapysdr_rx, channel_index) == antenna;
    }
  }
  auto const found = antenna_name_to_id.find(antenna);
  result.outcome = channels_agree && found != antenna_name_to_id.end() && found->second == *text ? Outcome::applied : Outcome::coerced;
  result.value = found != antenna_name_to_id.end() ? Value{found->second} : Value{}; // as value_of reports it
  state.settings_moved = true;
  return result;
}

// The write of rf.mimo: the toggle rebuilds the stream on both channels or back to the one, like a channel write; a
// write of the value the stream already runs reads back applied and rebuilds nothing.
Result<WriteResult> SoapyDevice::write_mimo(Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "rf.mimo";
  auto const *const boolean = std::get_if<bool>(&value);
  if(boolean == nullptr) {
    result.outcome = Outcome::rejected;
    result.message = "not a boolean";
    return result;
  }
  result.outcome = Outcome::applied;
  result.value = Value{*boolean};
  if(*boolean == mimo) {
    return result;
  }
  if(auto const switched = switch_stream(channel, *boolean); !switched.has_value()) {
    return std::unexpected(switched.error());
  }
  state.mimo_changed = true;
  return result;
}

// The write of the channel: clamped into the device's channels, and the stream is rebuilt here, so the entries after it
// in the same write reach the new channel (in order). While rf.mimo is on the stream runs on both channels and the
// write is rejected: the channel is ignored.
Result<WriteResult> SoapyDevice::write_channel(Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "channel";
  if(mimo) {
    result.outcome = Outcome::rejected;
    result.message = "the stream runs on both channels while rf.mimo is on";
    return result;
  }
  auto const *const integer = std::get_if<std::int64_t>(&value);
  if(integer == nullptr) {
    result.outcome = Outcome::rejected;
    result.message = "not an integer";
    return result;
  }
  std::int64_t const clamped = std::clamp<std::int64_t>(*integer, 0, static_cast<std::int64_t>(num_channels) - 1);
  state.new_channel = static_cast<std::size_t>(clamped);
  result.outcome = clamped == *integer ? Outcome::applied : Outcome::coerced;
  result.value = Value{clamped};
  if(state.new_channel != channel) {
    if(auto const switched = switch_stream(state.new_channel, false); !switched.has_value()) {
      return std::unexpected(switched.error());
    }
    state.channel_changed = true;
  }
  return result;
}

// The write of the FFT window: one of the three the schema offers; a change re-sizes the buffers.
WriteResult SoapyDevice::write_trace_window(Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "trace.window";
  auto const *const text = std::get_if<std::string>(&value);
  if(text == nullptr || (*text != "rectangle" && *text != "hann" && *text != "blackman_harris")) {
    result.outcome = Outcome::rejected;
    result.message = "not one of the windows";
    return result;
  }
  if(*text == "rectangle") {
    window = Window::rectangle;
  } else if(*text == "hann") {
    window = Window::hann;
  } else {
    window = Window::blackman_harris;
  }
  state.trace_changed = true;
  result.outcome = Outcome::applied;
  result.value = value_of(result.id);
  return result;
}

// The write of sweep.points: clamped into its range; the request is then capped by the window's bin count — one bin per
// point above it — and the cap is filled in after the derivation, with the window and RBW entries, so a combined write
// reports the window it ends on.
WriteResult SoapyDevice::write_points(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "sweep.points";
  auto const *const integer = std::get_if<std::int64_t>(&value);
  if(integer == nullptr) {
    result.outcome = Outcome::rejected;
    result.message = "not an integer";
    return result;
  }
  points = std::clamp<std::int64_t>(*integer, min_sweep_points, max_trace_points);
  state.points_entries.emplace_back(index, *integer);
  return result;
}

// The write of the detector: one of the four the schema offers; it combines the frame's bins into its points.
WriteResult SoapyDevice::write_detector(Value const &value) {
  WriteResult result;
  result.id = "detector";
  auto const *const text = std::get_if<std::string>(&value);
  if(text == nullptr || (*text != "peak" && *text != "neg_peak" && *text != "sample" && *text != "rms")) {
    result.outcome = Outcome::rejected;
    result.message = "not one of the detectors";
    return result;
  }
  detector = *text;
  result.outcome = Outcome::applied;
  result.value = value_of(result.id);
  return result;
}

// The write of the trace mode: one of the four the schema offers; a mode write restarts the hold and average.
WriteResult SoapyDevice::write_trace_mode(Value const &value) {
  WriteResult result;
  result.id = "trace[1].mode";
  auto const *const text = std::get_if<std::string>(&value);
  if(text == nullptr || (*text != "clear_write" && *text != "max_hold" && *text != "min_hold" && *text != "average")) {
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

// The write of the average count: clamped into its range; the average mode combines that many frames' power.
WriteResult SoapyDevice::write_average_count(Value const &value) {
  WriteResult result;
  result.id = "trace[1].average_count";
  auto const *const integer = std::get_if<std::int64_t>(&value);
  if(integer == nullptr) {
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

// The write of the zero-span sweep time: clamped into its range; it shapes the zero-span frame's x axis and its block
// count.
WriteResult SoapyDevice::write_sweep_time(Value const &value) {
  WriteResult result;
  result.id = "sweep_time";
  auto const number = real_of(value);
  if(!number.has_value() || !std::isfinite(*number)) {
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

// The write of rf.sample_rate: clamped into the device's rate bounds, the auto turns off and the value becomes the
// fixed rate; the derivation writes it and the read-back fills the result.
WriteResult SoapyDevice::write_sample_rate(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "rf.sample_rate";
  auto const number = real_of(value);
  if(!number.has_value() || !std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  auto const rate_bounds = bounds_of(sample_rate_range);
  double const clamped = rate_bounds.has_value() ? std::clamp(*number, rate_bounds->min, rate_bounds->max) : *number;
  sample_rate_auto = false;
  fixed_sample_rate = clamped;
  state.rate_entries.emplace_back(index, *number);
  return result;
}

// The write of rf.bandwidth: clamped into the device's bandwidth bounds, the auto turns off and the value becomes the
// fixed bandwidth; the derivation writes it and the read-back fills the result.
WriteResult SoapyDevice::write_bandwidth(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "rf.bandwidth";
  auto const number = real_of(value);
  if(!number.has_value() || !std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  auto const bw_bounds = bounds_of(bandwidth_range);
  double const clamped = bw_bounds.has_value() ? std::clamp(*number, bw_bounds->min, bw_bounds->max) : *number;
  bandwidth_auto = false;
  fixed_bandwidth = clamped;
  state.bandwidth_entries.emplace_back(index, *number);
  return result;
}

// The write of one auto flag: off freezes the value it controls at the value it reads; the derivation runs on the
// write, and the flag itself reads back as written.
WriteResult SoapyDevice::write_auto(std::size_t index, Id const &flag_id, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = flag_id;
  auto const *const text = std::get_if<bool>(&value);
  if(text == nullptr) {
    result.outcome = Outcome::rejected;
    result.message = "not a boolean";
    return result;
  }
  if(flag_id == "rf.sample_rate.auto") {
    sample_rate_auto = *text;
    if(!*text) {
      fixed_sample_rate = sample_rate;
    }
  } else {
    bandwidth_auto = *text;
    if(!*text) {
      fixed_bandwidth = bandwidth;
    }
  }
  state.auto_entries.emplace_back(index, *text);
  result.outcome = Outcome::applied;
  result.value = value_of(flag_id);
  return result;
}

// The write of rf.oversampling: one of the allowed ratios; the device write follows the derivation and
// apply_receive_chain fills the result.
WriteResult SoapyDevice::write_oversampling(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "rf.oversampling";
  auto const *const integer = std::get_if<std::int64_t>(&value);
  if(integer == nullptr || std::ranges::find(oversampling_ratios, *integer) == oversampling_ratios.end()) {
    result.outcome = Outcome::rejected;
    result.message = "not one of the oversampling ratios";
    return result;
  }
  state.oversampling_entries.emplace_back(index, *integer);
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return result;
}

// The write of rf.gfir: on or off; the device write follows the derivation and apply_receive_chain fills the result.
WriteResult SoapyDevice::write_gfir(std::size_t index, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "rf.gfir";
  auto const *const text = std::get_if<bool>(&value);
  if(text == nullptr) {
    result.outcome = Outcome::rejected;
    result.message = "not a boolean";
    return result;
  }
  state.gfir_entries.emplace_back(index, *text);
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return result;
}

// The write of rf.dc_offset_mode: the Lime's through SoapySDR, the Pluto's through the libiio tracking attributes — one
// switch writes both and reads the first.
WriteResult SoapyDevice::write_dc_offset_mode(Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "rf.dc_offset_mode";
  auto const *const text = std::get_if<bool>(&value);
  if(text == nullptr) {
    result.outcome = Outcome::rejected;
    result.message = "not a boolean";
    return result;
  }
  if(has_dc_offset_mode) {
    std::vector<std::size_t> const channels = stream_channels();
    for(std::size_t const channel_index : channels) {
      if(auto const set = sdr->set_dc_offset_mode(soapysdr_rx, channel_index, *text); !set.has_value()) {
        result.outcome = Outcome::rejected;
        result.message = set.error().message;
        return result;
      }
    }
    dc_offset_mode_auto = sdr->get_dc_offset_mode(soapysdr_rx, channels.front());
    bool channels_agree = true;
    if(mimo) {
      for(std::size_t const channel_index : channels) {
        channels_agree = channels_agree && sdr->get_dc_offset_mode(soapysdr_rx, channel_index) == dc_offset_mode_auto;
      }
    }
    result.outcome = channels_agree && dc_offset_mode_auto == *text ? Outcome::applied : Outcome::coerced;
    result.value = Value{dc_offset_mode_auto};
  } else {
    char const *const on_text = *text ? "true" : "false";
    if(auto const written = sdr->iio_device_attr_write("ad9361-phy", "bb_dc_offset_tracking_en", on_text); !written.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = written.error().message;
      return result;
    }
    // NOLINTNEXTLINE(bugprone-unused-return-value): the first attribute carries the read-back; the second follows it
    (void)sdr->iio_device_attr_write("ad9361-phy", "rf_dc_offset_tracking_en", on_text);
    auto const back = sdr->iio_device_attr_read("ad9361-phy", "bb_dc_offset_tracking_en");
    bb_dc_offset_tracking = back.has_value() && (*back == "true" || *back == "1");
    result.outcome = bb_dc_offset_tracking == *text ? Outcome::applied : Outcome::coerced;
    result.value = Value{bb_dc_offset_tracking};
  }
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return result;
}

// The write of one manual DC offset component (rf.dc_offset.re/.im): the complex value is set and read back.
WriteResult SoapyDevice::write_dc_offset_component(Id const &id, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = id;
  auto const number = real_of(value);
  if(!number.has_value() || !std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  std::complex<double> wanted = dc_offset; // the held value moves only with the device's read-back
  if(id == "rf.dc_offset.re") {
    wanted.real(*number);
  } else {
    wanted.imag(*number);
  }
  std::vector<std::size_t> const channels = stream_channels();
  for(std::size_t const channel_index : channels) {
    if(auto const set = sdr->set_dc_offset(soapysdr_rx, channel_index, wanted); !set.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = set.error().message;
      return result;
    }
  }
  dc_offset = sdr->get_dc_offset(soapysdr_rx, channels.front());
  bool channels_agree = true;
  if(mimo) {
    for(std::size_t const channel_index : channels) {
      channels_agree = channels_agree && sdr->get_dc_offset(soapysdr_rx, channel_index) == dc_offset;
    }
  }
  double const component = id == "rf.dc_offset.re" ? dc_offset.real() : dc_offset.imag();
  result.outcome = channels_agree && values_equal(component, *number) ? Outcome::applied : Outcome::coerced;
  result.value = Value{component};
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return result;
}

// The write of one IQ balance component (rf.iq_balance.re/.im): the complex value is set and read back.
WriteResult SoapyDevice::write_iq_balance_component(Id const &id, Value const &value, WriteState &state) {
  WriteResult result;
  result.id = id;
  auto const number = real_of(value);
  if(!number.has_value() || !std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  std::complex<double> wanted = iq_balance; // the held value moves only with the device's read-back
  if(id == "rf.iq_balance.re") {
    wanted.real(*number);
  } else {
    wanted.imag(*number);
  }
  std::vector<std::size_t> const channels = stream_channels();
  for(std::size_t const channel_index : channels) {
    if(auto const set = sdr->set_iq_balance(soapysdr_rx, channel_index, wanted); !set.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = set.error().message;
      return result;
    }
  }
  iq_balance = sdr->get_iq_balance(soapysdr_rx, channels.front());
  bool channels_agree = true;
  if(mimo) {
    for(std::size_t const channel_index : channels) {
      channels_agree = channels_agree && sdr->get_iq_balance(soapysdr_rx, channel_index) == iq_balance;
    }
  }
  double const component = id == "rf.iq_balance.re" ? iq_balance.real() : iq_balance.imag();
  result.outcome = channels_agree && values_equal(component, *number) ? Outcome::applied : Outcome::coerced;
  result.value = Value{component};
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return result;
}

// The write of rf.iq_tracking: the libiio quadrature_tracking_en attribute, written and read back.
WriteResult SoapyDevice::write_iq_tracking(Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "rf.iq_tracking";
  auto const *const text = std::get_if<bool>(&value);
  if(text == nullptr || !iq_tracking.has_value()) {
    result.outcome = Outcome::rejected;
    result.message = "not offered";
    return result;
  }
  if(auto const written = sdr->iio_device_attr_write("ad9361-phy", "quadrature_tracking_en", *text ? "true" : "false"); !written.has_value()) {
    result.outcome = Outcome::rejected;
    result.message = written.error().message;
    return result;
  }
  auto const back = sdr->iio_device_attr_read("ad9361-phy", "quadrature_tracking_en");
  iq_tracking = back.has_value() ? std::optional<bool>{*back == "true" || *back == "1"} : std::nullopt;
  result.outcome = iq_tracking.has_value() && *iq_tracking == *text ? Outcome::applied : Outcome::coerced;
  result.value = iq_tracking.has_value() ? Value{*iq_tracking} : Value{};
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return result;
}

// The write of agc.mode: over ip: the libiio gain_control_mode attribute carries all four choices, over usb the
// module's gain mode its two.
WriteResult SoapyDevice::write_agc_mode(Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "agc.mode";
  auto const *const text = std::get_if<std::string>(&value);
  if(text == nullptr) {
    result.outcome = Outcome::rejected;
    result.message = "not a choice";
    return result;
  }
  bool const known = *text == "manual" || *text == "slow_attack" || (agc_libiio && (*text == "fast_attack" || *text == "hybrid"));
  if(!known) {
    result.outcome = Outcome::rejected;
    result.message = "not one of the AGC modes";
    return result;
  }
  if(agc_libiio) {
    if(auto const written = sdr->iio_channel_attr_write("ad9361-phy", "voltage0", "gain_control_mode", *text); !written.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = written.error().message;
      return result;
    }
    auto const back = sdr->iio_channel_attr_read("ad9361-phy", "voltage0", "gain_control_mode");
    agc_mode = back.has_value() ? *back : *text;
    result.outcome = agc_mode == *text ? Outcome::applied : Outcome::coerced;
    result.value = Value{agc_mode};
  } else {
    bool const automatic = *text == "slow_attack";
    if(auto const set = sdr->set_gain_mode(soapysdr_rx, channel, automatic); !set.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = set.error().message;
      return result;
    }
    gain_mode_auto = sdr->get_gain_mode(soapysdr_rx, channel);
    std::string const read_back = gain_mode_auto ? "slow_attack" : "manual";
    result.outcome = read_back == *text ? Outcome::applied : Outcome::coerced;
    result.value = Value{read_back};
  }
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return result;
}

// The write of rf.freq_correction: the libiio xo_correction attribute, written to the driver at run time only and read
// back; nothing is stored in the device's flash or EEPROM.
WriteResult SoapyDevice::write_freq_correction(Value const &value, WriteState &state) {
  WriteResult result;
  result.id = "rf.freq_correction";
  auto const number = real_of(value);
  if(!number.has_value() || !std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  if(!freq_correction_present) {
    result.outcome = Outcome::rejected;
    result.message = "not offered";
    return result;
  }
  if(auto const written = sdr->iio_device_attr_write("ad9361-phy", "xo_correction", std::to_string(*number)); !written.has_value()) {
    result.outcome = Outcome::rejected;
    result.message = written.error().message;
    return result;
  }
  auto const back = sdr->iio_device_attr_read("ad9361-phy", "xo_correction");
  freq_correction_value = back.has_value() ? parse_number(*back).value_or(*number) : *number;
  result.outcome = values_equal(freq_correction_value, *number) ? Outcome::applied : Outcome::coerced;
  result.value = Value{freq_correction_value};
  state.settings_moved = true; // the receive chain moved: the buffered samples are stale
  return result;
}

// The write of clock.source: one of the device's clock sources, set and read back.
WriteResult SoapyDevice::write_clock_source(Value const &value) {
  WriteResult result;
  result.id = "clock.source";
  auto const *const text = std::get_if<std::string>(&value);
  if(text == nullptr || std::ranges::find(clock_sources, *text) == clock_sources.end()) {
    result.outcome = Outcome::rejected;
    result.message = "not one of the clock sources";
    return result;
  }
  if(auto const set = sdr->set_clock_source(*text); !set.has_value()) {
    result.outcome = Outcome::rejected;
    result.message = set.error().message;
    return result;
  }
  clock_source = sdr->get_clock_source();
  result.outcome = clock_source == *text ? Outcome::applied : Outcome::coerced;
  result.value = Value{clock_source};
  return result;
}

// The write of clock.reference_rate: the device clamps a negative rate to 0 and reads 0 while the source is internal;
// the read-back decides applied or coerced.
WriteResult SoapyDevice::write_clock_reference_rate(Value const &value) {
  WriteResult result;
  result.id = "clock.reference_rate";
  auto const number = real_of(value);
  if(!number.has_value() || !std::isfinite(*number)) {
    result.outcome = Outcome::rejected;
    result.message = "not a number";
    return result;
  }
  if(auto const set = sdr->set_reference_clock_rate(*number); !set.has_value()) {
    result.outcome = Outcome::rejected;
    result.message = set.error().message;
    return result;
  }
  reference_clock_rate_hz = sdr->get_reference_clock_rate();
  result.outcome = values_equal(reference_clock_rate_hz, *number) ? Outcome::applied : Outcome::coerced;
  result.value = Value{reference_clock_rate_hz};
  return result;
}

// The derivation runs once per write that touched the window, the RBW or a rate, bandwidth or auto entry; a rejected
// window with an RBW entry still derives, on the window the plugin holds. True when the device took the derivation's
// settings.
bool SoapyDevice::run_derivation(WriteState &state, std::string &derive_error) {
  bool const derives = state.rbw_touched || !state.rate_entries.empty() || !state.bandwidth_entries.empty() || !state.auto_entries.empty() ||
                       (!state.window_rejected && state.window_touched);
  if(!derives) {
    return false; // a write that moved none of them sends nothing
  }
  Derivation const derived =
      state.window_rejected ? derive_window(center_hz, span_hz, state.rbw_target) : derive_window(state.center, state.span, state.rbw_target);
  if(!derived.ok) {
    derive_error = derived.rejection;
    return false;
  }
  if(!apply_derivation(derived, derive_error)) {
    // A failed Set rejects the entries; the settings are re-read, so a read shows what the device holds
    std::size_t const channel_index = stream_channels().front();
    frequency = sdr->get_frequency(soapysdr_rx, channel_index);
    sample_rate = sdr->get_sample_rate(soapysdr_rx, channel_index);
    bandwidth = sdr->get_bandwidth(soapysdr_rx, channel_index);
    return false;
  }
  if(derived.span_coerced) {
    state.window_coerced = true; // the fixed rate shrank the span: every window entry reads back coerced
  }
  center_hz = derived.center;
  span_hz = derived.span;
  rbw_target_hz = state.rbw_target;
  stepped = derived.stepped;
  if(derived.fft_size != fft_size) {
    fft_size = derived.fft_size;
    read_block = static_cast<std::size_t>(fft_size);
    prepare_trace();
  }
  state.settings_moved = true; // the LO moved with the window: the buffered samples are stale
  return true;
}

// The window results: each entry is compared with what the plugin holds after the derivation.
void SoapyDevice::fill_window_results(WriteState const &state, std::vector<WriteResult> &results, bool derived_ok,
                                      std::string const &derive_error) const {
  double const final_start = center_hz - (span_hz / 2);
  double const final_stop = center_hz + (span_hz / 2);
  for(WindowEntry const &entry : state.window_entries) {
    WriteResult &result = results[entry.index];
    if(state.window_rejected) {
      result.outcome = Outcome::rejected;
      result.message = "the window must end above its start";
      continue;
    }
    if(!derived_ok) {
      result.outcome = Outcome::rejected;
      result.message = derive_error;
      continue;
    }
    double held = 0;
    switch(entry.kind) {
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

// The RBW results: the entry applies when the resolved RBW is the request, and is coerced to the resolved one
// otherwise.
void SoapyDevice::fill_rbw_results(WriteState const &state, std::vector<WriteResult> &results, bool derived_ok, std::string const &derive_error) {
  double const resolved_rbw = sample_rate > 0 && fft_size > 0 ? enbw_of(window) * sample_rate / static_cast<double>(fft_size) : 0.0;
  for(std::size_t const index : state.rbw_entries) {
    WriteResult &result = results[index];
    if(!derived_ok) {
      result.outcome = Outcome::rejected;
      result.message = derive_error;
      continue;
    }
    result.outcome = values_equal(resolved_rbw, state.rbw_target) ? Outcome::applied : Outcome::coerced;
    result.value = Value{resolved_rbw};
  }
}

// The sweep.points results: the cap is the window's bin count as the plugin holds it after the derivation, so a
// combined window write reports the count the delivered frame carries (the value is as read back).
void SoapyDevice::fill_points_results(WriteState const &state, std::vector<WriteResult> &results) {
  for(auto const &[index, wanted] : state.points_entries) {
    WriteResult &result = results[index];
    std::int64_t const applied = std::min(points, static_cast<std::int64_t>(frame_bin_count()));
    result.outcome = applied == wanted ? Outcome::applied : Outcome::coerced;
    result.value = Value{applied};
  }
}

// The rf.sample_rate results: the derivation wrote the fixed rate; the read-back decides applied or coerced.
void SoapyDevice::fill_rate_results(WriteState const &state, std::vector<WriteResult> &results, bool derived_ok,
                                    std::string const &derive_error) const {
  for(auto const &[index, wanted] : state.rate_entries) {
    WriteResult &result = results[index];
    if(!derived_ok) {
      result.outcome = Outcome::rejected;
      result.message = derive_error;
      continue;
    }
    result.outcome = values_equal(sample_rate, wanted) ? Outcome::applied : Outcome::coerced;
    result.value = Value{sample_rate};
  }
}

// The rf.bandwidth results: the derivation wrote the fixed bandwidth; the read-back decides applied or coerced.
void SoapyDevice::fill_bandwidth_results(WriteState const &state, std::vector<WriteResult> &results, bool derived_ok,
                                         std::string const &derive_error) const {
  for(auto const &[index, wanted] : state.bandwidth_entries) {
    WriteResult &result = results[index];
    if(!derived_ok) {
      result.outcome = Outcome::rejected;
      result.message = derive_error;
      continue;
    }
    result.outcome = values_equal(bandwidth, wanted) ? Outcome::applied : Outcome::coerced;
    result.value = Value{bandwidth};
  }
}

// The auto results: the flag reads back as written; the derivation ran on the write.
void SoapyDevice::fill_auto_results(WriteState const &state, std::vector<WriteResult> &results) const {
  for(auto const &[index, wanted] : state.auto_entries) {
    WriteResult &result = results[index];
    bool const now = result.id == "rf.sample_rate.auto" ? sample_rate_auto : bandwidth_auto;
    result.outcome = now == wanted ? Outcome::applied : Outcome::coerced;
    result.value = Value{now};
  }
}

// The receive-chain writes that follow the derivation: the oversampling ratio and the GFIR LPF, each written and read
// back; the read-back decides applied or coerced and stamps the stale samples.
void SoapyDevice::apply_receive_chain(WriteState &state, std::vector<WriteResult> &results) {
  // SoapyLMS7 re-applies both directions' rates on an oversampling write, restarting the streams under the generator.
  bool const transmitting = !state.oversampling_entries.empty() && generator != nullptr && generator->is_on();
  if(transmitting) {
    generator->pause();
  }
  for(auto const &[index, ratio] : state.oversampling_entries) {
    WriteResult &result = results[index];
    if(auto const written = sdr->write_device_setting("OVERSAMPLING", std::to_string(ratio)); !written.has_value()) {
      // The Lime module keeps a ratio it could not apply, and then every rate write fails: the previous one goes back.
      // NOLINTNEXTLINE(bugprone-unused-return-value): the entry is rejected either way
      (void)sdr->write_device_setting("OVERSAMPLING", std::to_string(oversampling));
      result.outcome = Outcome::rejected;
      result.message = written.error().message;
      continue;
    }
    auto const back = sdr->read_device_setting("OVERSAMPLING");
    auto const read_back = back.has_value() ? parse_int(*back) : std::nullopt;
    if(!read_back.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = "the device does not read the setting back";
      continue;
    }
    oversampling = *read_back;
    result.outcome = *read_back == ratio ? Outcome::applied : Outcome::coerced;
    result.value = Value{*read_back};
    state.settings_moved = true;
  }
  // SoapyLMS7 writes the transmitter's last rate after the receiver's, which moves the receiver's when the two differ.
  if(!state.oversampling_entries.empty() && generator != nullptr) {
    for(std::size_t const channel_index : stream_channels()) {
      (void)sdr->set_sample_rate(soapysdr_rx, channel_index, sample_rate); // NOLINT(bugprone-unused-return-value): the read-back says what holds
    }
    sample_rate = sdr->get_sample_rate(soapysdr_rx, stream_channels().front());
  }
  if(transmitting) {
    (void)generator->resume(sample_rate); // NOLINT(bugprone-unused-return-value): a failure switches the output off and shows in generator.fault
  }
  for(auto const &[index, requested] : state.gfir_entries) {
    apply_gfir(requested, results[index]);
    state.settings_moved = state.settings_moved || results[index].outcome != Outcome::rejected;
  }
}

// The GFIR LPF on every channel of the stream, read back from each.
void SoapyDevice::apply_gfir(bool requested, WriteResult &result) {
  char const *const key = requested ? "ENABLE_GFIR_LPF" : "DISABLE_GFIR_LPF";
  std::vector<std::size_t> const channels = stream_channels();
  Result<void> written{};
  for(std::size_t const channel_index : channels) {
    written = sdr->write_setting(soapysdr_rx, channel_index, key, requested ? std::to_string(bandwidth) : "0");
    if(!written.has_value()) {
      break;
    }
  }
  if(!written.has_value()) {
    result.outcome = Outcome::rejected;
    result.message = written.error().message;
    return;
  }
  auto const reads_on = [this](std::size_t channel_index) {
    auto const back = sdr->read_setting(soapysdr_rx, channel_index, "ENABLE_GFIR_LPF");
    return back.has_value() && parse_number(*back).value_or(-1) >= 0;
  };
  gfir_on = reads_on(channels.front());
  bool const channels_agree = std::ranges::all_of(channels, [&](std::size_t channel_index) { return reads_on(channel_index) == gfir_on; });
  result.outcome = channels_agree && gfir_on == requested ? Outcome::applied : Outcome::coerced;
  result.value = Value{gfir_on};
}

// Report what changed, by id: a stream rebuild changed the schema, so the old schema's order and size are not it.
void SoapyDevice::report_changes(WriteReport &report, Values const &before, bool stream_changed) {
  bool shapes_changed = false;
  for(Parameter const &param : built_schema.parameters) {
    Value const now = value_of(param.id);
    Value const was = [&]() -> Value {
      auto const found = std::ranges::find_if(before, [&](auto const &entry) { return entry.first == param.id; });
      return found == before.end() ? Value{} : found->second;
    }();
    if(!value_equals(now, was)) {
      report.changed.emplace_back(param.id, now);
      shapes_changed = shapes_changed || param.shapes_data;
    }
  }
  report.schema_changed = stream_changed; // the stream runs on another channel set: its rows and the new channels' ranges are in the schema
  if(shapes_changed) {
    ++settings_sequence;
    provenance_valid = false; // the frames of the new run carry the new values
  }
  report.settings_sequence = settings_sequence;
  reported_output = generator != nullptr && generator->reads_on();
  reported_fault = generator != nullptr ? generator->fault() : std::string{};
}

Result<Values> SoapyDevice::run(Id const &action, [[maybe_unused]] Values const &arguments, [[maybe_unused]] Progress &progress) {
  if(action == "calibrate_rx" && generator != nullptr && generator->reads_on()) {
    // The LimeSDR's RX calibration drives the chip's own TX path.
    return std::unexpected{Error{.code = Code::busy, .message = "soapy: switch the output off before calibrating", .id = action}};
  }
  if(action != "calibrate_rx") {
    return std::unexpected{Error{.code = Code::unsupported, .message = "soapy: unknown action " + action, .id = action}};
  }
  if(!has_calibrate_rx) {
    return std::unexpected{Error{.code = Code::unsupported, .message = "soapy: the calibrate_rx action is not offered on this device", .id = action}};
  }
  // The bandwidth is the current rf.bandwidth clamped into the CALIBRATE setting's range; the action returns no values.
  // Every channel of the stream is calibrated: while rf.mimo is on, both of them.
  double const calibration_bandwidth_hz = std::clamp(bandwidth, calibrate_rx_min_hz, calibrate_rx_max_hz);
  for(std::size_t const channel_index : stream_channels()) {
    if(auto const written = sdr->write_setting(soapysdr_rx, channel_index, "CALIBRATE_RX", std::to_string(calibration_bandwidth_hz));
       !written.has_value()) {
      return std::unexpected(written.error());
    }
  }
  return Values{};
}

} // namespace rfbench::plugins::soapy
