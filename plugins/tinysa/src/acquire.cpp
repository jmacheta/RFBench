#include "rfbench/transport/contract.hpp"
#include "tinysa_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

namespace {

constexpr std::chrono::milliseconds running_interval{100}; // between two frames of one scan
constexpr double busy_report_s = 2.0;                      // an estimate above this announces busy before the scan
constexpr double busy_growth = 1.5;                        // a scan past its announced end grows the wait by 50 %
constexpr double estimate_factor = 1.2;                    // the scan's duration plus 20 %
constexpr double estimate_margin_s = 0.5;                  // added to the device's sweeptime

std::chrono::steady_clock::duration seconds_duration(double seconds) {
  return std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds));
}

constexpr float level_divisor = 32.0F;
constexpr float level_offset_dbm = 174.0F;

// A point is an `x` and a little-endian uint16, value / 32 - 174 dBm.
std::vector<float> levels_in(std::string_view block, std::int64_t points) RFBENCH_PRE(points > 0) {
  auto const count = std::min(static_cast<std::size_t>(points), block.size() / 3);
  std::vector<float> levels;
  levels.reserve(static_cast<std::size_t>(points));
  for(auto const group : iota(std::size_t{0}, count)) {
    auto const offset = group * 3;
    auto const value = static_cast<unsigned>(static_cast<unsigned char>(block[offset + 1])) |
                       (static_cast<unsigned>(static_cast<unsigned char>(block[offset + 2])) << 8U);
    levels.push_back((static_cast<float>(value) / level_divisor) - level_offset_dbm);
  }
  return levels;
}

} // namespace

// The block is located by its length, the `{` exactly points * 3 + 1 bytes before the last `}`: the flush of an aborted scan can
// precede it.
Result<std::vector<float>> parse_scanraw(std::string_view output, std::int64_t points) {
  auto const block = (static_cast<std::size_t>(points) * 3) + 1;
  auto const close = output.rfind('}');
  if(close == std::string_view::npos || close < block) {
    return std::unexpected(device_error("the scanraw output has no { ... } block"));
  }
  auto const open = close - block;
  if(output[open] != '{') {
    return std::unexpected(device_error("the scanraw output has no { ... } block"));
  }
  return levels_in(output.substr(open + 1), points);
}

void TinySaDevice::set_busy(Progress &progress, SteadyTime until) {
  busy_announced = true;
  progress.busy_until(until, "scanning");
}

void TinySaDevice::clear_busy(Progress &progress) {
  if(busy_announced) {
    busy_announced = false;
    progress.not_busy();
  }
}

// A trigger scan waits, the others grow the wait by 50 % each time.
void TinySaDevice::extend_overdue_scan(SteadyTime now, Progress &progress) {
  if(!scan.zero_span_trigger) {
    scan.wait_s *= busy_growth;
    scan.announced_end = now + seconds_duration(scan.wait_s);
    set_busy(progress, scan.announced_end);
  } else if(!scan.waiting_trigger) {
    scan.waiting_trigger = true;
    busy_announced = true;
    progress.busy_until(std::chrono::steady_clock::time_point::max(), "waiting for trigger");
  }
}

Result<bool> TinySaDevice::read_scan(Progress &progress, Sink *sink) {
  auto shown = std::chrono::steady_clock::now();
  for(;;) {
    auto const stop = progress.stop_requested();
    if(stop == StopReason::close || stop == StopReason::cancel) {
      return std::unexpected(Error{.code = Code::cancelled, .message = "tinysa: the scan read was ended", .id = ""}); // the scan stays pending
    }
    if(stop == StopReason::pause || stop == StopReason::idle) {
      return false; // the scan stays pending with its remembered end
    }
    auto const now = std::chrono::steady_clock::now();
    if(!scan.waiting_trigger && now >= scan.give_up) {
      scan.active = false; // the next command or acquire starts afresh; output that still comes is skipped by its echo
      clear_busy(progress);
      return std::unexpected(Error{.code = Code::timeout, .message = "tinysa: the scan output did not arrive in time", .id = ""});
    }
    if(now >= scan.announced_end) {
      extend_overdue_scan(now, progress);
    }
    auto const got = stream->read_until(prompt, slice);
    if(!got.has_value()) {
      if(got.error().status != transport::Status::timeout) {
        return std::unexpected(to_device_error(got.error()));
      }
      if(sink == nullptr && scan.waiting_trigger) {
        return false; // a command does not wait for a trigger
      }
      if(sink != nullptr && now - shown >= running_interval) {
        shown = now;
        show_running_scan(*sink);
      }
      continue;
    }
    std::string_view chunk = *got;
    if(!after_echo(chunk, scan.command).has_value()) {
      continue; // the late reply of an earlier command, ahead of the scan's
    }
    if(chunk.ends_with(prompt)) {
      chunk.remove_suffix(prompt.size());
    }
    scan.raw += chunk; // the prompt arrives after the whole block: the parse sees it complete
    return parse_scan(progress);
  }
}

Result<bool> TinySaDevice::parse_scan(Progress &progress) {
  auto levels = parse_scanraw(scan.raw, scan.points);
  if(!levels.has_value()) {
    scan.active = false; // the prompt arrived, the device answers again
    clear_busy(progress);
    return std::unexpected(levels.error());
  }
  scan.levels = std::move(*levels);
  return true;
}

// The device prints each point as it measures it.
void TinySaDevice::show_running_scan(Sink &sink) {
  auto const read = stream->waiting();
  auto const echo = read.find(scan.command);
  auto const open = echo == std::string_view::npos ? echo : read.find('{', echo);
  if(open == std::string_view::npos) {
    return;
  }
  Scan running = scan;
  running.levels = levels_in(read.substr(open + 1), scan.points);
  auto const swept = static_cast<std::uint32_t>(running.levels.size());
  if(swept == 0 || swept == scan.shown) {
    return;
  }
  scan.shown = swept;
  running.levels.resize(static_cast<std::size_t>(scan.points), std::numeric_limits<float>::quiet_NaN());
  Frame frame = build_frame(running);
  frame.complete = false;
  frame.swept = swept;
  sink.frame(std::move(frame));
}

Result<std::optional<Frame>> TinySaDevice::finish_scan(Progress &progress) {
  if(!scan.active) {
    return std::nullopt;
  }
  bool printed = false;
  if(!scan.waiting_trigger) {
    set_busy(progress, scan.announced_end); // read, write and run announce the remembered end of the pending scan
    auto const done = read_scan(progress, nullptr);
    if(!done.has_value()) {
      return std::unexpected(done.error());
    }
    if(!*done && !scan.waiting_trigger) {
      // The device may still be deaf: a command sent now would desync the stream.
      return std::unexpected(Error{.code = Code::cancelled, .message = "tinysa: the wait for the pending scan was ended", .id = ""});
    }
    printed = *done;
  }
  if(!printed) {
    // The scan waits for its trigger, so a command discards it. The flushed `{}` may ride the next reply, which the firmware
    // answers seconds later.
    scan.active = false;
    clear_busy(progress);
    slow_reply = true;
    return std::nullopt;
  }
  scan.active = false;
  if(scan.levels.empty()) {
    clear_busy(progress); // busy must not linger over an error
    return std::unexpected(device_error("the scan printed no points"));
  }
  record_duration(scan);
  Frame frame = build_frame(scan);
  clear_busy(progress);
  return frame;
}

Result<void> TinySaDevice::keep_pending_scan(Progress &progress) {
  auto kept = finish_scan(progress);
  if(!kept.has_value()) {
    return std::unexpected(kept.error());
  }
  if(kept->has_value()) { // no scan was running: a frame kept before stays
    pending_frame = std::move(*kept);
  }
  return Result<void>{};
}

Result<void> TinySaDevice::start_scan(Progress &progress) {
  auto const estimate = estimate_s();
  scan = Scan{};
  scan.sequence = settings_sequence;
  scan.start_hz = start_hz;
  scan.stop_hz = stop_hz;
  scan.sweep_time_s = sweep_time_s;
  scan.points = points;
  scan.zero_span_trigger =
      start_hz == stop_hz && trigger_mode.has_value() && (*trigger_mode == "normal" || *trigger_mode == "single"); // the device waits for the trigger
  scan.provenance = provenance_now();
  scan.scan_start = std::chrono::steady_clock::now();
  scan.wall_start = std::chrono::system_clock::now();
  scan.wait_s = std::max(estimate, busy_report_s);
  scan.announced_end = scan.scan_start + seconds_duration(scan.wait_s);
  scan.give_up = scan.scan_start + std::max(options.scan_limit, seconds_duration(estimate * scan_limit_factor));
  if(estimate > busy_report_s) { // the device will be deaf for a known long time
    set_busy(progress, scan.scan_start + seconds_duration(estimate));
  }
  // Only the three-argument form: every other option starts an endless binary stream.
  scan.command = "scanraw " + format_hz(scan.start_hz) + " " + format_hz(scan.stop_hz) + " " + std::to_string(scan.points);
  auto const written = stream->write(scan.command + "\r");
  if(!written.has_value()) {
    scan = Scan{};
    return std::unexpected(to_device_error(written.error()));
  }
  scan.active = true;
  return Result<void>{};
}

void TinySaDevice::record_duration(Scan const &finished) {
  if(finished.zero_span_trigger) {
    return; // mostly the wait for the trigger
  }
  auto const elapsed = std::chrono::steady_clock::now() - finished.scan_start;
  timed_scan = TimedScan{.sequence = finished.sequence, .seconds = std::chrono::duration<double>(elapsed).count()};
}

double TinySaDevice::estimate_s() const {
  if(timed_scan.has_value() && timed_scan->sequence == settings_sequence && timed_scan->seconds > 0) {
    return timed_scan->seconds * estimate_factor; // the last scan with the same settings sequence, plus 20 %
  }
  return (sweep_time_s * estimate_factor) + estimate_margin_s; // the device raises it to what the window and RBW need
}

Frame TinySaDevice::build_frame(Scan const &finished) {
  Frame frame;
  frame.stream = "spectrum";
  frame.settings_sequence = finished.sequence;
  frame.time_start = finished.wall_start;
  frame.time = std::chrono::system_clock::now();
  auto const count = static_cast<std::uint32_t>(finished.levels.size());
  if(finished.start_hz == finished.stop_hz) { // zero span: the axis is time from 0 to the sweep time
    frame.x = Axis{.points = Grid{.start = 0, .stop = finished.sweep_time_s, .count = count}, .unit = "s"};
  } else {
    frame.x = Axis{.points = Grid{.start = finished.start_hz, .stop = finished.stop_hz, .count = count}, .unit = "Hz"};
  }
  frame.channels.push_back(Channel{.id = Id{"trace[1]"}, .unit = "dBm", .data = finished.levels});
  frame.provenance = finished.provenance;
  frame.complete = finished.levels.size() == static_cast<std::size_t>(finished.points);
  return frame;
}

// False when a stop ended the wait and the scan stays pending.
Result<bool> TinySaDevice::finish_running_scan(Sink &sink) {
  auto const done = read_scan(sink, &sink);
  if(!done.has_value()) {
    return std::unexpected(done.error());
  }
  if(!*done) {
    return false; // pause or idle; the stop check at the top of acquire ends the call
  }
  scan.active = false;
  if(scan.levels.empty()) {
    clear_busy(sink); // busy must not linger
    return std::unexpected(device_error("the scan printed no points"));
  }
  record_duration(scan);
  Frame frame = build_frame(scan);
  sink.frame(std::move(frame));
  if(busy_announced) { // not_busy, unless the next scan announces itself at once
    bool const will_scan = continuous || armed;
    if(!will_scan || estimate_s() <= busy_report_s) {
      clear_busy(sink);
    }
  }
  return true;
}

Result<void> TinySaDevice::poll_stopped_values(Sink &sink) {
  if(std::chrono::steady_clock::now() < last_vbat + options.vbat_every) {
    return Result<void>{};
  }
  auto const body = ask("vbat", sink);
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  last_vbat = std::chrono::steady_clock::now();
  Values changed;
  if(auto const volts = parse_with_unit(value_line(*body)); volts.has_value() && *volts != battery_v) {
    battery_v = *volts;
    changed.emplace_back(Id{"battery"}, Value{battery_v});
  }
  if(!in_generator_mode()) { // the generator mode has none
    auto const trace = ask("trace", sink);
    if(!trace.has_value()) {
      return std::unexpected(trace.error());
    }
    if(auto const parsed = parse_trace(first_line(*trace)); parsed.has_value()) { // trace 1's line, the first
      double const new_range = (*parsed)[1] * display_divisions;
      if((*parsed)[0] != ref_level_dbm || new_range != scale_db_per_div * display_divisions) {
        ref_level_dbm = (*parsed)[0];
        scale_db_per_div = (*parsed)[1];
        changed.emplace_back(Id{"ref_level"}, Value{ref_level_dbm});
        changed.emplace_back(Id{"display.range"}, Value{new_range});
      }
    }
  }
  if(!changed.empty()) {
    sink.changed(std::move(changed), settings_sequence);
  }
  return Result<void>{};
}

// The device cannot scan in another mode and prints none to read, so the mode is sent once after open. True when it was.
Result<bool> TinySaDevice::ensure_low_input(Progress &progress) {
  if(mode.has_value() && *mode == "analyzer") {
    return false;
  }
  auto const body = ask("mode low input", progress);
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  if(auto const window = confirm_window(progress); !window.has_value()) {
    return std::unexpected(window.error()); // the mode stays unset: the next acquisition sends it again
  }
  mode = "analyzer";
  return true;
}

// `mode low input` resets the RBW, the attenuation and the sweep time of a device that was in the generator mode.
Result<void> TinySaDevice::refresh_after_mode(Sink &sink) {
  double const rbw_before = rbw_hz;
  double const attenuation_before = attenuation_db;
  double const sweep_time_before = sweep_time_s;
  auto const refreshed = refresh_rbw(sink).and_then([&] { return refresh_attenuation(sink); }).and_then([&] { return refresh_sweep_time(sink); });
  if(!refreshed.has_value()) {
    mode.reset(); // the next acquisition sends the mode and reads them again
    return refreshed;
  }
  bool const window_moved = std::exchange(window_replaced, false);
  Values changed;
  if(rbw_hz != rbw_before) {
    rbw_auto.reset();
    changed.emplace_back(Id{"rbw"}, Value{rbw_hz});
  }
  if(attenuation_db != attenuation_before) {
    attenuation_auto.reset();
    changed.emplace_back(Id{"attenuation"}, Value{attenuation_db});
  }
  if(sweep_time_s != sweep_time_before) {
    changed.emplace_back(Id{"sweep_time"}, Value{sweep_time_s});
  }
  if(window_moved) {
    for(char const *const id : {"sweep.start", "sweep.stop", "sweep.center", "sweep.span"}) {
      changed.emplace_back(Id{id}, value_of(id));
    }
  }
  if(!changed.empty()) {
    ++settings_sequence;
  }
  changed.emplace_back(Id{"mode"}, value_of("mode"));
  sink.changed(std::move(changed), settings_sequence);
  return Result<void>{};
}

Result<void> TinySaDevice::start_next_scan(Sink &sink) {
  auto const low = ensure_low_input(sink);
  if(!low.has_value()) {
    return std::unexpected(low.error());
  }
  if(*low) {
    if(auto const refreshed = refresh_after_mode(sink); !refreshed.has_value()) {
      return refreshed;
    }
  }
  return start_scan(sink);
}

Result<void> TinySaDevice::acquire(Sink &sink) {
  for(;;) {
    auto const stop = sink.stop_requested();
    if(stop == StopReason::close) {
      return std::unexpected(Error{.code = Code::cancelled, .message = "tinysa: acquire was ended by close", .id = ""}); // the scan keeps running
    }
    if(stop != StopReason::none) {
      if(!scan.active && busy_announced) {
        clear_busy(sink); // busy must not linger
      }
      return Result<void>{}; // pause and idle: a running scan stays pending with its remembered end
    }
    if(pending_frame.has_value()) {
      Frame frame = std::move(*pending_frame);
      pending_frame.reset();
      sink.frame(std::move(frame)); // the finished pending scan comes before a new one
      continue;
    }
    if(scan.active) {
      auto const finished = finish_running_scan(sink);
      if(!finished.has_value()) {
        return std::unexpected(finished.error());
      }
      continue;
    }
    if(armed && !in_generator_mode()) {
      armed = false; // one scan for the single_sweep action
    } else if(!continuous || in_generator_mode()) {
      if(auto const polled = poll_stopped_values(sink); !polled.has_value()) {
        return std::unexpected(polled.error());
      }
      return Result<void>{};
    }
    if(auto const started = start_next_scan(sink); !started.has_value()) {
      return std::unexpected(started.error());
    }
  }
}

} // namespace rfbench::plugins::tinysa
