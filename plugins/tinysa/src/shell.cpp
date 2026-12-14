// The shell protocol of the tinySA plugin (doc/plugins/tinysa.md §2): a command line ending with `\r`, the echo, the
// output lines and the prompt `ch> `; the reply text the plugin parses and the numbers its commands take.

#include "tinysa_internal.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

namespace {

constexpr auto command_timeout = std::chrono::milliseconds(2000); // the prompt wait after a command (§2)
constexpr auto first_reply_timeout = std::chrono::milliseconds(10000); // the first reply after a discarded trigger wait (§2b)
constexpr auto sync_deaf_after = std::chrono::milliseconds(2000); // open: no prompt this long means a scan runs (§2b)
constexpr auto drain_gap = std::chrono::milliseconds(300);        // the drain ends when this long passes without input (§3)
constexpr auto drain_cap = std::chrono::seconds(3);               // the drain never runs longer than this (§3)

constexpr std::string_view spaces = " \t\r\n";

} // namespace

std::string_view trim(std::string_view text) {
  const auto first = text.find_first_not_of(spaces);
  if (first == std::string_view::npos) {
    return {};
  }
  return text.substr(first, text.find_last_not_of(spaces) - first + 1);
}

std::string first_line(std::string_view text) {
  const auto end = text.find('\n');
  return std::string{trim(text.substr(0, end))};
}

namespace {

// The number a text starts with, without its unit.
std::optional<double> parse_number(std::string_view text) {
  text = trim(text);
  double value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr == text.data()) {
    return std::nullopt;
  }
  return value;
}

} // namespace

// A number with an optional unit: `30kHz`, `4248 mV`, `1500 ms`; hz-, s-family and mV come back in SI units.
std::optional<double> parse_with_unit(std::string_view text) {
  text = trim(text);
  double value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr == text.data()) {
    return std::nullopt;
  }
  std::string unit{trim(std::string_view{ptr, static_cast<std::size_t>(text.data() + text.size() - ptr)})};
  std::ranges::transform(unit, unit.begin(), [](unsigned char byte) { return static_cast<char>(std::tolower(byte)); });
  if (unit.empty() || unit == "hz" || unit == "s" || unit == "db") {
    return value;
  }
  if (unit == "khz") {
    return value * 1e3;
  }
  if (unit == "mhz") {
    return value * 1e6;
  }
  if (unit == "ms") {
    return value / 1e3;
  }
  if (unit == "mv") {
    return value / 1e3;
  }
  return std::nullopt;
}

// The last non-empty line of a reply: the value line the device prints below its usage line (§2).
std::string_view value_line(std::string_view body) {
  std::string_view last;
  std::size_t start = 0;
  while (start <= body.size()) {
    const auto end = body.find('\n', start);
    const auto line = trim(body.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
    if (!line.empty()) {
      last = line;
    }
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
  return last;
}

// The `sweep` reply: `<start> <stop> <points>`; nullopt when the text is not three numbers.
std::optional<std::array<double, 3>> parse_window(std::string_view text) {
  std::array<double, 3> values{};
  for (double &slot : values) {
    text = trim(text);
    const auto space = text.find(' ');
    auto const number = parse_number(text.substr(0, space));
    if (!number.has_value()) {
      return std::nullopt;
    }
    slot = *number;
    text = space == std::string_view::npos ? std::string_view{} : text.substr(space + 1);
  }
  return values;
}

std::string format_hz(double frequency_hz) {
  return std::to_string(std::llround(frequency_hz));
}

// The RBW in kHz as the ladder spells it: `0.2`, `10`, `850` (§4 sends `rbw <kHz>`).
std::string format_khz(double rbw_hz) {
  const double khz = rbw_hz / 1e3;
  if (khz == std::floor(khz)) {
    return std::to_string(static_cast<long long>(khz));
  }
  return std::format("{:.1f}", khz);
}

// Seconds with at most three decimals, trailing zeros cut: `0.003`, `2.5`.
std::string format_seconds(double seconds) {
  std::string text = std::format("{:.3f}", seconds);
  while (text.ends_with('0')) {
    text.pop_back();
  }
  if (text.ends_with('.')) {
    text.pop_back();
  }
  return text;
}

// A number as the trace commands take it: a plain decimal with at most six decimals, never `e` notation (§2).
std::string format_plain(double value) {
  std::string text = std::format("{:.6f}", value);
  while (text.ends_with('0')) {
    text.pop_back();
  }
  if (text.ends_with('.')) {
    text.pop_back();
  }
  return text;
}

Result<std::string> TinySaDevice::read_prompt(Progress &progress, std::chrono::milliseconds timeout) {
  auto const deadline = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    if (auto const stop = progress.stop_requested(); stop == StopReason::close || stop == StopReason::cancel) {
      return std::unexpected(Error{.code = Code::cancelled, .message = "tinysa: the call was ended before the prompt", .id = ""});
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return std::unexpected(
          Error{.code = Code::timeout, .message = "tinysa: the prompt did not come within " + std::to_string(timeout.count()) + " ms", .id = ""});
    }
    auto const got = stream->read_until(prompt, slice);
    if (got.has_value()) {
      return std::string{*got}; // the raw reply: echo, output lines, prompt
    }
    if (got.error().status == transport::Status::timeout) {
      continue; // the bytes read so far stay in the stream (§4.1)
    }
    return std::unexpected(to_device_error(got.error()));
  }
}

Result<std::string> TinySaDevice::ask(std::string_view command, Progress &progress) {
  auto const written = stream->write(std::string{command} + "\r");
  if (!written.has_value()) {
    return std::unexpected(to_device_error(written.error()));
  }
  // The first reply after a discarded trigger wait may take the firmware's seconds to come: it ends the wait and its
  // reply carries the flushed `{}` (tinysa.md §2b).
  auto const timeout = slow_reply ? first_reply_timeout : command_timeout;
  slow_reply = false;
  auto const raw = read_prompt(progress, timeout);
  if (!raw.has_value()) {
    return std::unexpected(raw.error());
  }
  std::string_view body = *raw;
  if (body.ends_with(prompt)) {
    body.remove_suffix(prompt.size());
  }
  const auto echo_end = body.find('\n'); // the device echoes the command line first (§2)
  body = echo_end == std::string_view::npos ? std::string_view{} : body.substr(echo_end + 1);
  body = trim(body);
  // A scan the previous session left waiting flushes its empty `{}` block onto the first reply it rides, ahead of that
  // reply's value; the flush is stale and never part of a value, so it is stripped here (tinysa.md §2b).
  if (body.starts_with("{}")) {
    body = trim(body.substr(2));
  }
  if (body == "?") {
    return std::unexpected(device_error("the device does not know the command '" + std::string{command} + "'"));
  }
  return std::string{body};
}

// The stale-input drain (§2b, §3): read until drain_gap pass without a read returning, at most drain_cap.
Result<void> TinySaDevice::drain_stale_input(Progress &progress) {
  auto const start = std::chrono::steady_clock::now();
  auto last = start;
  for (;;) {
    if (auto const stop = progress.stop_requested(); stop == StopReason::close || stop == StopReason::cancel) {
      return std::unexpected(Error{.code = Code::cancelled, .message = "tinysa: the open was ended during the drain", .id = ""});
    }
    auto const now = std::chrono::steady_clock::now();
    if (now - last >= drain_gap || now - start >= drain_cap) {
      return {};
    }
    auto const got = stream->read_until(prompt, slice);
    if (got.has_value()) {
      last = std::chrono::steady_clock::now();
    } else if (got.error().status == transport::Status::timeout) {
      continue; // the bytes read stay for the `\r` read below (§2b)
    } else {
      return std::unexpected(to_device_error(got.error()));
    }
  }
}

Result<void> TinySaDevice::sync_input(Progress &progress) {
  if (auto const ok = drain_stale_input(progress); !ok.has_value()) {
    return ok;
  }
  auto const written = stream->write(std::string{"\r"}); // no device command: the shell answers the empty line with `?` (§2b)
  if (!written.has_value()) {
    return std::unexpected(to_device_error(written.error()));
  }
  // Read to the prompt; a running scan leaves the device deaf, so this waits up to scan_wait and announces busy (§2b).
  auto const start = std::chrono::steady_clock::now();
  auto waiting_for_scan = false;
  for (;;) {
    if (auto const stop = progress.stop_requested(); stop == StopReason::close || stop == StopReason::cancel) {
      return std::unexpected(Error{.code = Code::cancelled, .message = "tinysa: the open was ended during the sync", .id = ""});
    }
    if (!waiting_for_scan && std::chrono::steady_clock::now() >= start + sync_deaf_after) {
      waiting_for_scan = true;
      progress.busy_until(std::chrono::steady_clock::time_point::max(), "waiting for a running scan");
    }
    if (std::chrono::steady_clock::now() >= start + scan_wait) {
      return std::unexpected(Error{.code = Code::timeout, .message = "tinysa: no prompt within 10 min of opening", .id = ""});
    }
    auto const got = stream->read_until(prompt, slice);
    if (got.has_value()) {
      if (waiting_for_scan) {
        progress.not_busy(); // the abandoned scan's output has been read (§2b)
      }
      break;
    }
    if (got.error().status == transport::Status::timeout) {
      continue;
    }
    return std::unexpected(to_device_error(got.error()));
  }
  if (auto const ok = drain_stale_input(progress); !ok.has_value()) {
    return ok;
  }
  return {};
}

std::optional<std::array<double, 2>> parse_trace(std::string_view text) {
  text = trim(text);
  const auto colon = text.find(':');
  if (colon == std::string_view::npos || !parse_number(text.substr(0, colon)).has_value()) {
    return std::nullopt;
  }
  text = trim(text.substr(colon + 1));
  const auto unit_end = text.find(' ');
  if (unit_end == std::string_view::npos || trim(text.substr(0, unit_end)) != "dBm") {
    return std::nullopt;
  }
  text = trim(text.substr(unit_end + 1));
  const auto ref_end = text.find(' ');
  auto const ref = parse_number(ref_end == std::string_view::npos ? text : text.substr(0, ref_end));
  if (!ref.has_value()) {
    return std::nullopt;
  }
  auto const scale = parse_number(trim(ref_end == std::string_view::npos ? std::string_view{} : text.substr(ref_end + 1)));
  if (!scale.has_value()) {
    return std::nullopt;
  }
  return std::array<double, 2>{{*ref, *scale}};
}

} // namespace rfbench::plugins::tinysa