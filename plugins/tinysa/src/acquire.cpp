// The scan and acquire loop of the tinySA plugin (doc/plugins/tinysa.md §2b, §4.5): the scanraw command, the deaf
// read in slices with its busy states, the scan left pending by a stop, and the frames the scans build.

#include "tinysa_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

namespace {

constexpr auto vbat_every = std::chrono::seconds(10); // the battery poll while stopped (§2b)
constexpr double busy_report_s = 2.0;                // an estimate above this announces busy before the scan (§2b)
constexpr double busy_growth = 1.5;                  // a scan past its announced end grows the wait by 50 % (§2b)
constexpr double estimate_factor = 1.2;              // the estimate is the scan's duration plus 20 % (§2b)
constexpr double estimate_margin_s = 0.5;            // the estimate adds this to the device's sweeptime (§2b)
constexpr float level_divisor = 32.0F;               // a scanraw level is the uint16 divided by this (§2b)
constexpr float level_offset_dbm = 174.0F;           // and this subtracted to get dBm (§2b)

// A duration in seconds as the steady clock's duration.
std::chrono::steady_clock::duration seconds_duration(double seconds) {
  return std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds));
}

// The levels of a scanraw reply (§2b): the groups between the first `{` and the last `}`, three bytes each — the
// `x` byte skipped and a uint16 little endian whose value / 32 − 174 is the level in dBm.
Result<std::vector<float>> parse_scanraw(std::string_view output, std::int64_t points) {
  const auto open = output.find('{');
  const auto close = output.rfind('}');
  if (open == std::string_view::npos || close == std::string_view::npos || close < open) {
    return std::unexpected(device_error("the scanraw output has no { ... } block"));
  }
  const auto body = output.substr(open + 1, close - open - 1);
  if (body.size() != static_cast<std::size_t>(points) * 3) {
    return std::unexpected(device_error("the scanraw output holds " + std::to_string(body.size() / 3) +
                                        " groups of three bytes, not " + std::to_string(points)));
  }
  std::vector<float> levels;
  levels.reserve(static_cast<std::size_t>(points));
  for (auto const group : iota(std::size_t{0}, body.size() / 3)) {
    const auto offset = group * 3;
    const auto value = static_cast<unsigned>(static_cast<unsigned char>(body[offset + 1])) |
                       (static_cast<unsigned>(static_cast<unsigned char>(body[offset + 2])) << 8U);
    levels.push_back((static_cast<float>(value) / level_divisor) - level_offset_dbm);
  }
  return levels;
}

} // namespace

void TinySaDevice::set_busy(Progress &progress, SteadyTime until) {
  busy_announced = true;
  progress.busy_until(until, "scanning");
}

void TinySaDevice::clear_busy(Progress &progress) {
  if (busy_announced) {
    busy_announced = false;
    progress.not_busy();
  }
}

Result<bool> TinySaDevice::read_scan(Progress &progress) {
  for (;;) {
    auto const stop = progress.stop_requested();
    if (stop == StopReason::close || stop == StopReason::cancel) {
      return std::unexpected(
          Error{.code = Code::cancelled, .message = "tinysa: the scan read was ended", .id = ""}); // the scan stays pending (§4.5)
    }
    if (stop == StopReason::pause || stop == StopReason::idle) {
      return false; // the scan stays pending with its remembered end (§2b)
    }
    auto const now = std::chrono::steady_clock::now();
    if (now >= scan.scan_start + scan_wait) {
      return std::unexpected(Error{.code = Code::timeout, .message = "tinysa: the scan output did not arrive within 10 min", .id = ""});
    }
    if (now >= scan.announced_end) { // past the announced end: announce busy_growth times the wait, again each time (§2b)
      scan.wait_s *= busy_growth;
      scan.announced_end = now + seconds_duration(scan.wait_s);
      set_busy(progress, scan.announced_end);
    }
    auto const got = stream->read_until(prompt, slice);
    if (got.has_value()) {
      std::string_view chunk = *got;
      if (chunk.ends_with(prompt)) {
        chunk.remove_suffix(prompt.size());
      }
      scan.raw += chunk; // the prompt arrives after the whole block: the parse sees it complete (§2b)
      auto const levels = parse_scanraw(scan.raw, scan.points);
      if (!levels.has_value()) {
        scan.active = false; // the prompt arrived, the device answers again (§4.5)
        clear_busy(progress);
        return std::unexpected(levels.error());
      }
      scan.levels = *levels;
      return true;
    }
    if (got.error().status == transport::Status::timeout) {
      continue;
    }
    return std::unexpected(to_device_error(got.error()));
  }
}

Result<std::optional<Frame>> TinySaDevice::finish_scan(Progress &progress) {
  if (!scan.active) {
    return std::nullopt;
  }
  set_busy(progress, scan.announced_end); // read, write and run announce the remembered end of the pending scan (§2b)
  auto const done = read_scan(progress);
  if (!done.has_value()) {
    return std::unexpected(done.error());
  }
  if (!*done) {
    // A stop ended the wait and the scan stays pending (§2b): the device may still be deaf, so the calling read, write or
    // run ends too instead of sending commands whose answers would desync the stream (§4.1).
    return std::unexpected(Error{.code = Code::cancelled, .message = "tinysa: the wait for the pending scan was ended", .id = ""});
  }
  scan.active = false;
  if (scan.levels.empty()) {
    clear_busy(progress); // the prompt arrived, the device answers again: busy must not linger over an error (§4.5)
    return std::unexpected(device_error("the scan printed no points"));
  }
  record_duration(scan);
  Frame frame = build_frame(scan);
  clear_busy(progress); // the device answers commands again (§4.5)
  return frame;
}

Result<void> TinySaDevice::start_scan(Progress &progress) {
  auto const estimate = estimate_s();
  scan = Scan{};
  scan.sequence = settings_sequence;
  scan.start_hz = start_hz;
  scan.stop_hz = stop_hz;
  scan.sweep_time_s = sweep_time_s;
  scan.points = points;
  scan.provenance = provenance_now();
  scan.scan_start = std::chrono::steady_clock::now();
  scan.wall_start = std::chrono::system_clock::now();
  scan.wait_s = std::max(estimate, busy_report_s);
  scan.announced_end = scan.scan_start + seconds_duration(scan.wait_s);
  if (estimate > busy_report_s) { // the device will be deaf for a known long time (§2b)
    set_busy(progress, scan.scan_start + seconds_duration(estimate));
  }
  // Only the three-argument form: every other option starts an endless binary stream (§2b, never send).
  const auto command = "scanraw " + format_hz(scan.start_hz) + " " + format_hz(scan.stop_hz) + " " + std::to_string(scan.points);
  auto const written = stream->write(command + "\r");
  if (!written.has_value()) {
    scan = Scan{};
    return std::unexpected(to_device_error(written.error()));
  }
  scan.active = true;
  return Result<void>{};
}

void TinySaDevice::record_duration(Scan const &finished) {
  auto const elapsed = std::chrono::steady_clock::now() - finished.scan_start;
  timed_scan = TimedScan{.sequence = finished.sequence, .seconds = std::chrono::duration<double>(elapsed).count()};
}

double TinySaDevice::estimate_s() const {
  if (timed_scan.has_value() && timed_scan->sequence == settings_sequence && timed_scan->seconds > 0) {
    return timed_scan->seconds * estimate_factor; // the last scan with the same settings sequence, plus 20 % (§2b)
  }
  return (sweep_time_s * estimate_factor) + estimate_margin_s; // the device's sweeptime, which it raises to what the window and RBW need (§2b)
}

Frame TinySaDevice::build_frame(Scan const &finished) {
  Frame frame;
  frame.stream = "spectrum";
  frame.settings_sequence = finished.sequence;
  frame.time_start = finished.wall_start;
  frame.time = std::chrono::system_clock::now();
  const auto count = static_cast<std::uint32_t>(finished.levels.size());
  if (finished.start_hz == finished.stop_hz) { // zero span: the axis is time from 0 to the sweep time (§2b)
    frame.x = Axis{.points = Grid{.start = 0, .stop = finished.sweep_time_s, .count = count}, .unit = "s"};
  } else {
    frame.x = Axis{.points = Grid{.start = finished.start_hz, .stop = finished.stop_hz, .count = count}, .unit = "Hz"};
  }
  frame.channels.push_back(Channel{.id = Id{"trace[1]"}, .unit = "dBm", .data = finished.levels});
  frame.provenance = finished.provenance;
  frame.complete = finished.levels.size() == static_cast<std::size_t>(finished.points);
  return frame;
}

// Reads the running scan's output and delivers its frame; false when a stop ended the wait and the scan stays pending (§2b, §4.5).
Result<bool> TinySaDevice::finish_running_scan(Sink &sink) {
  auto const done = read_scan(sink);
  if (!done.has_value()) {
    return std::unexpected(done.error());
  }
  if (!*done) {
    return false; // pause or idle; the stop check at the top of acquire ends the call
  }
  scan.active = false;
  if (scan.levels.empty()) {
    clear_busy(sink); // the prompt arrived: the device answers again, busy must not linger (§4.5)
    return std::unexpected(device_error("the scan printed no points"));
  }
  record_duration(scan);
  Frame frame = build_frame(scan);
  sink.frame(std::move(frame));
  if (busy_announced) { // not_busy, unless the next scan announces itself at once (§2b)
    bool const will_scan = continuous || armed;
    if (!will_scan || estimate_s() <= busy_report_s) {
      clear_busy(sink);
    }
  }
  return true;
}

// The battery and display poll of a stopped acquire, when due; the values that differ are reported with changed (§2b).
Result<void> TinySaDevice::poll_stopped_values(Sink &sink) {
  if (std::chrono::steady_clock::now() < last_vbat + vbat_every) {
    return Result<void>{};
  }
  auto const body = ask("vbat", sink);
  if (!body.has_value()) {
    return std::unexpected(body.error());
  }
  last_vbat = std::chrono::steady_clock::now();
  Values changed;
  if (auto const volts = parse_with_unit(value_line(*body)); volts.has_value() && *volts != battery_v) {
    battery_v = *volts;
    changed.emplace_back(Id{"battery"}, Value{battery_v});
  }
  auto const trace = ask("trace", sink); // the display values ride the same poll (§2b)
  if (!trace.has_value()) {
    return std::unexpected(trace.error());
  }
  if (auto const parsed = parse_trace(value_line(*trace)); parsed.has_value()) {
    double const new_range = (*parsed)[1] * display_divisions;
    if ((*parsed)[0] != ref_level_dbm || new_range != scale_db_per_div * display_divisions) {
      ref_level_dbm = (*parsed)[0];
      scale_db_per_div = (*parsed)[1];
      changed.emplace_back(Id{"ref_level"}, Value{ref_level_dbm});
      changed.emplace_back(Id{"display.range"}, Value{new_range});
    }
  }
  if (!changed.empty()) {
    sink.changed(std::move(changed), settings_sequence);
  }
  return Result<void>{};
}

// The mode the acquisition needs: the device cannot scan in another mode and prints no mode to read (§2b), so the
// plugin sends `mode low input` when it does not know the device is in it — once after open, and after a mode write
// left it in the generator mode.
Result<void> TinySaDevice::ensure_low_input(Progress &progress) {
  if (mode.has_value() && *mode == "analyzer") {
    return Result<void>{};
  }
  auto const body = ask("mode low input", progress);
  if (!body.has_value()) {
    return std::unexpected(body.error());
  }
  mode = "analyzer";
  return Result<void>{};
}

Result<void> TinySaDevice::acquire(Sink &sink) {
  for (;;) {
    auto const stop = sink.stop_requested();
    if (stop == StopReason::close) {
      return std::unexpected(
          Error{.code = Code::cancelled, .message = "tinysa: acquire was ended by close", .id = ""}); // the scan keeps running (§4.5)
    }
    if (stop != StopReason::none) {
      if (!scan.active && busy_announced) {
        clear_busy(sink); // returning responsive: busy must not linger (§4.5)
      }
      return Result<void>{}; // pause and idle: a running scan stays pending with its remembered end (§2b)
    }
    if (pending_frame.has_value()) {
      Frame frame = std::move(*pending_frame);
      pending_frame.reset();
      sink.frame(std::move(frame)); // the finished pending scan comes before a new one (§2b)
      continue;
    }
    if (scan.active) {
      auto const finished = finish_running_scan(sink);
      if (!finished.has_value()) {
        return std::unexpected(finished.error());
      }
      continue; // the frame is delivered; the loop goes on with the next scan (§2b)
    }
    if (armed) {
      armed = false; // one scan for the single_sweep action (§4.5)
    } else if (!continuous) { // stopped: poll the battery and the display values when due, and return (§2b)
      if (auto const polled = poll_stopped_values(sink); !polled.has_value()) {
        return std::unexpected(polled.error());
      }
      return Result<void>{};
    }
    if (auto const low = ensure_low_input(sink); !low.has_value()) {
      return std::unexpected(low.error());
    }
    if (auto const started = start_scan(sink); !started.has_value()) {
      return std::unexpected(started.error());
    }
  }
}

} // namespace rfbench::plugins::tinysa