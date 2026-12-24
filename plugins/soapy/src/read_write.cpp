// The read and the write of the soapy plugin: the values a read reports, the dispatch of a write's entries, which act on
// the plugin's state in request order before the derivation runs once over them, and the report of what changed.

#include "soapy_internal.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::soapy {

using namespace rfbench::device;

// ---- read ----

Result<Values> SoapyDevice::read(std::span<Id const> ids, [[maybe_unused]] Progress &progress) {
  // Read from the device what it reports; fft_size, window and receiver are plugin copies. The receive controls and the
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
    if(find_parameter(built_schema.parameters, id) == nullptr) {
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
    if(results[index].outcome != Outcome::rejected) {
      remember_receive_setting(entry.first, entry.second);
    }
  }

  std::string derive_error;
  bool const derived_ok = run_derivation(state, derive_error);
  if(state.tracking_entry.has_value()) {
    auto const [index, was] = *state.tracking_entry;
    if(derived_ok) {
      results[index].value = value_of(results[index].id);
    } else {
      (void)generator->set_tracking(was); // NOLINT(bugprone-unused-return-value): the output is off since the entry
      results[index].outcome = Outcome::rejected;
      results[index].message = derive_error;
    }
  }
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
  // A refused entry carries what the device holds.
  for(WriteResult &result : results) {
    if(result.outcome == Outcome::rejected) {
      result.value = value_of(result.id);
    }
  }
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

  report_changes(report, before, state.receiver_changed);
  return report;
}

// The write of one entry: the unknown and the read-only ids are rejected here, every other id goes to the write of what
// it is.
// NOLINTNEXTLINE(readability-function-cognitive-complexity): a flat id-to-handler dispatch, one branch per parameter; splitting it would only scatter the table
Result<WriteResult> SoapyDevice::apply_change(std::size_t index, Id const &id, Value const &value, WriteState &state) {
  WriteResult result{.id = id, .outcome = Outcome::rejected, .value = {}, .message = {}};
  if(auto const why = check_change(built_schema.parameters, id, value); why.has_value()) {
    result.message = *why;
    return result;
  }
  if(id.starts_with("generator.")) {
    return write_generator(index, id, value, state);
  }
  bool const second = id.starts_with(second_receiver_prefix);
  Control const control{.id = id, .base = second ? id.substr(second_receiver_prefix.size()) : id, .slot = second ? std::size_t{1} : std::size_t{0}};
  if(control.base == "gain" || control.base.starts_with("gain.") || control.base == "antenna" || control.base == "agc.mode" ||
     control.base.starts_with("rf.dc_offset") || control.base.starts_with("rf.iq_balance.")) {
    return write_receiver_control(control, value, state);
  }
  if(is_window_id(id)) {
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
  if(id == "rf.iq_tracking") {
    return write_iq_tracking(value, state);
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
  if(id == "receiver") {
    return write_receiver(value, state);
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
  result.message = "not writable";
  return result;
}

WriteResult SoapyDevice::write_generator(std::size_t index, Id const &id, Value const &value, WriteState &state) {
  WriteResult result{};
  result.id = id;
  state.settings_moved = true; // a receiver looped back to the output sees the change: the buffered samples are stale
  if(id == "generator.tracking") {
    bool const was = generator->is_tracking();
    bool const wanted = std::get<bool>(value);
    result.value = value;
    result.outcome = Outcome::applied;
    if(wanted != was) {
      if(auto const set = generator->set_tracking(wanted); !set.has_value()) {
        result.outcome = Outcome::rejected;
        result.message = set.error().message;
        return result;
      }
      // The window is derived again: the sweep, its rate and its FFT window depend on the mode.
      state.tracking_entry = {index, was};
      state.rbw_touched = true;
      state.trace_changed = true;
    }
    return result;
  }
  if(id != "generator.output") {
    return generator->write(id, value);
  }
  if(std::get<bool>(value)) {
    state.output_on_entry = index;
    return result;
  }
  state.output_on_entry.reset();
  // The receiver gets back the rate the output held down.
  state.rbw_touched = state.rbw_touched || (driver_key == "PlutoSDR" && generator->is_on() && !generator->is_tracking());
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
    switching_on = true;
    Derivation const derived = derive_window(center_hz, span_hz, rbw_target_hz);
    if(rate_limited_by_output() && derived.ok && (derived.rate != sample_rate || derived.stepped != stepped || derived.fft_size != fft_size)) {
      done = derive_again(); // the window on a rate the transmitter holds
    } else if(stream == nullptr || !stream_active) {
      done = apply_stream_settings();
    }
    if(done.has_value() && generator->is_tracking()) {
      SweepPlan const plan = sweep_plan();
      SweepStep const first = step_of(plan, 0);
      generator->track(first.lo, first.lo < first.start ? plan.below : plan.above);
    }
    if(done.has_value()) {
      done = switch_generator_on();
    }
    switching_on = false;
  }
  result.outcome = done.has_value() ? Outcome::applied : Outcome::rejected;
  result.value = Value{generator->reads_on()};
  if(!done.has_value()) {
    result.message = done.error().message;
  }
}

// The write of a plugin-side display value (ref_level, display.range): no device call, no settings sequence.
WriteResult SoapyDevice::write_display_value(Id const &id, Value const &value) {
  WriteResult result{};
  result.id = id;
  double const number = as_number(value).value_or(0);
  (id == "ref_level" ? ref_level : display_range) = number;
  result.outcome = Outcome::applied;
  result.value = Value{number};
  return result;
}

// The write of the FFT window: one of the three the schema offers; a change re-sizes the buffers.
WriteResult SoapyDevice::write_trace_window(Value const &value, WriteState &state) {
  WriteResult result{};
  result.id = "trace.window";
  auto const &wanted = std::get<std::string>(value);
  if(wanted == "rectangle") {
    window = Window::rectangle;
  } else {
    window = wanted == "hann" ? Window::hann : Window::blackman_harris;
  }
  state.trace_changed = true;
  result.outcome = Outcome::applied;
  result.value = value_of(result.id);
  return result;
}

// The write of the detector: one of the four the schema offers; it combines the frame's bins into its points.
WriteResult SoapyDevice::write_detector(Value const &value) {
  WriteResult result{};
  result.id = "detector";
  detector = std::get<std::string>(value);
  result.outcome = Outcome::applied;
  result.value = value_of(result.id);
  return result;
}

// The write of the trace mode: one of the four the schema offers; a mode write restarts the hold and average.
WriteResult SoapyDevice::write_trace_mode(Value const &value) {
  WriteResult result{};
  result.id = "trace[1].mode";
  trace_mode = std::get<std::string>(value);
  clear_trace_hold();
  result.outcome = Outcome::applied;
  result.value = value_of(result.id);
  return result;
}

// The write of the average count: clamped into its range; the average mode combines that many frames' power.
WriteResult SoapyDevice::write_average_count(Value const &value) {
  WriteResult result{};
  result.id = "trace[1].average_count";
  auto const wanted = std::get<std::int64_t>(value);
  std::int64_t const clamped = std::clamp<std::int64_t>(wanted, 1, 1000);
  average_count = clamped;
  result.outcome = clamped == wanted ? Outcome::applied : Outcome::coerced;
  result.value = Value{clamped};
  return result;
}

// The write of the zero-span sweep time: clamped into its range; it shapes the zero-span frame's x axis and its block
// count.
WriteResult SoapyDevice::write_sweep_time(Value const &value) {
  WriteResult result{};
  result.id = "sweep_time";
  double const number = as_number(value).value_or(0);
  double const clamped = std::clamp(number, min_sweep_time_s, max_sweep_time_s);
  sweep_time_s = clamped;
  result.outcome = values_equal(clamped, number) ? Outcome::applied : Outcome::coerced;
  result.value = Value{clamped};
  return result;
}

// Report what changed, by id: a stream rebuild changed the schema, so the old schema's order and size are not it.
void SoapyDevice::report_changes(WriteReport &report, Values const &before, bool stream_changed) {
  // The stream channels are named by their antennas: a new one is a new schema.
  for(char const *const id : {"antenna", "rx[2].antenna"}) {
    Value const *const was = find_value(before, id);
    stream_changed = stream_changed || (was != nullptr && !same_value(value_of(id), *was));
  }
  if(stream_changed) {
    build_schema();
  }
  bool shapes_changed = false;
  for(Parameter const &param : built_schema.parameters) {
    Value const now = value_of(param.id);
    Value const *const was = find_value(before, param.id);
    if(!same_value(now, was != nullptr ? *was : Value{})) {
      report.changed.emplace_back(param.id, now);
      shapes_changed = shapes_changed || param.shapes_data;
    }
  }
  report.schema_changed = stream_changed; // the channel set or a channel's name, with their rows and ranges, is in the schema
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
    return std::unexpected{Error{.code = Code::invalid_argument, .message = "soapy: unknown action " + action, .id = action}};
  }
  if(!has_calibrate_rx) {
    return std::unexpected{Error{.code = Code::unsupported, .message = "soapy: the calibrate_rx action is not offered on this device", .id = action}};
  }
  // The bandwidth is the current rf.bandwidth clamped into the CALIBRATE setting's range; the action returns no values.
  // Every running receiver is calibrated.
  double const calibration_bandwidth_hz = std::clamp(bandwidth, calibrate_rx_min_hz, calibrate_rx_max_hz);
  // The calibration replaces the manual corrections: they are not written back over it.
  for(std::size_t const channel_index : stream_channels()) {
    std::erase_if(receive_settings[channel_index],
                  [](auto const &entry) { return entry.first.starts_with("rf.dc_offset.") || entry.first.starts_with("rf.iq_balance."); });
    if(auto const written = sdr->write_setting(soapysdr_rx, channel_index, "CALIBRATE_RX", std::to_string(calibration_bandwidth_hz));
       !written.has_value()) {
      return std::unexpected(written.error());
    }
  }
  return Values{};
}

} // namespace rfbench::plugins::soapy
