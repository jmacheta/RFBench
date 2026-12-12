// The tinySA plugin of doc/plugins/tinysa.md: a serial shell (a command line, an echo, output lines, the prompt "ch> ")
// wrapped into the Device model. The device is deaf during a scan, so scan output is read in 50 ms slices with stop checks
// and busy_until between them (§2b, §4.1); a scan left running by pause, idle or close is remembered and finished later.

#include "tinysa_device.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <system_error>
#include <string>
#include <utility>

#include "rfbench/device/plugin.hpp"
#include "rfbench/transport/serial_port.hpp"
#include "rfbench/transport/usb_serial.hpp"

namespace rfbench::plugins::tinysa {
namespace {

using namespace rfbench::device;
using transport::Stream;
using steady_time = std::chrono::steady_clock::time_point;
using wall_time = std::chrono::system_clock::time_point;

constexpr std::string_view prompt = "ch> ";                       // the shell prompt after every reply (tinysa.md §2)
constexpr auto slice = std::chrono::milliseconds(50);             // the longest wait without a stop check (§4.1)
constexpr auto command_timeout = std::chrono::milliseconds(2000); // the prompt wait after a command (§2)
constexpr auto scan_wait = std::chrono::minutes(10);              // the longest wait for a scan's output (§2b)
constexpr auto sync_deaf_after = std::chrono::milliseconds(2000); // open: no prompt this long means a scan runs (§2b)
constexpr auto vbat_every = std::chrono::seconds(10);             // the battery poll while stopped (§2b)
constexpr double busy_report_s = 2.0; // an estimate above this announces busy before the scan (§2b)
constexpr double display_divisions = 10; // the screen's vertical divisions; the display range is the scale times this (§2)

// The plugin's view of the models of §2a; the identity fixes the ranges and the RBW ladder.
enum class Model { ultra_zs407, ultra_other, basic };

struct Model_info {
  double f_min_hz = 0;
  double f_max_hz = 0;
  std::int64_t max_points = 0;
  std::vector<double> rbw_allowed_khz; // the plugin's allowed list; the device rounds other values
};

Model_info model_info(Model model) {
  switch (model) {
  case Model::ultra_zs407:
    return {0, 7.3e9, 450, {0.2, 1, 3, 10, 30, 100, 300, 600, 850}};
  case Model::ultra_other:
    return {0, 6e9, 450, {0.2, 1, 3, 10, 30, 100, 300, 600, 850}};
  case Model::basic:
    return {0.1e6, 350e6, 290, {3, 10, 30, 100, 300, 600}};
  }
  return {};
}

std::string_view trim(std::string_view text) {
  const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (!text.empty() && space(text.front())) {
    text.remove_prefix(1);
  }
  while (!text.empty() && space(text.back())) {
    text.remove_suffix(1);
  }
  return text;
}

std::string first_line(std::string_view text) {
  const auto end = text.find('\n');
  return std::string{trim(text.substr(0, end))};
}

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

// A number with an optional unit: `30kHz`, `4248 mV`, `1500 ms`; hz-, s-family and mV come back in SI units.
std::optional<double> parse_with_unit(std::string_view text) {
  text = trim(text);
  double value = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc{} || ptr == text.data()) {
    return std::nullopt;
  }
  std::string unit{trim(std::string_view{ptr, static_cast<std::size_t>(text.data() + text.size() - ptr)})};
  std::ranges::transform(unit, unit.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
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

std::string format_hz(double hz) {
  return std::to_string(std::llround(hz));
}

// The RBW in kHz as the ladder spells it: `0.2`, `10`, `850` (§4 sends `rbw <kHz>`).
std::string format_khz(double hz) {
  const double khz = hz / 1e3;
  char buffer[32];
  if (khz == std::floor(khz)) {
    std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(khz));
  } else {
    std::snprintf(buffer, sizeof(buffer), "%.1f", khz);
  }
  return buffer;
}

// Seconds with at most three decimals, trailing zeros cut: `0.003`, `2.5`.
std::string format_seconds(double seconds) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.3f", seconds);
  std::string text{buffer};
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
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%.6f", value);
  std::string text{buffer};
  while (text.ends_with('0')) {
    text.pop_back();
  }
  if (text.ends_with('.')) {
    text.pop_back();
  }
  return text;
}

std::chrono::steady_clock::duration seconds_duration(double seconds) {
  return std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds));
}

// The tty path the locator names with symlinks resolved; "" when the path cannot be resolved (tinysa.md §1).
std::string canonical_port_path(std::string_view locator) {
  std::error_code ec;
  std::filesystem::path path{locator};
  // One link is read by hand: weakly_canonical leaves a link whose target is missing unresolved (§1).
  if (std::filesystem::is_symlink(path, ec)) {
    auto const target = std::filesystem::read_symlink(path, ec);
    path = target.is_absolute() ? target : path.parent_path() / target;
  }
  auto const resolved = std::filesystem::weakly_canonical(path, ec);
  return ec ? std::string{} : resolved.string();
}

// The `sweep` reply: `<start> <stop> <points>`; nullopt when the text is not three numbers.
std::optional<std::array<double, 3>> parse_window(std::string_view text) {
  std::array<double, 3> values{};
  for (double &slot : values) {
    text = trim(text);
    const auto space = text.find(' ');
    auto const number = parse_number(text.substr(0, space));
    if (!number) {
      return std::nullopt;
    }
    slot = *number;
    text = space == std::string_view::npos ? std::string_view{} : text.substr(space + 1);
  }
  return values;
}

// The value as a number: an integer counts for a real parameter.
std::optional<double> parse_scalar_real(Value const &value) {
  if (auto const *number = std::get_if<double>(&value)) {
    return *number;
  }
  if (auto const *integer = std::get_if<std::int64_t>(&value)) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

Error device_error(std::string message, Id id = {}) {
  return Error{Code::device_error, "tinysa: " + std::move(message), std::move(id)};
}

// Value equality: the variant has no operator== because Table has none, so the alternatives are compared here.
bool value_equals(Value const &left, Value const &right) {
  if (left.index() != right.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &a) -> bool {
        using T = std::decay_t<decltype(a)>;
        if constexpr (std::is_same_v<T, Table>) {
          auto const &b = std::get<Table>(right);
          return a.columns == b.columns && a.rows == b.rows; // Scalar compares itself
        } else {
          return a == std::get<T>(right);
        }
      },
      left);
}

// A scan this plugin owns: sent, deaf while the device prints, read in slices. The levels are parsed from the
// complete `{ … }` block when the prompt arrives; an interrupted scan stays so a later call or acquire finishes it (§2b).
struct Scan {
  bool active = false;
  std::uint64_t sequence = 1;  // the settings sequence when the scan was sent
  double start_hz = 0;         // the window the scan was told to sweep
  double stop_hz = 0;
  std::int64_t points = 0;
  steady_time scan_start{};
  steady_time announced_end{}; // the end the plugin announced, or the overdue threshold before the first announcement
  double wait_s = 0;           // max(estimate, 2 s), grown by 50 % each time the scan runs past it (§2b)
  wall_time wall_start{};
  Values provenance;           // the shapes_data values when the scan was sent (§6.2)
  std::string raw;             // the block's bytes read so far
  std::vector<float> levels;   // the parsed levels, one per point
};

// The duration of the last finished scan; the estimate for the same settings sequence is it plus 20 % (§2b).
struct Timed_scan {
  std::uint64_t sequence = 0;
  double seconds = 0;
};

// One open tinySA. Every method runs on the caller's one thread (§4.1); no locks inside.
class TinySaDevice final : public Device {
public:
  explicit TinySaDevice(std::unique_ptr<Stream> stream) : stream_{std::move(stream)} {}

  // open_tinysa drives the open sequence through these; the class is private to this file.
  Result<std::string> ask(std::string_view command, Progress &progress);
  Result<void> sync_input(Progress &progress);
  [[nodiscard]] static Result<std::unique_ptr<Device>>
  open_device(std::unique_ptr<Stream> stream, Host &host, Progress &progress);

  Schema schema() override { return schema_; }
  Result<Values> read(std::span<const Id> ids, Progress &progress) override;
  Result<WriteReport> write(Values const &changes, Progress &progress) override;
  Result<Values> run(Id const &action, Values const &arguments, Progress &progress) override;
  Result<void> acquire(Sink &sink) override;

private:
  Result<std::string> read_prompt(Progress &progress, std::chrono::milliseconds timeout);

  Result<bool> read_scan(Progress &progress); // true: the prompt arrived; false: pause or idle ended the wait
  Result<std::optional<Frame>> finish_scan(Progress &progress); // the pending scan's frame (§2b), none when no scan
  Result<void> start_scan(Progress &progress);
  void record_duration(Scan const &finished);
  double estimate_s() const;
  Frame build_frame(Scan const &finished) const;

  [[nodiscard]] Value value_of(Id const &id) const;
  [[nodiscard]] Values provenance_now() const; // every readable shapes_data value now (§6.2)
  [[nodiscard]] Schema build_schema() const;
  [[nodiscard]] Model_info info() const { return model_info(model_); }

  Result<void> refresh_rbw(Progress &);
  Result<void> refresh_attenuation(Progress &);
  Result<void> refresh_sweep_time(Progress &);
  Result<void> refresh_trace(Progress &);

  void set_busy(Progress &progress, steady_time until) {
    busy_announced_ = true;
    progress.busy_until(until, "scanning");
  }
  void clear_busy(Progress &progress) {
    if (busy_announced_) {
      busy_announced_ = false;
      progress.not_busy();
    }
  }

  std::unique_ptr<Stream> stream_;
  Model model_ = Model::ultra_other;
  std::string device_label_;
  Schema schema_;

  // The plugin's copies of start, stop, points, RBW mode and every value it sent are the source of truth (§2b).
  double start_hz_ = 0;
  double stop_hz_ = 0;
  std::int64_t points_ = 450;
  double rbw_hz_ = 0;
  bool rbw_auto_ = true;
  double attenuation_db_ = 0;
  bool attenuation_auto_ = true;
  double sweep_time_s_ = 0;
  double ref_level_dbm_ = 0;     // the top of the screen, read from `trace` (§2b)
  double scale_db_per_div_ = 0;  // the vertical scale, read from `trace`; the display range is it times display_divisions
  bool lna_ = false;
  std::string spur_ = "auto";
  bool continuous_ = true;
  bool armed_ = false; // the single_sweep action armed one scan (§4.5)
  double battery_v_ = 0;
  std::string status_;
  std::uint64_t settings_sequence_ = 1;
  bool busy_announced_ = false;

  Scan scan_;
  std::optional<Frame> pending_frame_; // a finished scan whose frame the next acquire delivers (§2b)
  std::optional<Timed_scan> timed_;    // the duration of the last finished scan
  steady_time last_vbat_{};
};

Result<std::string> TinySaDevice::read_prompt(Progress &progress, std::chrono::milliseconds timeout) {
  auto const deadline = std::chrono::steady_clock::now() + timeout;
  for (;;) {
    if (auto const stop = progress.stop_requested(); stop == StopReason::close || stop == StopReason::cancel) {
      return std::unexpected(Error{Code::cancelled, "tinysa: the call was ended before the prompt", ""});
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return std::unexpected(
          Error{Code::timeout, "tinysa: the prompt did not come within " + std::to_string(timeout.count()) + " ms", ""});
    }
    auto const got = stream_->read_until(prompt, slice);
    if (got) {
      return std::string{*got}; // the raw reply: echo, output lines, prompt
    }
    if (got.error().status == transport::Status::timeout) {
      continue; // the bytes read so far stay in the stream (§4.1)
    }
    return std::unexpected(to_device_error(got.error()));
  }
}

Result<std::string> TinySaDevice::ask(std::string_view command, Progress &progress) {
  auto const written = stream_->write(std::string{command} + "\r");
  if (!written) {
    return std::unexpected(to_device_error(written.error()));
  }
  auto const raw = read_prompt(progress, command_timeout);
  if (!raw) {
    return std::unexpected(raw.error());
  }
  std::string_view body = *raw;
  if (body.ends_with(prompt)) {
    body.remove_suffix(prompt.size());
  }
  const auto echo_end = body.find('\n'); // the device echoes the command line first (§2)
  body = echo_end == std::string_view::npos ? std::string_view{} : body.substr(echo_end + 1);
  body = trim(body);
  if (body == "?") {
    return std::unexpected(device_error("the device does not know the command '" + std::string{command} + "'"));
  }
  return std::string{body};
}

Result<void> TinySaDevice::sync_input(Progress &progress) {
  // The stale-input drain (§2b, §3): read until 300 ms pass without a read returning (cap 3 s).
  auto const drain = [this, &progress]() -> Result<void> {
    auto const start = std::chrono::steady_clock::now();
    auto last = start;
    for (;;) {
      if (auto const stop = progress.stop_requested(); stop == StopReason::close || stop == StopReason::cancel) {
        return std::unexpected(Error{Code::cancelled, "tinysa: the open was ended during the drain", ""});
      }
      auto const now = std::chrono::steady_clock::now();
      if (now - last >= std::chrono::milliseconds(300) || now - start >= std::chrono::seconds(3)) {
        return {};
      }
      auto const got = stream_->read_until(prompt, slice);
      if (got) {
        last = std::chrono::steady_clock::now();
      } else if (got.error().status == transport::Status::timeout) {
        continue; // the bytes read stay for the `\r` read below (§2b)
      } else {
        return std::unexpected(to_device_error(got.error()));
      }
    }
  };
  if (auto const ok = drain(); !ok) {
    return ok;
  }
  auto const written = stream_->write(std::string{"\r"}); // no device command: the shell answers the empty line with `?` (§2b)
  if (!written) {
    return std::unexpected(to_device_error(written.error()));
  }
  // Read to the prompt; a running scan leaves the device deaf, so this waits up to 10 min and announces busy (§2b).
  auto const start = std::chrono::steady_clock::now();
  auto waiting_for_scan = false;
  for (;;) {
    if (auto const stop = progress.stop_requested(); stop == StopReason::close || stop == StopReason::cancel) {
      return std::unexpected(Error{Code::cancelled, "tinysa: the open was ended during the sync", ""});
    }
    if (!waiting_for_scan && std::chrono::steady_clock::now() >= start + sync_deaf_after) {
      waiting_for_scan = true;
      progress.busy_until(std::chrono::steady_clock::time_point::max(), "waiting for a running scan");
    }
    if (std::chrono::steady_clock::now() >= start + scan_wait) {
      return std::unexpected(Error{Code::timeout, "tinysa: no prompt within 10 min of opening", ""});
    }
    auto const got = stream_->read_until(prompt, slice);
    if (got) {
      if (waiting_for_scan) {
        progress.not_busy(); // the abandoned scan's output has been read (§2b)
        waiting_for_scan = false;
      }
      break;
    }
    if (got.error().status == transport::Status::timeout) {
      continue;
    }
    return std::unexpected(to_device_error(got.error()));
  }
  if (auto const ok = drain(); !ok) {
    return ok;
  }
  return {};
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
  for (std::size_t i = 0; i + 3 <= body.size(); i += 3) {
    const auto value = static_cast<unsigned>(static_cast<unsigned char>(body[i + 1])) |
                       (static_cast<unsigned>(static_cast<unsigned char>(body[i + 2])) << 8);
    levels.push_back(static_cast<float>(value) / 32.0f - 174.0f);
  }
  return levels;
}

Result<bool> TinySaDevice::read_scan(Progress &progress) {
  for (;;) {
    auto const stop = progress.stop_requested();
    if (stop == StopReason::close || stop == StopReason::cancel) {
      return std::unexpected(Error{Code::cancelled, "tinysa: the scan read was ended", ""}); // the scan stays pending (§4.5)
    }
    if (stop == StopReason::pause || stop == StopReason::idle) {
      return false; // the scan stays pending with its remembered end (§2b)
    }
    auto const now = std::chrono::steady_clock::now();
    if (now >= scan_.scan_start + scan_wait) {
      return std::unexpected(Error{Code::timeout, "tinysa: the scan output did not arrive within 10 min", ""});
    }
    if (now >= scan_.announced_end) { // past now + max(estimate, 2 s): announce 50 % more, again each time (§2b)
      scan_.wait_s *= 1.5;
      scan_.announced_end = now + seconds_duration(scan_.wait_s);
      set_busy(progress, scan_.announced_end);
    }
    auto const got = stream_->read_until(prompt, slice);
    if (got) {
      std::string_view chunk = *got;
      if (chunk.ends_with(prompt)) {
        chunk.remove_suffix(prompt.size());
      }
      scan_.raw += chunk; // the prompt arrives after the whole block: the parse sees it complete (§2b)
      auto const levels = parse_scanraw(scan_.raw, scan_.points);
      if (!levels) {
        scan_.active = false; // the prompt arrived, the device answers again (§4.5)
        clear_busy(progress);
        return std::unexpected(levels.error());
      }
      scan_.levels = std::move(*levels);
      return true;
    }
    if (got.error().status == transport::Status::timeout) {
      continue;
    }
    return std::unexpected(to_device_error(got.error()));
  }
}

Result<std::optional<Frame>> TinySaDevice::finish_scan(Progress &progress) {
  if (!scan_.active) {
    return std::nullopt;
  }
  set_busy(progress, scan_.announced_end); // read, write and run announce the remembered end of the pending scan (§2b)
  auto const done = read_scan(progress);
  if (!done) {
    return std::unexpected(done.error());
  }
  if (!*done) {
    // A stop ended the wait and the scan stays pending (§2b): the device may still be deaf, so the calling read, write or
    // run ends too instead of sending commands whose answers would desync the stream (§4.1).
    return std::unexpected(Error{Code::cancelled, "tinysa: the wait for the pending scan was ended", ""});
  }
  scan_.active = false;
  if (scan_.levels.empty()) {
    clear_busy(progress); // the prompt arrived, the device answers again: busy must not linger over an error (§4.5)
    return std::unexpected(device_error("the scan printed no points"));
  }
  record_duration(scan_);
  Frame frame = build_frame(scan_);
  clear_busy(progress); // the device answers commands again (§4.5)
  return frame;
}

Result<void> TinySaDevice::start_scan(Progress &progress) {
  auto const estimate = estimate_s();
  scan_ = Scan{};
  scan_.sequence = settings_sequence_;
  scan_.start_hz = start_hz_;
  scan_.stop_hz = stop_hz_;
  scan_.points = points_;
  scan_.provenance = provenance_now();
  scan_.scan_start = std::chrono::steady_clock::now();
  scan_.wall_start = std::chrono::system_clock::now();
  scan_.wait_s = std::max(estimate, busy_report_s);
  scan_.announced_end = scan_.scan_start + seconds_duration(scan_.wait_s);
  if (estimate > busy_report_s) { // the device will be deaf for a known long time (§2b)
    set_busy(progress, scan_.scan_start + seconds_duration(estimate));
  }
  // Only the three-argument form: every other option starts an endless binary stream (§2b, never send).
  const auto command = "scanraw " + format_hz(scan_.start_hz) + " " + format_hz(scan_.stop_hz) + " " + std::to_string(scan_.points);
  auto const written = stream_->write(command + "\r");
  if (!written) {
    scan_ = Scan{};
    return std::unexpected(to_device_error(written.error()));
  }
  scan_.active = true;
  return Result<void>{};
}

void TinySaDevice::record_duration(Scan const &finished) {
  auto const elapsed = std::chrono::steady_clock::now() - finished.scan_start;
  timed_ = Timed_scan{finished.sequence, std::chrono::duration<double>(elapsed).count()};
}

double TinySaDevice::estimate_s() const {
  if (timed_ && timed_->sequence == settings_sequence_ && timed_->seconds > 0) {
    return timed_->seconds * 1.2; // the last scan with the same settings sequence, plus 20 % (§2b)
  }
  return sweep_time_s_ * 1.2 + 0.5; // the device's sweeptime, which it raises to what the window and RBW need (§2b)
}

Frame TinySaDevice::build_frame(Scan const &finished) const {
  Frame frame;
  frame.stream = "spectrum";
  frame.settings_sequence = finished.sequence;
  frame.time_start = finished.wall_start;
  frame.time = std::chrono::system_clock::now();
  const auto count = static_cast<std::uint32_t>(finished.levels.size());
  frame.x = Axis{Grid{finished.start_hz, finished.stop_hz, count}, "Hz"};
  frame.channels.push_back(Channel{Id{"trace[1]"}, "dBm", finished.levels});
  frame.provenance = finished.provenance;
  frame.complete = finished.levels.size() == static_cast<std::size_t>(finished.points);
  return frame;
}

Result<void> TinySaDevice::refresh_rbw(Progress &progress) {
  auto const body = ask("rbw", progress);
  if (!body) {
    return std::unexpected(body.error());
  }
  if (auto const hz = parse_with_unit(value_line(*body)); hz) {
    rbw_hz_ = *hz; // the device prints the resolved number even in auto mode; other text keeps the last copy (§2)
  }
  return Result<void>{};
}

Result<void> TinySaDevice::refresh_attenuation(Progress &progress) {
  auto const body = ask("attenuate", progress);
  if (!body) {
    return std::unexpected(body.error());
  }
  if (auto const db = parse_with_unit(value_line(*body)); db) {
    attenuation_db_ = *db;
  }
  return Result<void>{};
}

Result<void> TinySaDevice::refresh_sweep_time(Progress &progress) {
  auto const body = ask("sweeptime", progress);
  if (!body) {
    return std::unexpected(body.error());
  }
  if (auto const seconds = parse_with_unit(value_line(*body)); seconds) {
    sweep_time_s_ = *seconds;
  }
  return Result<void>{};
}

Result<void> TinySaDevice::refresh_trace(Progress &progress) {
  auto const body = ask("trace", progress);
  if (!body) {
    return std::unexpected(body.error());
  }
  if (auto const trace = parse_trace(value_line(*body)); trace) {
    ref_level_dbm_ = (*trace)[0];
    scale_db_per_div_ = (*trace)[1];
  }
  return Result<void>{}; // text the plugin cannot parse keeps the last copy (§2)
}

Value TinySaDevice::value_of(Id const &id) const {
  if (id == "mode") {
    return Value{std::string{"analyzer"}};
  }
  if (id == "sweep.start") {
    return Value{start_hz_};
  }
  if (id == "sweep.stop") {
    return Value{stop_hz_};
  }
  if (id == "sweep.center") {
    return Value{(start_hz_ + stop_hz_) / 2};
  }
  if (id == "sweep.span") {
    return Value{stop_hz_ - start_hz_};
  }
  if (id == "sweep.points") {
    return Value{points_};
  }
  if (id == "rbw") {
    return Value{rbw_hz_};
  }
  if (id == "rbw.auto") {
    return Value{rbw_auto_};
  }
  if (id == "attenuation") {
    return Value{attenuation_db_};
  }
  if (id == "attenuation.auto") {
    return Value{attenuation_auto_};
  }
  if (id == "sweep_time") {
    return Value{sweep_time_s_};
  }
  if (id == "ref_level") {
    return Value{ref_level_dbm_};
  }
  if (id == "display.range") {
    return Value{scale_db_per_div_ * display_divisions};
  }
  if (id == "preamp") {
    return Value{lna_};
  }
  if (id == "spur_removal") {
    return Value{spur_};
  }
  if (id == "enbw_ratio") {
    return Value{1.065}; // the Gaussian ratio; the device filter shape is not documented (§3)
  }
  if (id == "battery") {
    return Value{battery_v_};
  }
  if (id == "status") {
    return Value{status_};
  }
  if (id == "continuous") {
    return Value{continuous_};
  }
  return Value{};
}

Values TinySaDevice::provenance_now() const {
  Values out;
  for (Parameter const &p : schema_.parameters) {
    if (p.shapes_data && p.access != Access::write) {
      out.emplace_back(p.id, value_of(p.id));
    }
  }
  return out;
}

Schema TinySaDevice::build_schema() const {
  Model_info const model = info();
  Schema schema;
  schema.device_label = device_label_;

  auto real = [&](Id id, std::string label, std::string description, std::string unit, std::string tag, bool shapes) {
    Parameter p;
    p.id = std::move(id);
    p.label = std::move(label);
    p.description = std::move(description);
    p.type = Type::real;
    p.unit = std::move(unit);
    p.tag = std::move(tag);
    p.shapes_data = shapes;
    return p;
  };

  Parameter mode; // the analyzer mode only; the generator stays off the bench (§3)
  mode.id = "mode";
  mode.label = "Mode";
  mode.description = "the tinySA measures on its low input; the generator mode is not offered.";
  mode.type = Type::choice;
  mode.access = Access::read;
  mode.shapes_data = true;
  mode.tag = "device.mode";
  mode.choices = {Choice{"analyzer", "Spectrum analyzer", ""}};
  schema.parameters.push_back(std::move(mode));

  auto start = real("sweep.start", "Start", "the low edge of the sweep window.", "Hz", "spectrum.start", true);
  start.ranges = {Range{model.f_min_hz, model.f_max_hz, 0}};
  auto stop = real("sweep.stop", "Stop", "the high edge of the sweep window.", "Hz", "spectrum.stop", true);
  stop.ranges = {Range{model.f_min_hz, model.f_max_hz, 0}};
  auto center =
      real("sweep.center", "Center", "the middle of the window; a write moves start and stop.", "Hz", "spectrum.center", true);
  center.ranges = {Range{model.f_min_hz, model.f_max_hz, 0}};
  auto span =
      real("sweep.span", "Span", "the width of the window; a write moves start and stop.", "Hz", "spectrum.span", true);
  span.ranges = {Range{0, model.f_max_hz - model.f_min_hz, 0}};
  schema.parameters.insert(schema.parameters.end(), {std::move(start), std::move(stop), std::move(center), std::move(span)});

  Parameter points;
  points.id = "sweep.points";
  points.label = "Points";
  points.description = "the points per scan; every scan sends it to the device.";
  points.type = Type::integer;
  points.ranges = {Range{2, static_cast<double>(model.max_points), 1}};
  points.shapes_data = true;
  points.tag = "spectrum.points";
  schema.parameters.push_back(std::move(points));

  auto rbw =
      real("rbw", "RBW", "the resolution bandwidth; the device rounds other values to this ladder.", "Hz", "spectrum.rbw", true);
  for (double const khz : model.rbw_allowed_khz) {
    rbw.allowed.push_back(khz * 1e3);
  }
  Parameter rbw_auto;
  rbw_auto.id = "rbw.auto";
  rbw_auto.label = "RBW auto";
  rbw_auto.description = "the device picks the RBW from the span.";
  rbw_auto.type = Type::boolean;
  rbw_auto.shapes_data = true;
  rbw_auto.auto_of = "rbw";
  schema.parameters.push_back(std::move(rbw));
  schema.parameters.push_back(std::move(rbw_auto));

  auto attenuation = real("attenuation", "Attenuation", "the input attenuation.", "dB", "spectrum.attenuation", true);
  attenuation.ranges = {Range{0, 31, 1}};
  Parameter atten_auto;
  atten_auto.id = "attenuation.auto";
  atten_auto.label = "Attenuation auto";
  atten_auto.description = "the device picks the attenuation.";
  atten_auto.type = Type::boolean;
  atten_auto.shapes_data = true;
  atten_auto.auto_of = "attenuation";
  schema.parameters.push_back(std::move(attenuation));
  schema.parameters.push_back(std::move(atten_auto));

  auto sweep_time = real("sweep_time", "Sweep time", "the time of one sweep.", "s", "spectrum.sweep_time", true);
  sweep_time.ranges = {Range{0.003, 60, 0}};
  schema.parameters.push_back(std::move(sweep_time));

  Parameter lna;
  lna.id = "preamp";
  lna.label = "Preamp";
  lna.description = "the low-noise amplifier at the input; the device does not report its state.";
  lna.type = Type::boolean;
  lna.shapes_data = true;
  lna.tag = "spectrum.preamp";
  schema.parameters.push_back(std::move(lna));

  Parameter spur;
  spur.id = "spur_removal";
  spur.label = "Spur removal";
  spur.description = "spurious signals are removed off, on or by the device; the device does not report its state.";
  spur.type = Type::choice;
  spur.shapes_data = true;
  spur.choices = {Choice{"off", "Off", ""}, Choice{"on", "On", ""}, Choice{"auto", "Auto", ""}};
  schema.parameters.push_back(std::move(spur));

  auto ref_level = real("ref_level", "Reference level", "the top of the display's level axis.", "dBm", "spectrum.ref_level",
                        false);
  schema.parameters.push_back(std::move(ref_level));
  auto display_range =
      real("display.range", "Display range", "the level span from the reference level down.", "dB", "spectrum.display_range",
           false);
  display_range.ranges = {Range{5, 200, 0}};
  schema.parameters.push_back(std::move(display_range));

  auto enbw = real(
      "enbw_ratio", "ENBW ratio", "equivalent noise bandwidth divided by RBW; the Gaussian 1.065 is assumed.", "", "spectrum.enbw_ratio", false);
  enbw.access = Access::read;
  enbw.allowed = {1.065}; // the constant of the §4 table: the only value the plugin reports
  schema.parameters.push_back(std::move(enbw));

  auto battery = real("battery", "Battery", "the battery voltage.", "V", "", false);
  battery.access = Access::read;
  schema.parameters.push_back(std::move(battery));

  Parameter status;
  status.id = "status";
  status.label = "Status";
  status.description = "the device's status line.";
  status.type = Type::text;
  status.access = Access::read;
  schema.parameters.push_back(std::move(status));

  Parameter continuous;
  continuous.id = "continuous";
  continuous.label = "Continuous";
  continuous.description = "scans run while watched; off: acquire scans only when armed.";
  continuous.type = Type::boolean;
  continuous.tag = "spectrum.continuous";
  schema.parameters.push_back(std::move(continuous));

  Action single;
  single.id = "single_sweep";
  single.label = "Single sweep";
  single.description = "arms one scan; its frame arrives from acquire.";
  single.tag = "spectrum.single_sweep";
  schema.actions.push_back(std::move(single));

  device::Stream spectrum;
  spectrum.id = "spectrum";
  spectrum.label = "Spectrum";
  spectrum.kind = StreamKind::trace;
  spectrum.channels = {Id{"trace[1]"}};
  schema.streams.push_back(std::move(spectrum));

  return schema;
}

// The readable ids in schema order; read({}) answers all of them (§4.2).
std::vector<Id> readable_ids(Schema const &schema) {
  std::vector<Id> ids;
  for (Parameter const &p : schema.parameters) {
    if (p.access != Access::write) {
      ids.push_back(p.id);
    }
  }
  return ids;
}

const Parameter *find_parameter(Schema const &schema, Id const &id) {
  const auto entry = std::ranges::find(schema.parameters, id, &Parameter::id);
  return entry == schema.parameters.end() ? nullptr : &*entry;
}

Result<Values> TinySaDevice::read(std::span<const Id> ids, Progress &progress) {
  auto const kept = finish_scan(progress);
  if (!kept) {
    return std::unexpected(kept.error());
  }
  if (*kept) {
    pending_frame_ = std::move(*kept); // read keeps the finished scan's frame for the next acquire (§2b)
  }
  const std::vector<Id> wanted = ids.empty() ? readable_ids(schema_) : std::vector<Id>{ids.begin(), ids.end()};
  // The shaping values a read can find changed on the device (front panel): a change the plugin detects moves the
  // settings sequence too, not only a write (§6.1).
  double const rbw_before = rbw_hz_;
  double const attenuation_before = attenuation_db_;
  double const sweep_time_before = sweep_time_s_;
  bool trace_refreshed = false; // the two display ids share one `trace` read (§2b)
  Values out;
  for (Id const &id : wanted) {
    const Parameter *parameter = find_parameter(schema_, id);
    if (parameter == nullptr || parameter->access == Access::write) {
      return std::unexpected(Error{Code::invalid_argument, "tinysa: not a readable parameter", id});
    }
    if (id == "rbw") {
      if (auto const error = refresh_rbw(progress); !error) {
        return std::unexpected(error.error());
      }
    } else if (id == "attenuation") {
      if (auto const error = refresh_attenuation(progress); !error) {
        return std::unexpected(error.error());
      }
    } else if (id == "sweep_time") {
      if (auto const error = refresh_sweep_time(progress); !error) {
        return std::unexpected(error.error());
      }
    } else if (id == "ref_level" || id == "display.range") {
      if (!trace_refreshed) {
        if (auto const error = refresh_trace(progress); !error) {
          return std::unexpected(error.error());
        }
        trace_refreshed = true;
      }
    } else if (id == "battery") {
      auto const body = ask("vbat", progress);
      if (!body) {
        return std::unexpected(body.error());
      }
      if (auto const volts = parse_with_unit(value_line(*body)); volts) {
        battery_v_ = *volts;
      }
      last_vbat_ = std::chrono::steady_clock::now();
    } else if (id == "status") {
      auto const body = ask("status", progress);
      if (!body) {
        return std::unexpected(body.error());
      }
      status_ = std::string{trim(*body)};
    }
    out.emplace_back(id, value_of(id));
  }
  if (rbw_hz_ != rbw_before || attenuation_db_ != attenuation_before || sweep_time_s_ != sweep_time_before) {
    ++settings_sequence_; // a shaping change seen on the device (§6.1); frames under the old value are stale by §6.1
  }
  return out;
}

Result<WriteReport> TinySaDevice::write(Values const &changes, Progress &progress) {
  auto const kept = finish_scan(progress);
  if (!kept) {
    return std::unexpected(kept.error());
  }
  if (*kept) {
    pending_frame_ = std::move(*kept); // the frame drops only if a shaping value changes (§2b)
  }
  Model_info const model = info();
  WriteReport report;
  std::vector<WriteResult> results(changes.size());
  for (std::size_t i = 0; i < changes.size(); ++i) {
    results[i] = WriteResult{changes[i].first, Outcome::rejected, Value{}, "not applied"};
  }

  // The values a write can move, with the values they hold now; the report compares them afterwards (§4.2).
  const std::array<char const *, 15> trackable = {"sweep.start",
                                                  "sweep.stop",
                                                  "sweep.center",
                                                  "sweep.span",
                                                  "sweep.points",
                                                  "rbw",
                                                  "rbw.auto",
                                                  "attenuation",
                                                  "attenuation.auto",
                                                  "sweep_time",
                                                  "ref_level",
                                                  "display.range",
                                                  "preamp",
                                                  "spur_removal",
                                                  "continuous"};
  Values before;
  for (auto const *id : trackable) {
    before.emplace_back(Id{id}, value_of(Id{id}));
  }

  // The window: all start/stop/center/span entries set one candidate, applied in request order; a written edge outside
  // the model range is clamped to the nearest limit first (device model §4.2). An entry that would invert the window
  // collapses it onto the written edge — the device's own rule (§2b, device model §4.2). A negative span has no edge to
  // keep and rejects every window entry.
  double candidate_start = start_hz_;
  double candidate_stop = stop_hz_;
  bool candidate_valid_types = true;
  bool candidate_coerced = false;
  bool candidate_rejected = false;
  bool candidate_nonfinite = false; // a non-finite edge rejects the window (device model §4.2); it must not reach format_hz
  std::vector<std::size_t> window_indices;
  std::vector<std::size_t> window_clamped; // the entries whose written or derived value left the model range (§4.2)
  for (std::size_t i = 0; i < changes.size(); ++i) {
    auto const &[id, value] = changes[i];
    if (id != "sweep.start" && id != "sweep.stop" && id != "sweep.center" && id != "sweep.span") {
      continue;
    }
    window_indices.push_back(i);
    auto const wanted = parse_scalar_real(value);
    if (!wanted) {
      candidate_valid_types = false;
      continue;
    }
    if (!std::isfinite(*wanted)) {
      candidate_nonfinite = true; // device model §4.2: a non-finite number is rejected, never clamped or sent
      continue;
    }
    if (id == "sweep.span") {
      if (*wanted < 0) {
        candidate_rejected = true; // a negative span: there is no edge to keep (§2b, device model §4.2)
        continue;
      }
      double const middle = (candidate_start + candidate_stop) / 2;
      double const span = std::min(*wanted, model.f_max_hz - model.f_min_hz); // a span above the model range is the largest one
      if (span != *wanted) {
        window_clamped.push_back(i);
      }
      candidate_start = std::clamp(middle - span / 2, model.f_min_hz, model.f_max_hz);
      candidate_stop = std::clamp(middle + span / 2, model.f_min_hz, model.f_max_hz);
    } else {
      double const edge = std::clamp(*wanted, model.f_min_hz, model.f_max_hz); // a written edge outside the model range is coerced to the nearest limit
      if (edge != *wanted) {
        window_clamped.push_back(i);
      }
      if (id == "sweep.start") {
        candidate_start = edge;
      } else if (id == "sweep.stop") {
        candidate_stop = edge;
      } else { // the center keeps the current span
        double const width = candidate_stop - candidate_start;
        double const raw_start = edge - width / 2;
        double const raw_stop = edge + width / 2;
        candidate_start = std::clamp(raw_start, model.f_min_hz, model.f_max_hz);
        candidate_stop = std::clamp(raw_stop, model.f_min_hz, model.f_max_hz);
        if (candidate_start != raw_start || candidate_stop != raw_stop) {
          window_clamped.push_back(i); // the derived window left the model range
        }
      }
    }
    if (candidate_start > candidate_stop) { // the entry inverted the window
      if (id == "sweep.start") {
        candidate_stop = candidate_start; // the written edge wins, the other edge moves to it
        candidate_coerced = true;
      } else if (id == "sweep.stop") {
        candidate_start = candidate_stop;
        candidate_coerced = true;
      } else {
        candidate_rejected = true; // a negative span: there is no edge to keep (§2b)
      }
    } else if (id == "sweep.start" || id == "sweep.stop") {
      candidate_coerced = false; // a later edge entry that lands as written ends the collapse
    }
  }
  bool window_applied = false;
  if (!window_indices.empty()) {
    // The derived window stays inside the model range (the entries above clamp it), so only the type and the negative
    // span can still reject the write (§2b, device model §4.2).
    bool const valid = candidate_valid_types && !candidate_rejected && !candidate_nonfinite;
    if (!valid) {
      std::string const message = !candidate_valid_types ? "start, stop, center and span want numbers"
                                  : candidate_nonfinite  ? "not a number"
                                                         : "a negative span leaves no edge to keep";
      for (std::size_t const i : window_indices) {
        results[i] = WriteResult{changes[i].first, Outcome::rejected, Value{}, message}; // stays rejected (§4.2)
      }
    } else {
      // The window is applied before the batch's other entries, and its own two commands are reordered so no intermediate
      // window is invalid (§4.2). The hoist is a general rule on purpose: a window change makes the device raise a
      // previously written sweeptime below the new span's minimum, so a batch that sets both cannot apply in the given
      // order; applying the window first keeps every later read-back about the final window.
      auto const send_edge = [&](bool stop_first) -> Result<void> {
        auto const body =
            ask(stop_first ? "sweep stop " + format_hz(candidate_stop) : "sweep start " + format_hz(candidate_start), progress);
        if (!body) {
          return std::unexpected(body.error());
        }
        return Result<void>{};
      };
      bool const stop_first = candidate_start > start_hz_;
      auto applied = send_edge(stop_first);
      if (applied) {
        applied = send_edge(!stop_first);
      }
      if (!applied) {
        // The first edge may have reached the device: read the window back so the copy does not stay on the pre-write
        // value (§2b source of truth, §4.2 read-back). A failed re-read keeps the original error.
        if (auto const back = ask("sweep", progress); back) {
          if (auto const window = parse_window(value_line(*back)); window) {
            start_hz_ = (*window)[0];
            stop_hz_ = (*window)[1];
          }
        }
        return std::unexpected(applied.error());
      }
      start_hz_ = candidate_start;
      stop_hz_ = candidate_stop;
      window_applied = true;
    }
  }

  auto send = [&](std::string const &command, std::size_t i) -> Result<bool> {
    auto const body = ask(command, progress);
    if (body) {
      return true;
    }
    if (body.error().code == Code::device_error) {
      results[i].message = body.error().message; // the device answered `?`: this entry is rejected (§4.2)
      return false;
    }
    return std::unexpected(body.error()); // the call itself cannot go on
  };

  bool read_back_rbw = false;
  bool read_back_attenuation = false;
  bool read_back_sweep_time = false;
  bool read_back_trace = false;
  std::vector<std::pair<std::size_t, double>> round_check; // entries whose device read-back may differ (§4.2 coerced)
  for (std::size_t i = 0; i < changes.size(); ++i) {
    auto const &[id, value] = changes[i];
    if (std::ranges::find(window_indices, i) != window_indices.end()) {
      if (window_applied) {
        // The entries of a coerced write report the window the device holds (§2b, device model §4.2); an entry clamped
        // into the model range is coerced with the value applied.
        bool const collapsed = candidate_coerced;
        bool const clamped = std::ranges::find(window_clamped, i) != window_clamped.end();
        results[i] = WriteResult{id, collapsed || clamped ? Outcome::coerced : Outcome::applied, value_of(id),
                                 collapsed   ? "the window collapsed onto the written edge"
                                             : clamped ? "the window was clamped to the model range"
                                                       : ""};
      }
      continue; // the window was applied above
    }
    if (id == "sweep.points") {
      auto const wanted = parse_scalar_real(value);
      if (!wanted || !std::isfinite(*wanted)) {
        results[i].message = "not a number";
        continue;
      }
      double const clamped = std::clamp(*wanted, 2.0, static_cast<double>(model.max_points)); // device model §4.2
      if (clamped != std::floor(clamped)) {
        results[i].message = "a whole number is expected";
        continue;
      }
      points_ = static_cast<std::int64_t>(clamped); // no device command; every scan sends it (§4)
      results[i] = clamped == *wanted ? WriteResult{id, Outcome::applied, value_of(id), ""}
                                      : WriteResult{id, Outcome::coerced, value_of(id),
                                                    "outside 2-" + std::to_string(model.max_points) + ", clamped"};
    } else if (id == "rbw") {
      auto const wanted = parse_scalar_real(value);
      if (!wanted || !std::isfinite(*wanted) || *wanted <= 0) {
        results[i].message = "not a positive number"; // device model §4.2: a non-finite number is rejected, not coerced
        continue;
      }
      auto const nearest = std::ranges::min_element(model.rbw_allowed_khz, [&](double a, double b) {
        return std::abs(a * 1e3 - *wanted) < std::abs(b * 1e3 - *wanted);
      });
      double const chosen = *nearest * 1e3;
      auto const sent = send("rbw " + format_khz(chosen), i);
      if (!sent) {
        return std::unexpected(sent.error());
      }
      if (*sent) {
        rbw_hz_ = chosen;
        rbw_auto_ = false;
        read_back_rbw = true;
        round_check.emplace_back(i, chosen);
        results[i] = WriteResult{id, chosen == *wanted ? Outcome::applied : Outcome::coerced, Value{}, ""};
      }
    } else if (id == "rbw.auto") {
      auto const wanted = std::get_if<bool>(&value);
      if (!wanted) {
        results[i].message = "not a boolean";
        continue;
      }
      auto const sent = send(*wanted ? "rbw auto" : "rbw " + format_khz(rbw_hz_), i);
      if (!sent) {
        return std::unexpected(sent.error());
      }
      if (*sent) {
        rbw_auto_ = *wanted;
        read_back_rbw = true;
        results[i] = WriteResult{id, Outcome::applied, Value{}, ""};
      }
    } else if (id == "attenuation") {
      auto const wanted = parse_scalar_real(value);
      if (!wanted || !std::isfinite(*wanted)) {
        results[i].message = "not a number";
        continue;
      }
      double const clamped = std::clamp(*wanted, 0.0, 31.0); // device model §4.2: coerced to the nearest limit
      auto const steps = static_cast<int>(std::llround(clamped));
      auto const sent = send("attenuate " + std::to_string(steps), i);
      if (!sent) {
        return std::unexpected(sent.error());
      }
      if (*sent) {
        attenuation_db_ = static_cast<double>(steps);
        attenuation_auto_ = false;
        read_back_attenuation = true;
        round_check.emplace_back(i, static_cast<double>(steps));
        results[i] = WriteResult{id, static_cast<double>(steps) == *wanted ? Outcome::applied : Outcome::coerced, Value{}, ""};
      }
    } else if (id == "attenuation.auto") {
      auto const wanted = std::get_if<bool>(&value);
      if (!wanted) {
        results[i].message = "not a boolean";
        continue;
      }
      auto const sent =
          send(*wanted ? "attenuate auto" : "attenuate " + std::to_string(static_cast<int>(std::llround(attenuation_db_))), i);
      if (!sent) {
        return std::unexpected(sent.error());
      }
      if (*sent) {
        attenuation_auto_ = *wanted;
        read_back_attenuation = true;
        results[i] = WriteResult{id, Outcome::applied, Value{}, ""};
      }
    } else if (id == "sweep_time") {
      auto const wanted = parse_scalar_real(value);
      if (!wanted || !std::isfinite(*wanted)) {
        results[i].message = "not a number";
        continue;
      }
      double const clamped = std::clamp(*wanted, 0.003, 60.0); // device model §4.2: coerced to the nearest limit
      auto const sent = send("sweeptime " + format_seconds(clamped), i);
      if (!sent) {
        return std::unexpected(sent.error());
      }
      if (*sent) {
        sweep_time_s_ = clamped;
        read_back_sweep_time = true;
        round_check.emplace_back(i, clamped);
        results[i] = WriteResult{id, clamped == *wanted ? Outcome::applied : Outcome::coerced, Value{}, ""};
      }
    } else if (id == "ref_level") {
      auto const wanted = parse_scalar_real(value);
      if (!wanted || !std::isfinite(*wanted)) {
        results[i].message = "not a number"; // device model §4.2: a non-finite number is rejected, never sent
        continue;
      }
      auto const sent = send("trace reflevel " + format_plain(*wanted), i);
      if (!sent) {
        return std::unexpected(sent.error());
      }
      if (*sent) {
        read_back_trace = true;
        round_check.emplace_back(i, *wanted); // the device reads the level back unchanged (§2), checked all the same
        results[i] = WriteResult{id, Outcome::applied, Value{}, ""};
      }
    } else if (id == "display.range") {
      auto const wanted = parse_scalar_real(value);
      if (!wanted || !std::isfinite(*wanted)) {
        results[i].message = "not a number";
        continue;
      }
      double const clamped = std::clamp(*wanted, 5.0, 200.0); // device model §4.2: coerced to the nearest limit
      auto const sent = send("trace scale " + format_plain(clamped / display_divisions), i);
      if (!sent) {
        return std::unexpected(sent.error());
      }
      if (*sent) {
        read_back_trace = true;
        round_check.emplace_back(i, clamped); // the device rounds the scale up to its ladder (§2)
        results[i] = WriteResult{id, clamped == *wanted ? Outcome::applied : Outcome::coerced, Value{}, ""};
      }
    } else if (id == "preamp") {
      auto const wanted = std::get_if<bool>(&value);
      if (!wanted) {
        results[i].message = "not a boolean";
        continue;
      }
      auto const sent = send(*wanted ? "lna on" : "lna off", i);
      if (!sent) {
        return std::unexpected(sent.error());
      }
      if (*sent) {
        lna_ = *wanted; // the device prints no state; the copy answers (§3)
        results[i] = WriteResult{id, Outcome::applied, value_of(id), ""};
      }
    } else if (id == "spur_removal") {
      auto const wanted = std::get_if<std::string>(&value);
      if (!wanted || (*wanted != "off" && *wanted != "on" && *wanted != "auto")) {
        results[i].message = "not off, on or auto";
        continue;
      }
      auto const sent = send("spur " + *wanted, i);
      if (!sent) {
        return std::unexpected(sent.error());
      }
      if (*sent) {
        spur_ = *wanted;
        results[i] = WriteResult{id, Outcome::applied, value_of(id), ""};
      }
    } else if (id == "continuous") {
      auto const wanted = std::get_if<bool>(&value);
      if (!wanted) {
        results[i].message = "not a boolean";
        continue;
      }
      continuous_ = *wanted; // no device command: acquire is what sends the scans (§4)
      results[i] = WriteResult{id, Outcome::applied, value_of(id), ""};
    } else {
      results[i].message = find_parameter(schema_, id) == nullptr ? "no such parameter" : "read-only";
    }
  }

  // Read back what the changes can affect; the device's answer is the value (§4.2).
  if (read_back_rbw) {
    if (auto const error = refresh_rbw(progress); !error) {
      return std::unexpected(error.error());
    }
  }
  if (read_back_attenuation) {
    if (auto const error = refresh_attenuation(progress); !error) {
      return std::unexpected(error.error());
    }
  }
  if (read_back_sweep_time) {
    if (auto const error = refresh_sweep_time(progress); !error) {
      return std::unexpected(error.error());
    }
  } else if (window_applied) {
    // A window change raises a previously written sweep time that fell under the new span's minimum: read the device's
    // answer so the side effect lands in changed and the copy stays the source of truth (§4.2 side effects, §2b). A
    // batch with its own sweep_time entry already reads back after the window (it is applied first), so no second read.
    if (auto const error = refresh_sweep_time(progress); !error) {
      return std::unexpected(error.error());
    }
  }
  if (read_back_trace) {
    if (auto const error = refresh_trace(progress); !error) {
      return std::unexpected(error.error());
    }
  }
  for (WriteResult &result : results) {
    if (result.outcome != Outcome::rejected && result.value.index() == 0) {
      result.value = value_of(result.id); // the value as read back
    }
  }
  for (auto const &[i, sent] : round_check) { // what the device rounds is coerced (§4.2)
    if (auto const back = parse_scalar_real(results[i].value); back && *back != sent) {
      results[i].outcome = Outcome::coerced;
    }
  }

  bool shapes_changed = false;
  for (auto const &[id, old_value] : before) {
    Value new_value = value_of(id);
    if (!value_equals(new_value, old_value)) {
      report.changed.emplace_back(id, std::move(new_value));
      if (id != "continuous" && id != "ref_level" && id != "display.range") {
        shapes_changed = true; // every other tracked parameter is shapes_data (§4); the display values shape no data
      }
    }
  }
  if (shapes_changed) {
    ++settings_sequence_;   // the counter moves with every shaping change (§6.1)
    pending_frame_.reset(); // a write that shapes data drops the pending frame (§2b)
  }
  report.results = std::move(results);
  report.settings_sequence = settings_sequence_;
  return report;
}

Result<Values> TinySaDevice::run(Id const &action, Values const &arguments, Progress &progress) {
  (void)arguments; // single_sweep takes none
  auto const kept = finish_scan(progress);
  if (!kept) {
    return std::unexpected(kept.error());
  }
  if (*kept) {
    pending_frame_ = std::move(*kept);
  }
  if (action == "single_sweep") {
    armed_ = true; // acquire delivers the armed scan (§4.5)
    return Values{};
  }
  return std::unexpected(Error{Code::unsupported, "tinysa: unknown action", action});
}

Result<void> TinySaDevice::acquire(Sink &sink) {
  for (;;) {
    auto const stop = sink.stop_requested();
    if (stop == StopReason::close) {
      return std::unexpected(Error{Code::cancelled, "tinysa: acquire was ended by close", ""}); // the scan keeps running (§4.5)
    }
    if (stop != StopReason::none) {
      if (!scan_.active && busy_announced_) {
        clear_busy(sink); // returning responsive: busy must not linger (§4.5)
      }
      return Result<void>{}; // pause and idle: a running scan stays pending with its remembered end (§2b)
    }
    if (pending_frame_) {
      Frame frame = std::move(*pending_frame_);
      pending_frame_.reset();
      sink.frame(std::move(frame)); // the finished pending scan comes before a new one (§2b)
      continue;
    }
    if (scan_.active) {
      auto const done = read_scan(sink);
      if (!done) {
        return std::unexpected(done.error());
      }
      if (!*done) {
        continue; // pause or idle; the stop check at the top ends the call
      }
      scan_.active = false;
      if (scan_.levels.empty()) {
        clear_busy(sink); // the prompt arrived: the device answers again, busy must not linger (§4.5)
        return std::unexpected(device_error("the scan printed no points"));
      }
      record_duration(scan_);
      Frame frame = build_frame(scan_);
      sink.frame(std::move(frame));
      if (busy_announced_) { // not_busy, unless the next scan announces itself at once (§2b)
        bool const will_scan = continuous_ || armed_;
        if (!will_scan || estimate_s() <= busy_report_s) {
          clear_busy(sink);
        }
      }
      continue;
    }
    if (armed_) {
      armed_ = false; // one scan for the single_sweep action (§4.5)
    } else if (!continuous_) { // stopped: poll the battery and the display values when due, and return (§2b)
      if (std::chrono::steady_clock::now() >= last_vbat_ + vbat_every) {
        auto const body = ask("vbat", sink);
        if (!body) {
          return std::unexpected(body.error());
        }
        last_vbat_ = std::chrono::steady_clock::now();
        Values changed;
        if (auto const volts = parse_with_unit(value_line(*body)); volts && *volts != battery_v_) {
          battery_v_ = *volts;
          changed.emplace_back(Id{"battery"}, Value{battery_v_});
        }
        auto const trace = ask("trace", sink); // the display values ride the same poll (§2b)
        if (!trace) {
          return std::unexpected(trace.error());
        }
        if (auto const parsed = parse_trace(value_line(*trace)); parsed) {
          double const new_range = (*parsed)[1] * display_divisions;
          if ((*parsed)[0] != ref_level_dbm_ || new_range != scale_db_per_div_ * display_divisions) {
            ref_level_dbm_ = (*parsed)[0];
            scale_db_per_div_ = (*parsed)[1];
            changed.emplace_back(Id{"ref_level"}, Value{ref_level_dbm_});
            changed.emplace_back(Id{"display.range"}, Value{new_range});
          }
        }
        if (!changed.empty()) {
          sink.changed(std::move(changed), settings_sequence_);
        }
      }
      return Result<void>{};
    }
    if (auto const started = start_scan(sink); !started) {
      return std::unexpected(started.error());
    }
  }
}

Result<std::unique_ptr<Device>> TinySaDevice::open_device(std::unique_ptr<Stream> stream, Host &host, Progress &progress) {
  // The trace of the traffic goes outside a recording, so that the recorded bytes stay the ones the device sent.
  if (host.log_level() == Level::trace) {
    stream = transport::traced(std::move(stream), [&host](std::string line) { host.log(Level::trace, std::move(line)); });
  }
  auto device = std::unique_ptr<TinySaDevice>(new TinySaDevice(std::move(stream)));

  if (auto const synced = device->sync_input(progress); !synced) {
    return std::unexpected(synced.error());
  }

  auto const version = device->ask("version", progress); // §2b: version and info pick the model (§2a)
  if (!version) {
    return std::unexpected(version.error());
  }
  const std::string version_first = first_line(*version);
  Model model;
  if (version_first.starts_with("tinySA4_")) {
    model = Model::ultra_other;
  } else if (version_first.starts_with("tinySA_")) {
    model = Model::basic;
  } else {
    return std::unexpected(
        Error{Code::unsupported, "tinysa: unknown model, version answered '" + version_first + "'", ""});
  }
  auto const info = device->ask("info", progress);
  if (!info) {
    return std::unexpected(info.error());
  }
  const std::string info_first = first_line(*info);
  if (model == Model::ultra_other && info_first.contains("ZS407")) {
    model = Model::ultra_zs407;
  }
  device->model_ = model;
  device->device_label_ = info_first + " (" + version_first + ")"; // §2b: info line and firmware version
  device->schema_ = device->build_schema();

  for (auto const *command : {"output off", "mode low input", "rbw auto", "attenuate auto", "lna off", "spur auto", "resume"}) {
    if (auto const body = device->ask(command, progress); !body) {
      return std::unexpected(body.error());
    }
  }
  device->lna_ = false; // the plugin reports the last value it sent for lna and spur (§3)
  device->spur_ = "auto";

  auto const sweep = device->ask("sweep", progress); // `<start> <stop> <points>` for the window (§2b)
  if (!sweep) {
    return std::unexpected(sweep.error());
  }
  auto const window = parse_window(value_line(*sweep));
  if (!window) {
    return std::unexpected(
        device_error("the sweep reply is not '<start> <stop> <points>': '" + std::string{value_line(*sweep)} + "'"));
  }
  device->start_hz_ = (*window)[0];
  device->stop_hz_ = (*window)[1];
  device->points_ = static_cast<std::int64_t>((*window)[2]);

  auto const rbw = device->ask("rbw", progress); // the values of §2b's open sequence
  if (!rbw) {
    return std::unexpected(rbw.error());
  }
  device->rbw_hz_ = parse_with_unit(value_line(*rbw)).value_or(0);
  device->rbw_auto_ = true; // the mode after `rbw auto`, kept as the plugin's copy (§2b)

  auto const attenuate = device->ask("attenuate", progress);
  if (!attenuate) {
    return std::unexpected(attenuate.error());
  }
  device->attenuation_db_ = parse_with_unit(value_line(*attenuate)).value_or(0);
  device->attenuation_auto_ = true;

  auto const sweeptime = device->ask("sweeptime", progress);
  if (!sweeptime) {
    return std::unexpected(sweeptime.error());
  }
  device->sweep_time_s_ = parse_with_unit(value_line(*sweeptime)).value_or(0);

  auto const trace = device->ask("trace", progress); // the reference level and the display range (§2b)
  if (!trace) {
    return std::unexpected(trace.error());
  }
  auto const display = parse_trace(value_line(*trace));
  if (!display) {
    return std::unexpected(device_error("the trace reply is not '<n>: dBm <reflevel> <scale>': '" +
                                        std::string{value_line(*trace)} + "'"));
  }
  device->ref_level_dbm_ = (*display)[0];
  device->scale_db_per_div_ = (*display)[1];

  auto const vbat = device->ask("vbat", progress);
  if (!vbat) {
    return std::unexpected(vbat.error());
  }
  device->battery_v_ = parse_with_unit(value_line(*vbat)).value_or(0);
  device->last_vbat_ = std::chrono::steady_clock::now();

  auto const status = device->ask("status", progress);
  if (!status) {
    return std::unexpected(status.error());
  }
  device->status_ = std::string{trim(*status)};

  host.log(Level::info, "tinysa: opened " + device->device_label_);
  return device;
}

} // namespace

std::optional<std::array<double, 2>> parse_trace(std::string_view text) {
  text = trim(text);
  const auto colon = text.find(':');
  if (colon == std::string_view::npos || !parse_number(text.substr(0, colon))) {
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
  if (!ref) {
    return std::nullopt;
  }
  auto const scale = parse_number(trim(ref_end == std::string_view::npos ? std::string_view{} : text.substr(ref_end + 1)));
  if (!scale) {
    return std::nullopt;
  }
  return std::array<double, 2>{{*ref, *scale}};
}

Result<std::unique_ptr<Device>> open_tinysa(std::unique_ptr<Stream> stream, Host &host, Progress &progress) {
  return TinySaDevice::open_device(std::move(stream), host, progress);
}

std::string_view TinySaDriver::name() const { return "tinysa"; }

namespace {

/**
 * Tells whether a USB serial port is a tinySA (§1).
 *
 * @param port the port as sysfs describes it
 *
 * @return true for the generic STM32 ID or the tinysa.org ID, each with a product name starting "tinySA"
 */
bool is_tinysa(transport::UsbSerialPort const &port) {
  return port.matches(0x0483, 0x5740, "tinySA") || port.matches(0x1781, 0x0a44, "tinySA");
}

/**
 * The serial number discovery reports (§1).
 *
 * @param port a tinySA port
 *
 * @return the USB serial under the tinysa.org ID, empty under the STM32 ID (there it is 400 on every unit)
 */
std::string tinysa_serial(transport::UsbSerialPort const &port) { return port.vendor_id == 0x1781 ? port.serial : ""; }

} // namespace

std::vector<Found> TinySaDriver::discover(DiscoveryContext const &context) {
  std::vector<transport::UsbSerialPort> ports;
  for (transport::UsbSerialPort const &port : context.serial_ports) {
    if (is_tinysa(port)) {
      ports.push_back(port);
    }
  }
  auto const in_use = [&](std::string const &port_path) {
    for (auto const &address : context.open) {
      if (auto const parsed = parse_address(address); parsed && parsed->plugin == "tinysa" &&
                                                      canonical_port_path(parsed->locator) == port_path) {
        return true;
      }
    }
    return false;
  };
  std::vector<bool> listed(ports.size(), false);
  std::vector<Found> found;
  for (auto const &address : context.configured) { // a configured address is listed under itself, the port not again under its path (§1)
    auto const parsed = parse_address(address);
    if (!parsed || parsed->plugin != "tinysa") {
      continue;
    }
    auto const path = canonical_port_path(parsed->locator);
    for (std::size_t i = 0; i < ports.size(); ++i) {
      if (!listed[i] && ports[i].path == path) {
        listed[i] = true;
        found.push_back(Found{address, ports[i].product, tinysa_serial(ports[i]), in_use(ports[i].path)});
        break;
      }
    }
  }
  for (std::size_t i = 0; i < ports.size(); ++i) {
    if (!listed[i]) {
      found.push_back(Found{"tinysa:" + ports[i].path, ports[i].product, tinysa_serial(ports[i]), in_use(ports[i].path)});
    }
  }
  return found;
}

Result<std::unique_ptr<Device>> TinySaDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto parsed = parse_address(address);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  std::optional<std::string> record_path;
  for (auto const &[key, value] : parsed->options) {
    if (key != "record") {
      return std::unexpected(Error{Code::invalid_argument, "tinysa: unknown option " + key, ""});
    }
    record_path = value.empty() ? (host.data_directory() / "session.jsonl").string() : value; // §10
  }

  auto ports = transport::list_usb_serial_ports(); // §2b: open checks the tty against §1 before it opens anything
  auto const path = canonical_port_path(parsed->locator); // the locator may be a symlink to the port (§1)
  const auto port = std::ranges::find(ports, path, &transport::UsbSerialPort::path);
  if (port == ports.end()) {
    return std::unexpected(Error{Code::unsupported, "tinysa: " + parsed->locator + " is no USB serial port", ""});
  }
  if (!is_tinysa(*port)) {
    return std::unexpected(
        Error{Code::unsupported, "tinysa: " + parsed->locator + " answers '" + port->product + "', no tinySA", ""});
  }

  auto serial = transport::SerialPort::open(port->path, 115200); // 115200 is ignored by USB CDC (§1)
  if (!serial) {
    return std::unexpected(to_device_error(serial.error()));
  }
  std::unique_ptr<Stream> stream = std::make_unique<transport::SerialPort>(std::move(*serial));
  if (record_path) {
    auto recorded = transport::record(std::move(stream), *record_path);
    if (!recorded) {
      return std::unexpected(to_device_error(recorded.error()));
    }
    stream = std::move(*recorded);
  }
  return open_tinysa(std::move(stream), host, progress);
}

} // namespace rfbench::plugins::tinysa
