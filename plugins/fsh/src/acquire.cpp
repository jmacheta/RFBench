#include "fsh_internal.hpp"
#include "rfbench/transport/contract.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <format>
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
// The two status numbers, the settings and the GPS state.
constexpr std::size_t settings_parts = 27;
constexpr std::size_t poll_parts = 2 + settings_parts + 3;
} // namespace

Result<void> FshDevice::acquire(Sink &sink) {
  Current const current{*this, sink};
  if(held_frame.has_value()) { // a frame finished by read, write or run is delivered before the call's own work
    sink.frame(*held_frame);
    held_frame.reset();
  }
  mode_check_done = false;
  mode_changed = false;
  for(;;) {
    // A call that resumes a pending measurement does not check the mode; the spectrum analyzer's flows check it after a pending trace read.
    if(mode == "network_analyzer" && !mode_check_done && (continuous || !pending.has_value())) {
      if(auto const ok = check_mode(sink); !ok.has_value()) {
        return fail_acquire(ok.error(), sink);
      }
      if(mode_changed) {
        mode_changed = false;
        continue;
      }
    }
    auto ran = continuous ? acquire_continuous(sink) : acquire_single(sink);
    if(ran.has_value() && mode_changed) {
      mode_changed = false;
      continue; // the mode changed under the call: it runs the flow of the new mode
    }
    return ran;
  }
}

// Close ends with cancelled, idle turns the sweep off, a pause leaves it running; nullopt while no stop holds.
std::optional<Result<void>> FshDevice::continuous_stop(Sink &sink) {
  auto const stop = sink.stop_requested();
  if(stop == StopReason::none) {
    return std::nullopt;
  }
  if(stop == StopReason::close) {
    return cancelled("acquire was ended by close");
  }
  if(stop == StopReason::idle) {
    std::vector<std::string_view> commands;
    if(std::exchange(real32, false)) {
      commands.emplace_back("FORM ASC"); // the instrument does not stay in REAL,32
    }
    if(std::exchange(sweeping, false)) {
      commands.emplace_back("INIT:CONT ON"); // the front panel's normal state
    }
    for(auto const command : commands) {
      if(auto const sent = scpi.write(command); !sent.has_value()) {
        return fail_acquire(lift(sent.error()), sink);
      }
    }
  }
  return Result<void>{};
}

// The returned Result ends the call; nullopt when the watch goes on.
std::optional<Result<void>> FshDevice::begin_watch(Sink &sink, bool &mode_checked) {
  if(mode == "network_analyzer") {
    if(auto const ok = set_up_nan(sink); !ok.has_value()) {
      return fail_acquire(ok.error(), sink);
    }
  } else if(trace.has_value()) {
    if(auto const ok = read_trace(sink); !ok.has_value()) {
      return fail_acquire(ok.error(), sink);
    }
  } else if(!mode_checked) { // one INST? per call: a handoff from the other mode's flow has asked it already
    if(auto const ok = check_mode(sink); !ok.has_value()) {
      return fail_acquire(ok.error(), sink);
    }
    mode_checked = true;
    if(mode_changed) {
      return Result<void>{}; // the mode changed under the call: acquire runs the flow of the new mode
    }
  }
  return std::nullopt;
}

Result<void> FshDevice::acquire_continuous(Sink &sink) {
  bool const nan = mode == "network_analyzer";
  bool mode_checked = mode_check_done; // acquire checked the mode when the call began in the network analyzer mode
  if(auto const ended = begin_watch(sink, mode_checked); ended.has_value()) {
    return *ended;
  }
  for(;;) {
    if(auto const pass = prepare_watch_pass(sink, mode_checked); pass.has_value()) {
      return *pass;
    }
    if(!nan && waits_for_trigger(settings.trigger_source)) {
      if(auto const waited = wait_for_trigger(sink); waited.has_value()) {
        return *waited;
      }
      continue; // the poll is due: the next pass reads it, and a changed source resumes the normal steps
    }
    if(auto const waited = wait_sweep_window(sink, nan ? nan_settings.sweep_time_s : settings.sweep_time_s); waited.has_value()) {
      return *waited;
    }
    if(nan) {
      if(auto const pass = read_nan_frame(sink); pass.has_value()) {
        return *pass;
      }
      continue;
    }
    if(auto const started = start_trace(); !started.has_value()) {
      return fail_acquire(started.error(), sink);
    }
    if(auto const ok = read_trace(sink); !ok.has_value()) {
      return fail_acquire(ok.error(), sink);
    }
  }
}

// The returned Result ends the call; nullopt when the pass may read its trace.
std::optional<Result<void>> FshDevice::prepare_watch_pass(Sink &sink, bool &mode_checked) {
  if(auto const stop = continuous_stop(sink); stop.has_value()) {
    return stop;
  }
  if(!mode_checked) {
    mode_checked = true;
    if(auto const ok = check_mode(sink); !ok.has_value()) {
      return fail_acquire(ok.error(), sink);
    }
    if(mode_changed) {
      return Result<void>{}; // the mode changed under the call: acquire runs the flow of the new mode
    }
  }
  if(std::chrono::steady_clock::now() - last_status >= options.status_interval) {
    if(auto const ok = poll_continuous(sink); !ok.has_value()) {
      return fail_acquire(ok.error(), sink);
    }
  }
  if(!sweeping) {
    if(auto const sent = scpi.write("INIT:CONT ON"); !sent.has_value()) {
      return fail_acquire(lift(sent.error()), sink);
    }
    sweeping = true;
    sweep_started = std::chrono::steady_clock::now();
  }
  return std::nullopt;
}

// No query is written while the FSH waits for a signal; the wait ends at the poll that is due.
std::optional<Result<void>> FshDevice::wait_for_trigger(Sink &sink) {
  auto last_report = SteadyTime{};
  for(;;) {
    if(auto const stop = continuous_stop(sink); stop.has_value()) {
      return stop;
    }
    auto const now = std::chrono::steady_clock::now();
    if(now - last_report >= progress_interval) {
      last_report = now;
      sink.report(std::numeric_limits<double>::quiet_NaN(), "waiting for trigger");
    }
    auto const left = last_status + options.status_interval - now;
    if(left <= SteadyTime::duration::zero()) {
      return std::nullopt;
    }
    std::this_thread::sleep_for(std::min<SteadyTime::duration>(left, slice));
  }
}

// `sweep_time_s` is the mode's copy; nullopt when the window elapsed.
std::optional<Result<void>> FshDevice::wait_sweep_window(Sink &sink, double sweep_time_s) {
  RFBENCH_ASSERT(sweep_time_s >= 0);
  auto const wait_s = sweep_time_s + sweep_margin_s;
  auto last_report = sweep_started;
  for(;;) {
    if(auto const stop = continuous_stop(sink); stop.has_value()) {
      return stop;
    }
    auto const now = std::chrono::steady_clock::now();
    auto const elapsed = std::chrono::duration<double>(now - sweep_started).count();
    if(elapsed >= wait_s) {
      return std::nullopt;
    }
    if(now - last_report >= progress_interval) {
      last_report = now;
      sink.report(std::min(max_progress_fraction, elapsed / wait_s), "sweep");
    }
    auto const left = std::chrono::duration_cast<SteadyTime::duration>(std::chrono::duration<double, std::milli>{(wait_s - elapsed) * 1000.0});
    std::this_thread::sleep_for(std::min<SteadyTime::duration>(left, slice));
  }
}

Result<void> FshDevice::acquire_single(Sink &sink) {
  bool mode_checked = mode_check_done; // acquire checked the mode when the call began in the network analyzer mode
  for(;;) {
    if(auto const stop = sink.stop_requested(); stop != StopReason::none) {
      return ended_by(stop);
    }
    if(!pending.has_value()) {
      auto const begin = start_next_measurement(sink, mode_checked);
      if(!begin.has_value()) {
        return fail_acquire(begin.error(), sink);
      }
      if(!*begin) {
        return {};
      }
      mode_checked = true;
      continue;
    }
    if(auto const stepped = step_measurement(sink); !stepped.has_value()) {
      return fail_acquire(stepped.error(), sink);
    }
  }
}

// False ends the call: continuous is off and nothing is armed.
Result<bool> FshDevice::start_next_measurement(Sink &sink, bool mode_checked) {
  bool const status_due = std::chrono::steady_clock::now() - last_status >= options.status_interval;
  if(!mode_checked || status_due) {
    Result<void> ok = mode_checked ? Result<void>{} : check_mode(sink);
    if(ok.has_value() && status_due && !mode_changed) {
      ok = poll_status(sink); // no poll after a mode change: the new mode polls its own
    }
    if(!ok.has_value()) {
      return std::unexpected(ok.error());
    }
    if(mode_changed) {
      return false; // the mode changed under the call: acquire runs the flow of the new mode
    }
  }
  if(!continuous && !armed) {
    return false;
  }
  if(auto const started = start_measurement(sink); !started.has_value()) {
    return std::unexpected(started.error());
  }
  return true;
}

// One round trip; no settings or power query.
Result<void> FshDevice::poll_continuous(Sink &sink) {
  Values const before = snapshot();
  std::string const selected = schema_selection();
  if(auto const ok = mode == "network_analyzer" ? read_nan_poll() : read_poll(); !ok.has_value()) {
    return ok;
  }
  finish_poll(sink, before, selected);
  return {};
}

Result<void> FshDevice::read_poll() {
  auto const reply = ask(std::format("STAT:QUES?;:STAT:QUES:POW?;:{};:{}", settings_query, gps_state_query));
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const parts = split(*reply, ';');
  if(parts.size() != poll_parts) {
    return std::unexpected(device_error(std::format("the status poll reply has {} fields, not {}: '{}'", parts.size(), poll_parts, *reply)));
  }
  auto const joined = [&parts](std::size_t first, std::size_t count) {
    return parts | std::views::drop(first) | std::views::take(count) | std::views::join_with(';') | std::ranges::to<std::string>();
  };
  auto const flags = fsh_flags(joined(0, 2));
  if(!flags.has_value()) {
    return std::unexpected(flags.error());
  }
  auto const parsed = parse_fsh_settings(joined(2, settings_parts));
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  auto const gps = parse_fsh_gps_state(joined(2 + settings_parts, 3));
  if(!gps.has_value()) {
    return std::unexpected(gps.error());
  }
  last_flags = *flags;
  settings = *parsed;
  apply_gps_state(*gps);
  if(gps_state.receiver && gps_state.connected) {
    if(auto const ok = read_gps_position(); !ok.has_value()) { // one extra round trip
      return ok;
    }
  }
  return {};
}

Result<void> FshDevice::read_nan_poll() {
  auto const reply = scpi.query(nan_status_poll);
  if(!reply.has_value()) {
    return std::unexpected(lift(reply.error()));
  }
  auto const poll = parse_fsh_nan_poll(*reply);
  if(!poll.has_value()) {
    return std::unexpected(poll.error());
  }
  last_flags = poll->flags;
  nan_settings = poll->settings;
  return {};
}

// The level unit, or the network analyzer's selection.
std::string FshDevice::schema_selection() const { return mode == "network_analyzer" ? nan_settings.s_parameter : settings.unit; }

void FshDevice::finish_poll(Sink &sink, Values const &before, std::string const &selected) {
  last_status = std::chrono::steady_clock::now();
  report_changes(sink, before);
  if(schema_selection() != selected) {
    built_schema = build_schema();
    sink.schema_changed();
  }
}

// The GPS only in the spectrum analyzer mode.
Result<void> FshDevice::poll_status(Sink &sink) {
  Values const before = snapshot();
  std::string const selected = schema_selection();
  bool const nan = mode == "network_analyzer";
  if(auto const ok = nan ? read_nan_settings() : read_settings(); !ok.has_value()) {
    return ok;
  }
  if(auto const ok = read_power(); !ok.has_value()) {
    return ok;
  }
  if(!nan) {
    if(auto const ok = read_gps(); !ok.has_value()) {
      return ok;
    }
  }
  finish_poll(sink, before, selected);
  return {};
}

// Also reports a change that a read synced and left unreported; a third mode ends the call with its message.
Result<void> FshDevice::check_mode(Sink &sink) {
  auto const reply = read_mode();
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  mode_check_done = true;
  auto const found = mode_of(*reply);
  if(!found.has_value()) {
    if(mode != "other" || mode_unreported) { // reported once: a retry in the same mode moves nothing
      mode = "other";
      mode_unreported = false;
      ++sequence;
      sink.changed({{Id{"mode"}, Value{mode}}}, sequence);
    }
    return std::unexpected(device_error(mode_message(*reply), "mode"));
  }
  if(*found != mode || mode_unreported) {
    mode = *found;
    mode_unreported = false;
    sweeping = false; // the sweep state belongs to the mode; the next watch sends INIT:CONT ON again
    ++sequence;       // the mode is shapes_data
    auto const read = read_mode_values();
    built_schema = build_schema();
    sink.changed({{Id{"mode"}, Value{mode}}}, sequence);
    sink.schema_changed();
    mode_changed = true;
    return read;
  }
  return {};
}

// A shapes_data change raises the sequence.
void FshDevice::report_changes(Sink &sink, Values const &before) {
  Values changed;
  bool shapes = false;
  auto const after = snapshot();
  for(auto const &[entry_index, value] : enumerate(after)) {
    auto const index = static_cast<std::size_t>(entry_index);
    if(!same_value(before[index].second, value.second)) {
      changed.push_back(value);
      shapes = shapes || shapes_id(value.first);
    }
  }
  if(!changed.empty()) {
    if(shapes) {
      ++sequence;
    }
    sink.changed(std::move(changed), sequence);
  }
}

// The setup is written unchecked: an instrument that refuses one keeps its state, and the *CLS clears the queue entry.
Result<void> FshDevice::start_measurement(Sink &sink) {
  bool const nan = mode == "network_analyzer";
  if(nan) {
    if(auto const ok = set_up_nan(sink); !ok.has_value()) {
      return ok;
    }
  } else if(real32) {
    std::ignore = scpi.write("FORM ASC");
    real32 = false;
  }
  // In continuous sweep mode the overall measurement never ends and the *ESR? poll never completes (manual).
  std::ignore = scpi.write("INIT:CONT OFF");
  if(!nan) {
    std::ignore = scpi.write("TRIG:SOUR " + std::string{find_scpi(trigger_sources, settings.trigger_source).value_or(settings.trigger_source)});
  }
  if(auto const sent = scpi.write("*CLS;:INIT;*OPC"); !sent.has_value()) {
    return std::unexpected(lift(sent.error()));
  }
  Pending measurement;
  measurement.start = std::chrono::steady_clock::now();
  measurement.wall_start = std::chrono::system_clock::now();
  measurement.sequence = sequence;
  measurement.center_hz = nan ? nan_settings.center_hz : settings.center_hz;
  measurement.span_hz = nan ? nan_settings.span_hz : settings.span_hz;
  measurement.sweep_time_s = nan ? nan_settings.sweep_time_s : settings.sweep_time_s;
  measurement.nan = nan;
  if(nan) {
    measurement.channel = nan_channel_id(nan_settings.s_parameter); // the S-parameter frame's channel carries no unit
  } else {
    measurement.unit = std::string{unit_label(settings.unit)};
  }
  measurement.provenance = provenance_now();
  // The network analyzer mode carries no trigger parameter; its measurement runs under the source the instrument holds.
  measurement.waiting = !nan && waits_for_trigger(settings.trigger_source);
  auto const sweeps = nan ? nan_settings.sweep_count : settings.sweep_count;
  measurement.estimate_s = static_cast<double>(std::max<std::int64_t>(1, sweeps)) * (measurement.sweep_time_s + sweep_overhead_s);
  measurement.last_report = measurement.start;
  armed = false;
  pending = std::move(measurement);
  awaiting = Await::none;
  reply.reset();
  sink.report(0, "sweep");
  return {};
}

Result<void> FshDevice::fail_acquire(Error error, Sink &sink) {
  if(error.code == Code::cancelled) {
    if(auto const stop = sink.stop_requested(); stop == StopReason::pause || stop == StopReason::idle) {
      return {}; // an abort of a wait for a pause or idle ends the call without an error
    }
  }
  return std::unexpected{std::move(error)};
}

// *ESR? polls the end, the flags open the trace read; the network analyzer adds CAL:STAT? and the second trace.
Result<void> FshDevice::process_reply(Sink &sink) {
  if(!reply.has_value() || !pending.has_value()) {
    return {}; // the callers hand it the reply of a running measurement
  }
  std::string const reply_text = *reply;
  reply.reset();
  auto const kind = std::exchange(awaiting, Await::none);
  Pending &measurement = *pending;
  bool const nan = measurement.nan; // the measurement's mode, not the live copy: a sync during the measurement keeps its frames of the mode that ran
  if(kind == Await::esr) {
    return process_esr_reply(measurement, reply_text);
  }
  if(kind == Await::flags) {
    auto const flags = fsh_flags(reply_text);
    if(!flags.has_value()) {
      pending.reset();
      return std::unexpected(flags.error());
    }
    measurement.flags = *flags;
    if(nan) {
      // CAL:STAT? answers only after the measurement's end.
      if(auto const sent = scpi.write("CAL:STAT?"); !sent.has_value()) {
        return std::unexpected(lift(sent.error()));
      }
      awaiting = Await::cal;
      await_since = std::chrono::steady_clock::now();
      return {};
    }
    if(auto const sent = scpi.write("TRAC:DATA? TRACE1"); !sent.has_value()) {
      return std::unexpected(lift(sent.error()));
    }
    awaiting = Await::trace;
    await_since = std::chrono::steady_clock::now();
    return {};
  }
  if(kind == Await::cal) {
    Values const before = snapshot();
    cal_status = trim(reply_text);
    report_changes(sink, before); // calibration.active follows CAL:STAT? and is shapes_data
    if(auto const sent = scpi.write("TRAC:DATA? TRACE1"); !sent.has_value()) {
      return std::unexpected(lift(sent.error()));
    }
    awaiting = Await::trace;
    await_since = std::chrono::steady_clock::now();
    return {};
  }
  if(kind == Await::phase) { // TRACE2 holds the phases
    return finish_nan_measurement(sink, measurement, reply_text);
  }
  auto levels = parse_fsh_trace(reply_text);
  if(!levels.has_value()) {
    pending.reset();
    return std::unexpected(levels.error());
  }
  if(nan) { // TRACE1 holds the magnitudes; the phases follow
    measurement.magnitudes = std::move(*levels);
    if(auto const sent = scpi.write("TRAC:DATA? TRACE2"); !sent.has_value()) {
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
  if(measurement.span_hz == 0) { // zero span: the axis is time
    frame.x = Axis{.points = Grid{.start = 0, .stop = measurement.sweep_time_s, .count = static_cast<std::uint32_t>(trace_points)}, .unit = "s"};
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

// On an error bit the queue is read; a reply that is no number is an error too.
Result<bool> FshDevice::operation_ended(std::string const &reply_text) {
  unsigned bits = 0;
  auto const text = trim(reply_text);
  if(std::from_chars(text.data(), text.data() + text.size(), bits).ec != std::errc{}) {
    return std::unexpected(device_error("*ESR? answers '" + reply_text + "'"));
  }
  if((bits & error_bits) != 0) {
    auto const queue = scpi.check_errors();
    return std::unexpected(device_error("the FSH reports an error during the measurement (event status " + reply_text + ")" +
                                        (queue.has_value() ? "" : ": " + queue.error().message)));
  }
  return (bits & 1U) != 0;
}

Result<void> FshDevice::process_esr_reply(Pending &measurement, std::string const &reply_text) {
  auto const ended = operation_ended(reply_text);
  if(!ended.has_value()) {
    pending.reset();
    return std::unexpected(ended.error());
  }
  if(*ended) {
    measurement.wall_end = std::chrono::system_clock::now();
    if(auto const sent = scpi.write("STAT:QUES?;:STAT:QUES:POW?"); !sent.has_value()) {
      return std::unexpected(lift(sent.error()));
    }
    awaiting = Await::flags;
    await_since = std::chrono::steady_clock::now();
    return {};
  }
  std::this_thread::sleep_for(options.poll_interval);
  return {};
}
// *ESR? is polled until the FSH has finished it; the trace is not read.
Result<void> FshDevice::step_lost(Sink &sink) {
  auto const reply = scpi.query("*ESR?");
  if(!reply.has_value()) {
    return std::unexpected(lift(reply.error()));
  }
  auto const ended = operation_ended(*reply);
  if(!ended.has_value() || *ended) {
    pending.reset();
    return ended.has_value() ? Result<void>{} : std::unexpected(ended.error());
  }
  report_progress(sink);
  std::this_thread::sleep_for(options.poll_interval);
  return {};
}

// In short slices; a reply still outstanding when the call returns stays awaited.
Result<void> FshDevice::step_measurement(Sink &sink) {
  if(!pending.has_value()) {
    return {}; // the loop starts a measurement when none is pending
  }
  Pending &running = *pending; // no call between the check and the last use resets the pending measurement
  report_progress(sink);
  if(running.lost) {
    return step_lost(sink);
  }
  if(awaiting == Await::none) {
    if(auto const sent = scpi.write("*ESR?"); !sent.has_value()) {
      return std::unexpected(lift(sent.error()));
    }
    awaiting = Await::esr;
    await_since = std::chrono::steady_clock::now();
    reply.reset();
  }
  if(!reply.has_value()) {
    auto const got = scpi.read_reply(slice);
    if(got.has_value()) {
      reply = *got;
    } else if(got.error().status != transport::Status::timeout) {
      return std::unexpected(lift(got.error()));
    } else if(std::chrono::steady_clock::now() - await_since >= options.reply_limit) {
      abandon_reply();
      return std::unexpected(late("reply"));
    }
  }
  // The wait for a signal trigger is bounded only by the user.
  if(!running.waiting && std::chrono::duration<double>(std::chrono::steady_clock::now() - running.start).count() > limit_s()) {
    running.lost = true; // the measurement is not aborted
    awaiting = Await::none;
    reply.reset();
    return std::unexpected(Error{.code = Code::timeout, .message = "fsh: the measurement did not end in time", .id = ""});
  }
  return reply.has_value() ? process_reply(sink) : Result<void>{};
}

void FshDevice::report_progress(Progress &progress) {
  if(!pending.has_value()) {
    return; // the callers report the progress of a running measurement
  }
  auto const now = std::chrono::steady_clock::now();
  if(now - pending->last_report >= progress_interval) {
    pending->last_report = now;
    if(pending->waiting) {
      progress.report(std::numeric_limits<double>::quiet_NaN(), "waiting for trigger");
      return;
    }
    auto const elapsed = std::chrono::duration<double>(now - pending->start).count();
    progress.report(std::min(max_progress_fraction, elapsed / pending->estimate_s), "sweep");
  }
}

// The floor of the options or twice the estimate, whichever is more.
double FshDevice::limit_s() const {
  double const estimate = pending.has_value() ? pending->estimate_s : 0;
  return std::max(std::chrono::duration<double>(options.sweep_limit_floor).count(), 2 * estimate);
}

} // namespace rfbench::plugins::fsh
