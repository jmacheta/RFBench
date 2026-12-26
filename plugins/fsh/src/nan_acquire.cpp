#include "fsh_internal.hpp"
#include "rfbench/transport/contract.hpp"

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

// The trace answers more than this when the tracking generator does not track.
constexpr double nan_sentinel = 1e37;
constexpr float deg_to_rad = std::numbers::pi_v<float> / 180.0F;

/**
 * Both from one fill of the register: a short TRACE2 drops the magnitudes too. One 5 s limit for the pair; nullopt when a stop
 * ended the pass.
 */
std::optional<Result<std::pair<std::string, std::string>>> FshDevice::ask_nan_trace_pair(Sink &sink) {
  auto const start = std::chrono::steady_clock::now();
  std::optional<std::string> magnitudes;
  for(;;) {
    if(auto const stop = continuous_stop(sink); stop.has_value()) {
      if(!stop->has_value()) {
        return std::unexpected(stop->error());
      }
      return std::nullopt; // the call ends with Ok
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
    // The register was cleared after the magnitudes were read: both are asked again.
    magnitudes.reset();
    if(std::chrono::steady_clock::now() - start >= options.reply_limit) {
      return std::unexpected(late("trace"));
    }
    std::this_thread::sleep_for(options.poll_interval);
  }
}

// Written unchecked.
Result<void> FshDevice::set_up_nan(Sink &sink) {
  std::ignore = scpi.write("FORM ASC");
  real32 = false;
  if(auto const ok = ensure_tg_auto(sink); !ok.has_value()) {
    return ok;
  }
  std::ignore = scpi.write("MEAS:FORM MPH");
  return {};
}

// The Result ends the call; nullopt when the watch goes on.
std::optional<Result<void>> FshDevice::read_nan_frame(Sink &sink) {
  auto traces = ask_nan_trace_pair(sink);
  if(!traces.has_value()) {
    return Result<void>{};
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
 * SOUR:TG:AUTO ON re-derives the window, so the one read before goes back after it. A span of 0 is what the front panel's auto off
 * leaves, and is not restored.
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
  // The settings copy can be stale or hold the span-0 window the front panel's auto off leaves.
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
  auto const restore = *stop_hz > *start_hz;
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

// One complex channel from 631 magnitudes in dB and 631 phases in degrees.
Result<Frame> FshDevice::nan_frame_of(NanTrace const &taken, std::vector<float> magnitudes, std::vector<float> phases, WallTime start, WallTime end) {
  RFBENCH_ASSERT(magnitudes.size() == phases.size() && start <= end);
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
