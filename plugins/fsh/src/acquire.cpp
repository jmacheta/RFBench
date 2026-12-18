// The acquire loops and the frames of the fsh plugin: the continuous watch that reads the newest trace of INIT:CONT ON,
// the single measurement polled with *ESR? to its end, and the status polls.

#include "fsh_internal.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace rfbench::plugins::fsh {

using namespace rfbench::device;

namespace {

constexpr double sweep_margin_s = 0.1; // the first frame of a watch waits one sweep time plus this
constexpr std::string_view continuous_poll =
    "STAT:QUES?;:STAT:QUES:POW?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y?;:UNIT:POW?;:SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?"; // the status poll, one round trip
// The reply of `TRAC:DATA? TRACE1` in FORM REAL,32: the `#4` header with its four digits, the levels, the newline.
constexpr std::size_t real32_header_bytes = 6;
constexpr std::size_t real32_data_bytes = 2524;
constexpr std::size_t real32_reply_bytes = real32_header_bytes + real32_data_bytes + 1;

// The bytes the buffer holds once the block the header names plus its newline has arrived: the `#`, the digit count
// the header gives, the count and the trailing newline; nullopt while the header is not readable yet or is no `#`
// with a digit count — a reply whose first two bytes are no header is reported by the parse.
std::optional<std::size_t> real32_block_size(std::string_view bytes) {
  if (bytes.size() < 2 || bytes[0] != '#' || bytes[1] < '0' || bytes[1] > '9') {
    return std::nullopt;
  }
  auto const digits = static_cast<std::size_t>(bytes[1] - '0');
  if (bytes.size() < 2 + digits) {
    return std::nullopt;
  }
  std::size_t count = 0;
  for (std::size_t const digit : iota(std::size_t{2}, 2 + digits)) {
    if (bytes[digit] < '0' || bytes[digit] > '9') {
      return std::nullopt;
    }
    count = (count * 10) + static_cast<std::size_t>(bytes[digit] - '0');
  }
  return count + 3 + digits;
}

// Whether the bytes in hand are a complete block: the header names it and it has arrived, or no block header at all
// (the parse reports that).
bool trace_bytes_complete(std::string const &bytes) {
  if (auto const needed = real32_block_size(bytes); needed.has_value()) {
    return bytes.size() >= *needed; // the block the header names plus its newline has arrived
  }
  return bytes.size() >= 2 && (bytes[0] != '#' || bytes[1] < '0' || bytes[1] > '9');
}

} // namespace

Result<void> FshDevice::acquire(Sink &sink) {
  Current const current{*this, sink};
  if (held_frame.has_value()) { // a frame finished by read, write or run is delivered before the call's own work
    sink.frame(*held_frame);
    held_frame.reset();
  }
  mode_check_done = false;
  mode_changed = false;
  for (;;) {
    if (mode == "network_analyzer") {
      // The network analyzer flow checks the mode at the start of the call when it can; a call that resumes a pending
      // measurement does not.
      if (!mode_check_done && (continuous || !pending.has_value())) {
        if (auto const ok = check_mode(sink); !ok.has_value()) {
          return fail_acquire(ok.error(), sink);
        }
        if (mode_changed) {
          mode_changed = false; // the handoff to the new mode's flow is made; the flag no longer marks this call
          continue;
        }
      }
      auto ran = continuous ? acquire_nan_continuous(sink) : acquire_nan_single(sink);
      if (ran.has_value() && mode_changed) {
        mode_changed = false;
        continue; // the mode changed under the call: it runs the flow of the new mode
      }
      return ran;
    }
    auto ran = continuous ? acquire_continuous(sink) : acquire_single(sink);
    if (ran.has_value() && mode_changed) {
      mode_changed = false;
      continue; // the mode changed under the call: it runs the flow of the new mode
    }
    return ran;
  }
}

// The stop in the continuous mode: close ends the call with cancelled; idle turns the sweep off and ends with Ok; a
// pause leaves the sweep running and ends with Ok. Nothing while no stop holds.
std::optional<Result<void>> FshDevice::continuous_stop(Sink &sink) {
  auto const stop = sink.stop_requested();
  if (stop == StopReason::none) {
    return std::nullopt;
  }
  if (stop == StopReason::close) {
    return cancelled("acquire was ended by close");
  }
  if (stop == StopReason::idle) {
    if (real32) {
      std::ignore = scpi.write("FORM ASC"); // the watch is over; the instrument does not stay in REAL,32
      real32 = false;
    }
    if (sweeping) {
      std::ignore = scpi.write("INIT:CONT ON"); // the watch's sweep state ends at the front panel's normal state
      sweeping = false;
    }
  }
  return Result<void>{};
}

// The continuous mode: the FSH sweeps with INIT:CONT ON and every pass reads its newest trace.
Result<void> FshDevice::acquire_continuous(Sink &sink) {
  bool mode_checked = mode_check_done; // acquire checked the mode when the call began in the other mode
  if (trace.has_value()) { // the call begins with a pending trace read: it is finished first, the mode check follows
    if (auto const ok = read_trace(sink); !ok.has_value()) {
      return fail_acquire(ok.error(), sink);
    }
  } else if (!mode_checked) { // one INST? per call: a handoff from the other mode's flow has asked it already
    if (auto const ok = check_mode(sink); !ok.has_value()) {
      return fail_acquire(ok.error(), sink);
    }
    mode_checked = true;
    if (mode_changed) {
      return {}; // the mode changed under the call: acquire runs the flow of the new mode
    }
  }
  for (;;) {
    if (auto const pass = prepare_watch_pass(sink, mode_checked); pass.has_value()) {
      return *pass; // the stop or the error ends the call as it carries
    }
    if (waits_for_trigger(settings.trigger_source)) {
      if (auto const waited = wait_for_trigger(sink); waited.has_value()) {
        return *waited;
      }
      continue; // the poll is due: the next pass reads it, and a changed source resumes the normal steps
    }
    if (auto const waited = wait_sweep_window(sink, settings.sweep_time_s); waited.has_value()) {
      return *waited;
    }
    if (auto const started = start_trace(); !started.has_value()) {
      return fail_acquire(started.error(), sink);
    }
    if (auto const ok = read_trace(sink); !ok.has_value()) {
      return fail_acquire(ok.error(), sink);
    }
  }
}

// The preamble of a watch pass: the stop, the mode check and the status poll when they are due, and the sweep state the
// watch needs. The returned Result ends the call as it carries; nullopt when the pass may read its trace.
std::optional<Result<void>> FshDevice::prepare_watch_pass(Sink &sink, bool &mode_checked) {
  if (auto const stop = continuous_stop(sink); stop.has_value()) {
    return stop;
  }
  if (!mode_checked) {
    mode_checked = true;
    if (auto const ok = check_mode(sink); !ok.has_value()) {
      return fail_acquire(ok.error(), sink);
    }
    if (mode_changed) {
      return Result<void>{}; // the mode changed under the call: acquire runs the flow of the new mode
    }
  }
  if (std::chrono::steady_clock::now() - last_status >= options.status_interval) {
    if (auto const ok = poll_continuous(sink); !ok.has_value()) {
      return fail_acquire(ok.error(), sink);
    }
  }
  if (!sweeping) {
    if (auto const sent = scpi.write("INIT:CONT ON"); !sent.has_value()) {
      return fail_acquire(lift(sent.error()), sink);
    }
    sweeping = true;
    sweep_started = std::chrono::steady_clock::now();
  }
  return std::nullopt;
}

// The wait for a signal trigger the FSH holds its trace for: the watch writes no query while it waits, reports the
// wait, and ends at the poll that is due so the next pass reads a changed source.
std::optional<Result<void>> FshDevice::wait_for_trigger(Sink &sink) {
  auto last_report = SteadyTime{};
  for (;;) {
    if (auto const stop = continuous_stop(sink); stop.has_value()) {
      return stop;
    }
    auto const now = std::chrono::steady_clock::now();
    if (now - last_report >= progress_interval) {
      last_report = now;
      sink.report(std::numeric_limits<double>::quiet_NaN(), "waiting for trigger");
    }
    auto const left = last_status + options.status_interval - now;
    if (left <= SteadyTime::duration::zero()) {
      return std::nullopt;
    }
    std::this_thread::sleep_for(std::min<SteadyTime::duration>(left, slice));
  }
}

// Waits out one sweep time plus the margin before the next trace is read, reporting the progress; the return carries
// the stop that ended the wait, nothing when the window elapsed. `sweep_time_s` is the mode's copy.
std::optional<Result<void>> FshDevice::wait_sweep_window(Sink &sink, double sweep_time_s) {
  auto const wait_s = sweep_time_s + sweep_margin_s;
  auto last_report = sweep_started;
  for (;;) {
    if (auto const stop = continuous_stop(sink); stop.has_value()) {
      return stop; // the stop ended the wait; the caller returns what it carries
    }
    auto const now = std::chrono::steady_clock::now();
    auto const elapsed = std::chrono::duration<double>(now - sweep_started).count();
    if (elapsed >= wait_s) {
      return std::nullopt;
    }
    if (now - last_report >= progress_interval) {
      last_report = now;
      sink.report(std::min(max_progress_fraction, elapsed / wait_s), "sweep");
    }
    auto const left = std::chrono::duration_cast<SteadyTime::duration>(
        std::chrono::duration<double, std::milli>{(wait_s - elapsed) * 1000.0});
    std::this_thread::sleep_for(std::min<SteadyTime::duration>(left, slice));
  }
}

// The single measurement: one INIT at a time, its end polled with *ESR?.
Result<void> FshDevice::acquire_single(Sink &sink) {
  bool mode_checked = mode_check_done; // acquire checked the mode when the call began in the other mode
  for (;;) {
    if (auto const stop = sink.stop_requested(); stop != StopReason::none) {
      return stop == StopReason::close ? cancelled("acquire was ended by close") : Result<void>{};
    }
    if (!pending.has_value()) {
      auto const begin = start_next_measurement(sink, mode_checked);
      if (!begin.has_value()) {
        return fail_acquire(begin.error(), sink);
      }
      if (!*begin) {
        return {};
      }
      mode_checked = true;
      continue;
    }
    if (auto const stepped = step_measurement(sink); !stepped.has_value()) {
      return fail_acquire(stepped.error(), sink);
    }
  }
}

// The start of a new measurement in the single loop: the mode check and the status poll when they are due, then the
// INIT; false ends the call — continuous is off and nothing is armed.
Result<bool> FshDevice::start_next_measurement(Sink &sink, bool mode_checked) {
  bool const status_due = std::chrono::steady_clock::now() - last_status >= options.status_interval;
  if (!mode_checked || status_due) {
    Result<void> ok = mode_checked ? Result<void>{} : check_mode(sink);
    if (ok.has_value() && status_due && !mode_changed) {
      ok = poll_status(sink); // no poll after a mode change: the new mode polls its own
    }
    if (!ok.has_value()) {
      return std::unexpected(ok.error());
    }
    if (mode_changed) {
      return false; // the mode changed under the call: acquire runs the flow of the new mode
    }
  }
  if (!continuous && !armed) {
    return false;
  }
  if (auto const started = start_measurement(sink); !started.has_value()) {
    return std::unexpected(started.error());
  }
  return true;
}

// The status poll of the continuous mode: the flags, the reference level, the display range, the unit and the GPS state
// line in one round trip, so a front-panel change reaches the plot and the schema; no settings or power query, and the
// position line one more only while the receiver is on and connected.
Result<void> FshDevice::poll_continuous(Sink &sink) {
  Values const before = snapshot();
  std::string const unit = settings.unit;
  auto const reply = scpi.query(continuous_poll);
  if (!reply.has_value()) {
    return std::unexpected(lift(reply.error()));
  }
  auto const poll = parse_fsh_poll(*reply);
  if (!poll.has_value()) {
    return std::unexpected(poll.error());
  }
  last_flags = poll->flags;
  settings.ref_level = poll->ref_level;
  settings.display_range_db = poll->display_range_db;
  settings.unit = poll->unit;
  settings.trigger_source = poll->trigger_source;
  settings.trigger_slope = poll->trigger_slope;
  settings.impedance_ohm = poll->impedance_ohm;
  settings.reference = poll->reference;
  apply_gps_state(FshGpsState{.receiver = poll->gps_receiver, .connected = poll->gps_connected,
                              .correction = poll->gps_correction});
  if (gps_state.receiver && gps_state.connected) {
    if (auto const ok = read_gps_position(); !ok.has_value()) { // the position line, one extra round trip
      return std::unexpected(ok.error());
    }
  }
  last_status = std::chrono::steady_clock::now();
  report_changes(sink, before);
  if (settings.unit != unit) {
    built_schema = build_schema(); // the schema's ref_level unit follows the selection
    sink.schema_changed();         // a unit change on the front panel is a schema change too
  }
  return {};
}

// The status poll of the single mode: the settings and the power, then what changed of them.
Result<void> FshDevice::poll_status(Sink &sink) {
  Values const before = snapshot();
  std::string const unit = settings.unit;
  if (auto const ok = read_settings(); !ok.has_value()) {
    return ok;
  }
  if (auto const ok = read_power(); !ok.has_value()) {
    return ok;
  }
  if (auto const ok = read_gps(); !ok.has_value()) { // the state line, and the position line while connected
    return ok;
  }
  last_status = std::chrono::steady_clock::now();
  report_changes(sink, before);
  if (settings.unit != unit) {
    built_schema = build_schema(); // the schema's ref_level unit follows the selection
    sink.schema_changed();         // a unit change on the front panel is a schema change too
  }
  return {};
}

// The instrument mode as it is now, the mode check: a change of the copy — also one a read synced and left unreported —
// goes to changed with the sequence raised and to schema_changed, and the call runs the flow of the new mode; a third
// mode ends the call with its message.
Result<void> FshDevice::check_mode(Sink &sink) {
  auto const reply = read_mode();
  if (!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  mode_check_done = true;
  auto const found = mode_of(*reply);
  if (!found.has_value()) {
    mode = "other";
    ++sequence;
    sink.changed({{Id{"mode"}, Value{mode}}}, sequence);
    return std::unexpected(device_error(mode_message(*reply), "mode"));
  }
  if (*found != mode || mode_unreported) {
    mode = *found;
    mode_unreported = false;
    sweeping = false; // the sweep state belongs to the mode; the next watch sends INIT:CONT ON again
    ++sequence; // the mode is shapes_data
    // The flow of the new mode runs with the new mode's values: one settings read refreshes the copy the flow reads, as
    // the read does on a sync, and the schema follows them.
    auto const read = read_mode_values();
    built_schema = build_schema();
    sink.changed({{Id{"mode"}, Value{mode}}}, sequence);
    sink.schema_changed(); // the schema is mode-dependent
    mode_changed = true;
    return read;
  }
  return {};
}

// The values that differ from `before` go to changed; a shapes_data change raises the sequence.
void FshDevice::report_changes(Sink &sink, Values const &before) {
  Values changed;
  bool shapes = false;
  auto const after = snapshot();
  for (auto const &[entry_index, value] : enumerate(after)) {
    auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
    if (!value_equals(before[index].second, value.second)) {
      changed.push_back(value);
      shapes = shapes || shapes_id(value.first);
    }
  }
  if (!changed.empty()) {
    if (shapes) {
      ++sequence; // a shapes_data value changed on the device
    }
    sink.changed(std::move(changed), sequence);
  }
}

// Starts one measurement: the sweep mode and the trigger source the measurement needs, then *CLS;:INIT;*OPC, and the
// frame it delivers carries the settings and the sequence it ran under.
Result<void> FshDevice::start_measurement(Sink &sink) {
  if (real32) {
    std::ignore = scpi.write("FORM ASC"); // the single measurement reads the trace in ASCII
    real32 = false;
  }
  // The single measurement needs single sweep mode and runs under the trigger source the user set: in continuous sweep
  // mode the overall measurement never ends and the *ESR? poll never completes (manual); an instrument that refuses the
  // source in its current state keeps the one it holds, and the *CLS clears the refused command's queue entry.
  std::ignore = scpi.write("INIT:CONT OFF");
  std::ignore = scpi.write("TRIG:SOUR " + std::string{find_scpi(trigger_sources, settings.trigger_source).value_or(settings.trigger_source)});
  if (auto const sent = scpi.write("*CLS;:INIT;*OPC"); !sent.has_value()) {
    return std::unexpected(lift(sent.error()));
  }
  Pending measurement;
  measurement.start = std::chrono::steady_clock::now();
  measurement.wall_start = std::chrono::system_clock::now();
  measurement.sequence = sequence;
  measurement.center_hz = settings.center_hz;
  measurement.span_hz = settings.span_hz;
  measurement.sweep_time_s = settings.sweep_time_s;
  measurement.unit = std::string{unit_label(settings.unit)};
  measurement.provenance = provenance_now();
  measurement.waiting = waits_for_trigger(settings.trigger_source);
  measurement.estimate_s =
      static_cast<double>(std::max<std::int64_t>(1, settings.sweep_count)) * (settings.sweep_time_s + sweep_overhead_s);
  measurement.last_report = measurement.start;
  armed = false;
  pending = std::move(measurement);
  awaiting = Await::none;
  reply.reset();
  sink.report(0, "sweep");
  return {};
}

// An abort of a wait for a pause or idle ends the call without an error; every other error goes to the caller.
Result<void> FshDevice::fail_acquire(Error error, Sink &sink) {
  if (error.code == Code::cancelled) {
    if (auto const stop = sink.stop_requested(); stop == StopReason::pause || stop == StopReason::idle) {
      return {}; // an abort of a wait for a pause or idle ends the call without an error
    }
  }
  return std::unexpected{std::move(error)};
}

// The reply of the awaited query, whichever step it belongs to: *ESR? polls the end, the flags open the trace read and
// the trace becomes the frame; the network analyzer measurement adds its calibration state and the second trace between
// them.
Result<void> FshDevice::process_reply(Sink &sink) {
  if (!reply.has_value() || !pending.has_value()) {
    return {}; // the callers hand it the reply of a running measurement; without either there is nothing to process
  }
  std::string const reply_text = *reply;
  reply.reset();
  auto const kind = std::exchange(awaiting, Await::none);
  Pending &measurement = *pending;
  bool const nan = measurement.nan; // the measurement's mode, not the live copy: a sync during the measurement keeps its frames of the mode that ran
  if (kind == Await::esr) {
    return process_esr_reply(measurement, reply_text);
  }
  if (kind == Await::flags) {
    auto const flags = fsh_flags(reply_text);
    if (!flags.has_value()) {
      pending.reset();
      return std::unexpected(flags.error());
    }
    measurement.flags = *flags;
    if (nan) {
      // The calibration state is read after the measurement's end, the state in which it answers.
      if (auto const sent = scpi.write("CAL:STAT?"); !sent.has_value()) {
        return std::unexpected(lift(sent.error()));
      }
      awaiting = Await::cal;
      await_since = std::chrono::steady_clock::now();
      return {};
    }
    if (auto const sent = scpi.write("TRAC:DATA? TRACE1"); !sent.has_value()) {
      return std::unexpected(lift(sent.error()));
    }
    awaiting = Await::trace;
    await_since = std::chrono::steady_clock::now();
    return {};
  }
  if (kind == Await::cal) {
    Values const before = snapshot();
    cal_status = trim(reply_text);
    report_changes(sink, before); // calibration.active follows CAL:STAT? and is shapes_data
    if (auto const sent = scpi.write("TRAC:DATA? TRACE1"); !sent.has_value()) {
      return std::unexpected(lift(sent.error()));
    }
    awaiting = Await::trace;
    await_since = std::chrono::steady_clock::now();
    return {};
  }
  if (kind == Await::phase) { // the network analyzer's TRACE2: the phases complete the magnitudes into the frame
    return finish_nan_measurement(sink, measurement, reply_text);
  }
  auto levels = parse_fsh_trace(reply_text);
  if (!levels.has_value()) {
    pending.reset();
    return std::unexpected(levels.error());
  }
  if (nan) { // the network analyzer's TRACE1 holds the magnitudes; the phases follow
    measurement.magnitudes = std::move(*levels);
    if (auto const sent = scpi.write("TRAC:DATA? TRACE2"); !sent.has_value()) {
      return std::unexpected(lift(sent.error()));
    }
    awaiting = Await::phase;
    await_since = std::chrono::steady_clock::now();
    return {};
  }
  Frame frame;
  frame.stream = "spectrum";
  frame.settings_sequence = measurement.sequence;
  frame.time_start = measurement.wall_start;
  frame.time = measurement.wall_end;
  if (measurement.span_hz == 0) { // zero span: the axis is time
    frame.x = Axis{.points = Grid{.start = 0, .stop = measurement.sweep_time_s,
                                  .count = static_cast<std::uint32_t>(trace_points)},
                   .unit = "s"};
  } else {
    frame.x = Axis{.points = Grid{.start = measurement.center_hz - (measurement.span_hz / 2),
                                  .stop = measurement.center_hz + (measurement.span_hz / 2),
                                  .count = static_cast<std::uint32_t>(trace_points)},
                   .unit = "Hz"};
  }
  frame.channels.push_back(Channel{.id = Id{"trace[1]"}, .unit = measurement.unit, .data = std::move(*levels)});
  frame.provenance = std::move(measurement.provenance);
  frame.uncalibrated = measurement.flags.uncalibrated;
  frame.overload = measurement.flags.overload;
  pending.reset();
  sink.frame(std::move(frame));
  return {};
}

// The *ESR? poll's reply: a number or a device error ends the measurement, the device's queue is read on an error bit,
// the end bit opens the flags query, and a still-running sweep waits one poll interval.
Result<void> FshDevice::process_esr_reply(Pending &measurement, std::string const &reply_text) {
  unsigned bits = 0;
  auto const text = trim(reply_text);
  if (std::from_chars(text.data(), text.data() + text.size(), bits).ec != std::errc{}) {
    pending.reset();
    return std::unexpected(device_error("*ESR? answers '" + reply_text + "'"));
  }
  if ((bits & error_bits) != 0) {
    pending.reset();
    auto const queue = scpi.check_errors();
    return std::unexpected(device_error("the FSH reports an error during the measurement (event status " + reply_text +
                                        ")" + (queue.has_value() ? "" : ": " + queue.error().message)));
  }
  if ((bits & 1U) != 0) {
    measurement.wall_end = std::chrono::system_clock::now();
    if (auto const sent = scpi.write("STAT:QUES?;:STAT:QUES:POW?"); !sent.has_value()) {
      return std::unexpected(lift(sent.error()));
    }
    awaiting = Await::flags;
    await_since = std::chrono::steady_clock::now();
    return {};
  }
  std::this_thread::sleep_for(poll_interval);
  return {};
}

// The network analyzer's TRACE2 completes the magnitudes into the frame.
Result<void> FshDevice::finish_nan_measurement(Sink &sink, Pending &measurement, std::string const &reply_text) {
  auto phases = parse_fsh_trace(reply_text);
  if (!phases.has_value()) {
    pending.reset();
    return std::unexpected(phases.error());
  }
  WallTime const start = measurement.wall_start;
  WallTime const end = measurement.wall_end;
  NanTrace const taken{.center_hz = measurement.center_hz,
                       .span_hz = measurement.span_hz,
                       .sweep_time_s = measurement.sweep_time_s,
                       .sequence = measurement.sequence,
                       .provenance = measurement.provenance,
                       .flags = measurement.flags,
                       .channel = measurement.channel};
  auto frame = nan_frame_of(taken, std::move(measurement.magnitudes), std::move(*phases), start, end);
  pending.reset();
  if (!frame.has_value()) {
    return std::unexpected(frame.error());
  }
  sink.frame(std::move(*frame));
  return {};
}

// A measurement that outlived its limit: *ESR? is polled until the FSH has finished it, the trace is not read.
Result<void> FshDevice::step_lost(Sink &sink) {
  auto const reply = scpi.query("*ESR?");
  if (!reply.has_value()) {
    return std::unexpected(lift(reply.error()));
  }
  unsigned bits = 0;
  auto const text = trim(*reply);
  if (std::from_chars(text.data(), text.data() + text.size(), bits).ec != std::errc{}) {
    pending.reset();
    return std::unexpected(device_error("*ESR? answers '" + *reply + "'"));
  }
  if ((bits & error_bits) != 0) {
    pending.reset();
    auto const queue = scpi.check_errors();
    return std::unexpected(device_error("the FSH reports an error (event status " + *reply + ")" +
                                        (queue.has_value() ? "" : ": " + queue.error().message)));
  }
  if ((bits & 1U) != 0) {
    pending.reset();
    return {};
  }
  report_progress(sink);
  std::this_thread::sleep_for(poll_interval);
  return {};
}

// One step of the single measurement: the end is polled with *ESR? in short slices, and a reply still outstanding when
// the call returns stays awaited.
Result<void> FshDevice::step_measurement(Sink &sink) {
  if (!pending.has_value()) {
    return {}; // the loop starts a measurement when none is pending; there is nothing to step then
  }
  Pending &running = *pending; // no call between the check and the last use resets the pending measurement
  report_progress(sink);
  if (running.lost) {
    return step_lost(sink);
  }
  if (awaiting == Await::none) {
    if (auto const sent = scpi.write("*ESR?"); !sent.has_value()) {
      return std::unexpected(lift(sent.error()));
    }
    awaiting = Await::esr;
    await_since = std::chrono::steady_clock::now();
    reply.reset();
  }
  if (!reply.has_value()) {
    auto const got = scpi.read_reply(slice);
    if (got.has_value()) {
      reply = *got;
    } else if (got.error().status != transport::Status::timeout) {
      return std::unexpected(lift(got.error()));
    } else if (std::chrono::steady_clock::now() - await_since >= reply_limit) {
      abandon_reply();
      return std::unexpected(Error{.code = Code::timeout, .message = "fsh: no reply within 5 s", .id = ""});
    }
  }
  // The limit does not run while the measurement waits for a signal trigger: the wait is bounded only by the user.
  if (!running.waiting &&
      std::chrono::duration<double>(std::chrono::steady_clock::now() - running.start).count() > limit_s()) {
    running.lost = true; // the measurement is not aborted
    awaiting = Await::none;
    reply.reset();
    return std::unexpected(Error{.code = Code::timeout, .message = "fsh: the measurement did not end in time", .id = ""});
  }
  return reply.has_value() ? process_reply(sink) : Result<void>{};
}

// The progress of the running measurement, at most every progress_interval: the sweep's fraction, or the wait for a
// signal trigger with no fraction while the measurement waits for it.
void FshDevice::report_progress(Progress &progress) {
  if (!pending.has_value()) {
    return; // the callers report the progress of a running measurement
  }
  auto const now = std::chrono::steady_clock::now();
  if (now - pending->last_report >= progress_interval) {
    pending->last_report = now;
    if (pending->waiting) {
      progress.report(std::numeric_limits<double>::quiet_NaN(), "waiting for trigger");
      return;
    }
    auto const elapsed = std::chrono::duration<double>(now - pending->start).count();
    progress.report(std::min(max_progress_fraction, elapsed / pending->estimate_s), "sweep");
  }
}

// The longest a single measurement may run: the floor of the options or twice its estimate, whichever is more.
double FshDevice::limit_s() const {
  double const estimate = pending.has_value() ? pending->estimate_s : 0;
  return std::max(std::chrono::duration<double>(options.sweep_limit_floor).count(), 2 * estimate);
}

// Writes the trace query and captures what its frame carries. The watch holds FORM REAL,32 across its frames: the
// format is written when the instrument is not already in it, the query on its own every frame.
Result<void> FshDevice::start_trace() {
  if (!real32) {
    if (auto const sent = scpi.write("FORM REAL,32"); !sent.has_value()) {
      return std::unexpected(lift(sent.error()));
    }
    real32 = true;
  }
  if (auto const sent = scpi.write("TRAC:DATA? TRACE1"); !sent.has_value()) {
    return std::unexpected(lift(sent.error()));
  }
  TraceRead trace_read;
  trace_read.query_time = std::chrono::steady_clock::now();
  trace_read.center_hz = settings.center_hz;
  trace_read.span_hz = settings.span_hz;
  trace_read.sweep_time_s = settings.sweep_time_s;
  trace_read.sequence = sequence;
  trace_read.unit = std::string{unit_label(settings.unit)};
  trace_read.provenance = provenance_now();
  trace = std::move(trace_read);
  return {};
}

// The frame of a finished trace read.
Frame FshDevice::frame_of_trace(TraceRead const &trace_read, std::vector<float> levels, WallTime when) const {
  Frame frame;
  frame.stream = "spectrum";
  frame.settings_sequence = trace_read.sequence;
  frame.time_start = when;
  frame.time = when;
  if (trace_read.span_hz == 0) { // zero span: the axis is time
    frame.x = Axis{.points = Grid{.start = 0, .stop = trace_read.sweep_time_s,
                                  .count = static_cast<std::uint32_t>(trace_points)},
                   .unit = "s"};
  } else {
    frame.x = Axis{.points = Grid{.start = trace_read.center_hz - (trace_read.span_hz / 2),
                                  .stop = trace_read.center_hz + (trace_read.span_hz / 2),
                                  .count = static_cast<std::uint32_t>(trace_points)},
                   .unit = "Hz"};
  }
  frame.channels.push_back(Channel{.id = Id{"trace[1]"}, .unit = trace_read.unit, .data = std::move(levels)});
  frame.provenance = trace_read.provenance;
  frame.uncalibrated = last_flags.uncalibrated;
  frame.overload = last_flags.overload;
  return frame;
}

// Finishes the pending trace read: reads the block and returns its frame, or nothing when stop() ends the read without
// an error. The empty block `#10\n` and any other complete block that is no 631-point trace are asked again within the
// reply limit; a reply invalid until the limit is a device error, and an abandoned read leaves ASC.
Result<std::optional<Frame>> FshDevice::finish_trace(std::function<std::optional<Result<void>>()> const &stop) {
  if (!trace.has_value()) {
    return std::nullopt; // the callers finish a read they started; there is nothing to finish when there is none
  }
  auto const give_up = [this](Error error) -> Result<std::optional<Frame>> {
    raw_stream->discard_input();
    trace.reset();
    std::ignore = scpi.write("FORM ASC"); // the instrument does not stay in REAL,32
    real32 = false;
    return std::unexpected{std::move(error)};
  };
  for (;;) {
    if (auto const ended = stop(); ended.has_value()) {
      if (!ended->has_value()) {
        return std::unexpected(ended->error());
      }
      return std::nullopt;
    }
    bool const complete = trace_bytes_complete(trace->bytes);
    auto const late = std::chrono::steady_clock::now() - trace->query_time >= reply_limit;
    if (complete) {
      auto levels = parse_fsh_real32_trace(trace->bytes);
      if (!levels.has_value()) {
        // The empty block `#10` or a short block: the trace is not ready yet; ask again within the limit.
        bool const not_ready = trace->bytes.starts_with('#') && trace->bytes.size() < real32_reply_bytes;
        if (!not_ready) {
          return give_up(levels.error());
        }
        if (late) {
          return give_up(Error{.code = Code::timeout, .message = "fsh: no trace within 5 s", .id = ""});
        }
        trace->bytes.clear();
        if (auto const sent = scpi.write("TRAC:DATA? TRACE1"); !sent.has_value()) { // the watch holds REAL,32
          return std::unexpected(lift(sent.error()));
        }
        continue;
      }
      auto frame = frame_of_trace(*trace, std::move(*levels), std::chrono::system_clock::now());
      trace.reset();
      return frame; // the instrument stays in REAL,32 for the next frame
    }
    auto const chunk = raw_stream->read_until("\n", slice);
    if (chunk.has_value()) {
      trace->bytes += *chunk;
    } else if (chunk.error().status != transport::Status::timeout) {
      return std::unexpected(lift(chunk.error()));
    } else if (late) {
      return give_up(Error{.code = Code::timeout, .message = "fsh: no reply within 5 s", .id = ""});
    }
  }
}

// Finishes the pending trace read in acquire: the frame goes through sink.
Result<void> FshDevice::read_trace(Sink &sink) {
  auto frame = finish_trace([&] { return continuous_stop(sink); });
  if (!frame.has_value()) {
    return std::unexpected(frame.error());
  }
  auto &finished = *frame;
  if (finished.has_value()) {
    sink.frame(std::move(*finished));
  }
  return {};
}

// Finishes the pending trace read in read, write or run: the frame goes to held_frame for the next acquire.
Result<void> FshDevice::hold_trace(Progress &progress) {
  auto frame = finish_trace([&]() -> std::optional<Result<void>> {
    if (auto const ok = stopped(progress); !ok.has_value()) {
      return ok;
    }
    return std::nullopt;
  });
  if (!frame.has_value()) {
    return std::unexpected(frame.error());
  }
  auto &finished = *frame;
  if (finished.has_value()) {
    held_frame = std::move(*finished);
  }
  return {};
}

// --------------------------------------------------------------------------- The network analyzer flow: the watch and
// the measurement with the mode's commands; the waits, the progress reports, the limit and the stop reasons are the
// spectrum analyzer's.

// The no-value sentinel the swept trace answers when the tracking generator does not track: |v| above it.
constexpr double nan_sentinel = 1e37;
// The degrees-to-radians factor of the phase trace.
constexpr float deg_to_rad = std::numbers::pi_v<float> / 180.0F;

// The network analyzer's continuous watch: the FSH sweeps with INIT:CONT ON and every pass reads its newest
// magnitudes and phases; the mode check ran in acquire.
/**
 * The frame's two traces, asked until both are complete: an empty or short reply is the trace register not filled yet
 * after INIT:CONT ON or a settings change, and when TRACE2 comes back short the magnitudes go too, so one frame's two
 * traces come from one fill of the register, within the one 5 s limit of the pair.
 *
 * @param sink the pass's sink; its stop reasons end the call, and nothing ends the pass with an error
 *
 * @return nullopt when a stop ended the pass, the TRACE1 and TRACE2 replies when both are complete, otherwise the error
 * of the query or the timeout of the pair's 5 s limit
 */
std::optional<Result<std::pair<std::string, std::string>>> FshDevice::ask_nan_trace_pair(Sink &sink) {
  auto const start = std::chrono::steady_clock::now();
  std::optional<std::string> magnitudes;
  for (;;) {
    if (auto const stop = continuous_stop(sink); stop.has_value()) {
      if (!stop->has_value()) {
        return std::unexpected(stop->error());
      }
      return std::nullopt; // the stop ended the pass; the call ends with Ok
    }
    if (!magnitudes.has_value()) {
      auto reply = scpi.query("TRAC:DATA? TRACE1");
      if (!reply.has_value()) {
        return std::unexpected(lift(reply.error()));
      }
      if (nan_trace_complete(*reply)) {
        magnitudes = std::move(*reply);
      } else if (std::chrono::steady_clock::now() - start >= reply_limit) {
        return std::unexpected(Error{.code = Code::timeout, .message = "fsh: no trace within 5 s", .id = ""});
      } else {
        std::this_thread::sleep_for(poll_interval);
        continue;
      }
    }
    auto reply = scpi.query("TRAC:DATA? TRACE2");
    if (!reply.has_value()) {
      return std::unexpected(lift(reply.error()));
    }
    if (nan_trace_complete(*reply)) {
      return std::pair<std::string, std::string>{std::move(*magnitudes), std::move(*reply)};
    }
    // The register was cleared after the magnitudes were read: the pair must come from one fill, so both are asked
    // again.
    magnitudes.reset();
    if (std::chrono::steady_clock::now() - start >= reply_limit) {
      return std::unexpected(Error{.code = Code::timeout, .message = "fsh: no trace within 5 s", .id = ""});
    }
    std::this_thread::sleep_for(poll_interval);
  }
}

Result<void> FshDevice::acquire_nan_continuous(Sink &sink) {
  // The setup the flow needs, written unchecked when the watch starts.
  std::ignore = scpi.write("FORM ASC");
  real32 = false; // the flag mirrors the format last sent
  if (auto const ok = ensure_tg_auto(sink); !ok.has_value()) {
    return fail_acquire(ok.error(), sink);
  }
  std::ignore = scpi.write("MEAS:FORM MPH");
  for (;;) {
    if (auto const stop = continuous_stop(sink); stop.has_value()) {
      return *stop;
    }
    if (std::chrono::steady_clock::now() - last_status >= options.status_interval) {
      if (auto const ok = poll_nan_continuous(sink); !ok.has_value()) {
        return fail_acquire(ok.error(), sink);
      }
    }
    if (!sweeping) {
      if (auto const sent = scpi.write("INIT:CONT ON"); !sent.has_value()) {
        return fail_acquire(lift(sent.error()), sink);
      }
      sweeping = true;
      sweep_started = std::chrono::steady_clock::now();
    }
    if (auto const waited = wait_sweep_window(sink, nan_settings.sweep_time_s); waited.has_value()) {
      return *waited;
    }
    auto traces = ask_nan_trace_pair(sink);
    if (!traces.has_value()) {
      return {}; // the stop ended the pass
    }
    if (!traces->has_value()) {
      return fail_acquire(traces->error(), sink);
    }
    auto mag = parse_fsh_trace(traces->value().first);
    if (!mag.has_value()) {
      return fail_acquire(mag.error(), sink);
    }
    auto phase = parse_fsh_trace(traces->value().second);
    if (!phase.has_value()) {
      return fail_acquire(phase.error(), sink);
    }
    NanTrace const taken{.center_hz = nan_settings.center_hz,
                         .span_hz = nan_settings.span_hz,
                         .sweep_time_s = nan_settings.sweep_time_s,
                         .sequence = sequence,
                         .provenance = provenance_now(),
                         .flags = last_flags,
                         .channel = nan_channel_id(nan_settings.s_parameter)};
    auto const when = std::chrono::system_clock::now();
    auto frame = nan_frame_of(taken, std::move(*mag), std::move(*phase), when, when);
    if (!frame.has_value()) {
      return fail_acquire(frame.error(), sink);
    }
    sink.frame(std::move(*frame));
  }
}

// The network analyzer's single measurement: one at a time, started with the setup writes and *CLS;:INIT;*OPC, its
// end polled with *ESR?; the mode check ran in acquire.
Result<void> FshDevice::acquire_nan_single(Sink &sink) {
  bool mode_checked = mode_check_done; // acquire checked the mode when the call began in the other mode
  for (;;) {
    if (auto const stop = sink.stop_requested(); stop != StopReason::none) {
      return stop == StopReason::close ? cancelled("acquire was ended by close") : Result<void>{};
    }
    if (!pending.has_value()) {
      auto const begin = start_next_nan_measurement(sink, mode_checked);
      if (!begin.has_value()) {
        return fail_acquire(begin.error(), sink);
      }
      if (!*begin) {
        return {};
      }
      mode_checked = true;
      continue;
    }
    if (auto const stepped = step_measurement(sink); !stepped.has_value()) {
      return fail_acquire(stepped.error(), sink);
    }
  }
}

// The start of a new network analyzer measurement: the mode check and the status poll when they are due, then the setup
// writes and the INIT; false ends the call — continuous is off and nothing is armed.
Result<bool> FshDevice::start_next_nan_measurement(Sink &sink, bool mode_checked) {
  bool const status_due = std::chrono::steady_clock::now() - last_status >= options.status_interval;
  if (!mode_checked || status_due) {
    Result<void> ok = mode_checked ? Result<void>{} : check_mode(sink);
    if (ok.has_value() && status_due && !mode_changed) {
      ok = poll_nan_status(sink); // no poll after a mode change: the new mode polls its own
    }
    if (!ok.has_value()) {
      return std::unexpected(ok.error());
    }
    if (mode_changed) {
      return false; // the mode changed under the call: acquire runs the flow of the new mode
    }
  }
  if (!continuous && !armed) {
    return false;
  }
  if (auto const started = start_nan_measurement(sink); !started.has_value()) {
    return std::unexpected(started.error());
  }
  return true;
}

// Starts one network analyzer measurement: the setup writes the flow needs, then *CLS;:INIT;*OPC, and the frame it
// delivers carries the settings and the sequence it ran under.
Result<void> FshDevice::start_nan_measurement(Sink &sink) {
  // The setup is written unchecked, as the spectrum measurement's sweep-state writes are: the instrument that refuses
  // one keeps the state it holds.
  std::ignore = scpi.write("FORM ASC");
  real32 = false; // the flag mirrors the format last sent
  if (auto const ok = ensure_tg_auto(sink); !ok.has_value()) {
    return ok;
  }
  std::ignore = scpi.write("MEAS:FORM MPH");
  std::ignore = scpi.write("INIT:CONT OFF");
  if (auto const sent = scpi.write("*CLS;:INIT;*OPC"); !sent.has_value()) {
    return std::unexpected(lift(sent.error()));
  }
  Pending measurement;
  measurement.start = std::chrono::steady_clock::now();
  measurement.wall_start = std::chrono::system_clock::now();
  measurement.sequence = sequence;
  measurement.center_hz = nan_settings.center_hz;
  measurement.span_hz = nan_settings.span_hz;
  measurement.sweep_time_s = nan_settings.sweep_time_s;
  measurement.unit = ""; // the S-parameter frame's channel carries no unit
  measurement.nan = true; // the measurement runs in the network analyzer mode
  measurement.channel = nan_channel_id(nan_settings.s_parameter); // the selection the measurement runs under
  measurement.provenance = provenance_now();
  measurement.waiting = false; // the schema of the mode carries no trigger parameter; the measurement runs under the source the instrument holds
  measurement.estimate_s = static_cast<double>(std::max<std::int64_t>(1, nan_settings.sweep_count)) *
                           (nan_settings.sweep_time_s + sweep_overhead_s);
  measurement.last_report = measurement.start;
  armed = false;
  pending = std::move(measurement);
  awaiting = Await::none;
  reply.reset();
  sink.report(0, "sweep");
  return {};
}

/**
 * Keeps the tracking generator tracking without moving the window the instrument holds: `SOUR:TG:AUTO?` answers `1`
 * when the generator tracks and `0` when it does not, and a query that fails or answers otherwise ends the call in an
 * error. On `0` the window read from `FREQ:STAR?`/`FREQ:STOP?` before the write goes back after `SOUR:TG:AUTO ON`
 * (which re-derives it); a window whose span reads 0 — what the front panel's auto off collapses it to — restores
 * nothing. The settings read back afterwards report what changed.
 *
 * @param sink the watch's sink, for the changed report of the read-back
 * @return an error when the query fails or answers otherwise than `0` or `1`, the window cannot be read, the
 * settings cannot be read back or the FSH does not hold the window
 */
Result<void> FshDevice::ensure_tg_auto(Sink &sink) {
  auto const reply = ask("SOUR:TG:AUTO?");
  if (!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const tracks = trim(*reply);
  if (tracks == "1") {
    return {}; // the generator tracks; the write would move the window
  }
  if (tracks != "0") {
    return std::unexpected(device_error("SOUR:TG:AUTO? answered '" + std::string{tracks} + "', not 0 or 1"));
  }
  // The window comes from the instrument, not from the settings copy: the copy can be stale or hold the span-0 window
  // the front panel's auto off leaves (probe 2026-12-18).
  auto const start_reply = ask("FREQ:STAR?");
  if (!start_reply.has_value()) {
    return std::unexpected(start_reply.error());
  }
  auto const stop_reply = ask("FREQ:STOP?");
  if (!stop_reply.has_value()) {
    return std::unexpected(stop_reply.error());
  }
  auto const start_hz = parse_number(*start_reply);
  auto const stop_hz = parse_number(*stop_reply);
  if (!start_hz.has_value() || !stop_hz.has_value()) {
    return std::unexpected(device_error("the window answers '" + *start_reply + "' and '" + *stop_reply + "', not numbers"));
  }
  auto const restore = *stop_hz > *start_hz; // a span of 0 restores nothing
  Values const before = snapshot();
  std::ignore = scpi.write("SOUR:TG:AUTO ON");
  if (restore) {
    std::ignore = scpi.write("FREQ:STAR " + format("%.0f", *start_hz));
    std::ignore = scpi.write("FREQ:STOP " + format("%.0f", *stop_hz));
  }
  if (auto const ok = read_nan_settings(); !ok.has_value()) {
    return ok;
  }
  report_changes(sink, before);
  if (restore) {
    auto const center_hz = (*start_hz + *stop_hz) / 2;
    auto const span_hz = *stop_hz - *start_hz;
    if (!same_value(Value{center_hz}, Value{nan_settings.center_hz}) ||
        !same_value(Value{span_hz}, Value{nan_settings.span_hz})) {
      return std::unexpected(device_error("the FSH did not hold the window back after the tracking generator's auto write: " +
                          std::to_string(center_hz) + " Hz center and " + std::to_string(span_hz) + " Hz span asked, " +
                          std::to_string(nan_settings.center_hz) + " Hz center and " + std::to_string(nan_settings.span_hz) +
                          " Hz span held"));
    }
  }
  return {};
}

// The status poll of the continuous mode in the network analyzer: the two flags and the eleven settings fields in one
// line, so a front-panel change reaches the plot and the schema.
Result<void> FshDevice::poll_nan_continuous(Sink &sink) {
  Values const before = snapshot();
  std::string const select_before = nan_settings.s_parameter;
  auto const reply = scpi.query(nan_status_poll);
  if (!reply.has_value()) {
    return std::unexpected(lift(reply.error()));
  }
  auto const poll = parse_fsh_nan_poll(*reply);
  if (!poll.has_value()) {
    return std::unexpected(poll.error());
  }
  last_flags = poll->flags;
  nan_settings = poll->settings;
  last_status = std::chrono::steady_clock::now();
  report_changes(sink, before);
  if (nan_settings.s_parameter != select_before) {
    built_schema = build_schema(); // the stream's channels follow the selection
    sink.schema_changed();
  }
  return {};
}

// The status poll of the single mode in the network analyzer: the settings query and the two power queries, then what
// changed of them.
Result<void> FshDevice::poll_nan_status(Sink &sink) {
  Values const before = snapshot();
  std::string const select_before = nan_settings.s_parameter;
  if (auto const ok = read_nan_settings(); !ok.has_value()) {
    return ok;
  }
  if (auto const ok = read_power(); !ok.has_value()) {
    return ok;
  }
  last_status = std::chrono::steady_clock::now();
  report_changes(sink, before);
  if (nan_settings.s_parameter != select_before) {
    built_schema = build_schema(); // the stream's channels follow the selection
    sink.schema_changed();
  }
  return {};
}

// The frame of the network analyzer flow: the 631 magnitudes in dB and the 631 phases in degrees as one complex channel
// of the stream `s_parameters`, the window at the start, and the flags and provenance the read ran under.
Result<Frame> FshDevice::nan_frame_of(NanTrace const &taken, std::vector<float> magnitudes, std::vector<float> phases,
                                      WallTime start, WallTime end) {
  std::vector<std::complex<float>> data;
  data.reserve(magnitudes.size());
  for (std::size_t index = 0; index < magnitudes.size(); ++index) {
    if (std::abs(magnitudes[index]) > nan_sentinel) {
      return std::unexpected(device_error("TRACE1 holds '" + std::to_string(magnitudes[index]) + "', the no-value sentinel"));
    }
    if (std::abs(phases[index]) > nan_sentinel) {
      return std::unexpected(device_error("TRACE2 holds '" + std::to_string(phases[index]) + "', the no-value sentinel"));
    }
    data.push_back(
        std::polar<float>(std::pow(10.0F, magnitudes[index] / 20.0F), phases[index] * deg_to_rad)); // the complex linear S-parameter
  }
  Frame frame;
  frame.stream = "s_parameters";
  frame.settings_sequence = taken.sequence;
  frame.time_start = start;
  frame.time = end;
  if (taken.span_hz == 0) { // zero span: the axis is time
    frame.x = Axis{.points = Grid{.start = 0, .stop = taken.sweep_time_s, .count = static_cast<std::uint32_t>(trace_points)},
                   .unit = "s"};
  } else {
    frame.x = Axis{.points = Grid{.start = taken.center_hz - (taken.span_hz / 2),
                                  .stop = taken.center_hz + (taken.span_hz / 2),
                                  .count = static_cast<std::uint32_t>(trace_points)},
                   .unit = "Hz"};
  }
  frame.channels.push_back(Channel{.id = Id{taken.channel}, .unit = "", .data = std::move(data)});
  frame.provenance = taken.provenance;
  frame.uncalibrated = taken.flags.uncalibrated;
  frame.overload = taken.flags.overload;
  return frame;
}

} // namespace rfbench::plugins::fsh