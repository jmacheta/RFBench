// What the network analyzer mode's acquire does differently: the tracking generator, the two traces and their frame.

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

// The network analyzer's TRACE2 completes the magnitudes into the frame.
Result<void> FshDevice::finish_nan_measurement(Sink &sink, Pending &measurement, std::string const &reply_text) {
  auto phases = parse_fsh_trace(reply_text);
  if(!phases.has_value()) {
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
  if(!frame.has_value()) {
    return std::unexpected(frame.error());
  }
  sink.frame(std::move(*frame));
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
  for(;;) {
    if(auto const stop = continuous_stop(sink); stop.has_value()) {
      if(!stop->has_value()) {
        return std::unexpected(stop->error());
      }
      return std::nullopt; // the stop ended the pass; the call ends with Ok
    }
    if(!magnitudes.has_value()) {
      auto reply = scpi.query("TRAC:DATA? TRACE1");
      if(!reply.has_value()) {
        return std::unexpected(lift(reply.error()));
      }
      if(nan_trace_complete(*reply)) {
        magnitudes = std::move(*reply);
      } else if(std::chrono::steady_clock::now() - start >= options.reply_limit) {
        return std::unexpected(late("trace"));
      } else {
        std::this_thread::sleep_for(options.poll_interval);
        continue;
      }
    }
    auto reply = scpi.query("TRAC:DATA? TRACE2");
    if(!reply.has_value()) {
      return std::unexpected(lift(reply.error()));
    }
    if(nan_trace_complete(*reply)) {
      return std::pair<std::string, std::string>{std::move(*magnitudes), std::move(*reply)};
    }
    // The register was cleared after the magnitudes were read: the pair must come from one fill, so both are asked
    // again.
    magnitudes.reset();
    if(std::chrono::steady_clock::now() - start >= options.reply_limit) {
      return std::unexpected(late("trace"));
    }
    std::this_thread::sleep_for(options.poll_interval);
  }
}

// The setup both network analyzer flows need, written unchecked.
Result<void> FshDevice::set_up_nan(Sink &sink) {
  std::ignore = scpi.write("FORM ASC");
  real32 = false; // the flag mirrors the format last sent
  if(auto const ok = ensure_tg_auto(sink); !ok.has_value()) {
    return ok;
  }
  std::ignore = scpi.write("MEAS:FORM MPH");
  return {};
}

// One pass of the continuous watch: the frame of the newest two traces. The Result ends the call as it carries; nullopt
// when the watch goes on.
std::optional<Result<void>> FshDevice::read_nan_frame(Sink &sink) {
  auto traces = ask_nan_trace_pair(sink);
  if(!traces.has_value()) {
    return Result<void>{}; // the stop ended the pass
  }
  if(!traces->has_value()) {
    return fail_acquire(traces->error(), sink);
  }
  auto mag = parse_fsh_trace(traces->value().first);
  if(!mag.has_value()) {
    return fail_acquire(mag.error(), sink);
  }
  auto phase = parse_fsh_trace(traces->value().second);
  if(!phase.has_value()) {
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
  if(!frame.has_value()) {
    return fail_acquire(frame.error(), sink);
  }
  sink.frame(std::move(*frame));
  return std::nullopt;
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
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const tracks = trim(*reply);
  if(tracks == "1") {
    return {}; // the generator tracks; the write would move the window
  }
  if(tracks != "0") {
    return std::unexpected(device_error("SOUR:TG:AUTO? answered '" + std::string{tracks} + "', not 0 or 1"));
  }
  // The window comes from the instrument, not from the settings copy: the copy can be stale or hold the span-0 window
  // the front panel's auto off leaves.
  auto const start_reply = ask("FREQ:STAR?");
  if(!start_reply.has_value()) {
    return std::unexpected(start_reply.error());
  }
  auto const stop_reply = ask("FREQ:STOP?");
  if(!stop_reply.has_value()) {
    return std::unexpected(stop_reply.error());
  }
  auto const start_hz = parse_number(*start_reply);
  auto const stop_hz = parse_number(*stop_reply);
  if(!start_hz.has_value() || !stop_hz.has_value()) {
    return std::unexpected(device_error("the window answers '" + *start_reply + "' and '" + *stop_reply + "', not numbers"));
  }
  auto const restore = *stop_hz > *start_hz; // a span of 0 restores nothing
  Values const before = snapshot();
  std::ignore = scpi.write("SOUR:TG:AUTO ON");
  if(restore) {
    std::ignore = scpi.write("FREQ:STAR " + std::format("{:.0f}", *start_hz));
    std::ignore = scpi.write("FREQ:STOP " + std::format("{:.0f}", *stop_hz));
  }
  if(auto const ok = read_nan_settings(); !ok.has_value()) {
    return ok;
  }
  report_changes(sink, before);
  if(restore) {
    auto const center_hz = (*start_hz + *stop_hz) / 2;
    auto const span_hz = *stop_hz - *start_hz;
    if(!matches(Value{center_hz}, Value{nan_settings.center_hz}) || !matches(Value{span_hz}, Value{nan_settings.span_hz})) {
      return std::unexpected(
          device_error("the FSH did not hold the window back after the tracking generator's auto write: " + std::to_string(center_hz) +
                       " Hz center and " + std::to_string(span_hz) + " Hz span asked, " + std::to_string(nan_settings.center_hz) + " Hz center and " +
                       std::to_string(nan_settings.span_hz) + " Hz span held"));
    }
  }
  return {};
}

// The frame of the network analyzer flow: the 631 magnitudes in dB and the 631 phases in degrees as one complex channel
// of the stream `s_parameters`, the window at the start, and the flags and provenance the read ran under.
Result<Frame> FshDevice::nan_frame_of(NanTrace const &taken, std::vector<float> magnitudes, std::vector<float> phases, WallTime start, WallTime end) {
  std::vector<std::complex<float>> data;
  data.reserve(magnitudes.size());
  for(std::size_t index = 0; index < magnitudes.size(); ++index) {
    if(std::abs(magnitudes[index]) > nan_sentinel) {
      return std::unexpected(device_error("TRACE1 holds '" + std::to_string(magnitudes[index]) + "', the no-value sentinel"));
    }
    if(std::abs(phases[index]) > nan_sentinel) {
      return std::unexpected(device_error("TRACE2 holds '" + std::to_string(phases[index]) + "', the no-value sentinel"));
    }
    data.push_back(std::polar<float>(std::pow(10.0F, magnitudes[index] / 20.0F), phases[index] * deg_to_rad)); // the complex linear S-parameter
  }
  Frame frame;
  frame.stream = "s_parameters";
  frame.settings_sequence = taken.sequence;
  frame.time_start = start;
  frame.time = end;
  if(taken.span_hz == 0) { // zero span: the axis is time
    frame.x = Axis{.points = Grid{.start = 0, .stop = taken.sweep_time_s, .count = static_cast<std::uint32_t>(trace_points)}, .unit = "s"};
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
