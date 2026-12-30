// The text shell: a command line ends with `\r`; the reply is the echo, the output lines and the prompt `ch> `.

#include "nanovna_internal.hpp"

#include "rfbench/device/helpers.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <ranges>
#include <span>
#include <utility>

namespace rfbench::plugins::nanovna {

using namespace rfbench::device;

namespace {

constexpr std::string_view prompt = "ch> ";
constexpr auto restore_timeout = milliseconds(300); // at the close
constexpr double chunk_s = 0.1;                     // about the time one channel of a scan takes; the firmware does not end one early
constexpr std::int64_t min_chunk = 3;
constexpr std::int64_t max_chunk = 101; // what the smallest model takes in one scan
constexpr std::int64_t unknown_chunk = 25;
constexpr double point_overhead_s = 5e-3;
constexpr std::int64_t max_sweep_points = 10001; // a sweep is made of scans, so the device's own limit does not count
constexpr double min_frequency_hz = 1600;
constexpr double max_frequency_hz = 2e9;
constexpr double bandwidth_steps = 512;
// Ample for both, and short enough for the 63 characters of a shell line.
constexpr double most_delay_s = 1e-6;
constexpr double most_offset_db = 100;
constexpr int slot_count = 7;
constexpr char const *slot_id = "calibration.slot";

/** The first number of a text; nothing when it has none. */
std::optional<double> number_in(std::string_view text) {
  auto const begin = text.find_first_of("-0123456789");
  if(begin == std::string_view::npos) {
    return std::nullopt;
  }
  double value = 0;
  auto const [end, error] = std::from_chars(text.data() + begin, text.data() + text.size(), value);
  return error == std::errc{} && std::isfinite(value) ? std::optional{value} : std::nullopt;
}

/** The numbers of a line; empty when anything else stands in it. */
std::vector<double> numbers_of(std::string_view text) {
  std::vector<double> numbers;
  for(auto const word : std::views::split(text, ' ')) {
    std::string_view const token{word.begin(), word.end()};
    if(token.empty()) {
      continue;
    }
    double value = 0;
    auto const [end, error] = std::from_chars(token.data(), token.data() + token.size(), value);
    if(error != std::errc{} || end != token.data() + token.size() || !std::isfinite(value)) {
      return {};
    }
    numbers.push_back(value);
  }
  return numbers;
}

/** The lines without their ends, the empty ones left out. */
std::vector<std::string> lines_of(std::string_view text) {
  std::vector<std::string> lines;
  for(auto const part : std::views::split(text, '\n')) {
    std::string entry{part.begin(), part.end()};
    std::erase(entry, '\r');
    if(!entry.empty()) {
      lines.push_back(std::move(entry));
    }
  }
  return lines;
}

/** `bandwidth 3 (1000Hz)`; no filter is outside 1 Hz to 1 MHz */
Value bandwidth_of(std::string_view reply) {
  auto const open = reply.find('(');
  auto const bandwidth = open == std::string_view::npos ? std::nullopt : number_in(reply.substr(open));
  return bandwidth.has_value() && *bandwidth >= 1 && *bandwidth <= 1e6 ? Value{*bandwidth} : Value{};
}

/** `power: 255` below a usage line */
Value drive_of(std::string_view reply) {
  constexpr std::string_view label = "power: ";
  auto const found = reply.rfind(label);
  auto const drive = found == std::string_view::npos ? std::nullopt : number_in(reply.substr(found + label.size()));
  if(!drive.has_value()) {
    return {};
  }
  for(auto const &[code, id] : {std::pair{0, "2ma"}, std::pair{1, "4ma"}, std::pair{2, "6ma"}, std::pair{3, "8ma"}}) {
    if(*drive == code) {
      return std::string{id};
    }
  }
  return std::string{"auto"};
}

/** `load open short thru cal'ed `: the last word stands while the correction is applied */
Value correction_of(std::string_view reply) { return reply.contains('?') ? Value{} : Value{reply.contains("cal'ed")}; }

template <int Exponent> Value scaled(std::string_view reply) {
  auto const value = reply.contains('?') ? std::nullopt : number_in(reply);
  return value.has_value() ? Value{*value * std::pow(10.0, Exponent)} : Value{};
}

struct Query {
  Id id;
  std::string_view command;
  Value (*parse)(std::string_view reply); // monostate when the firmware does not know the command
};

constexpr int pico = -12;
constexpr int milli = -3;

std::span<Query const> queries() {
  static std::array const table{Query{.id = "if_bandwidth", .command = "bandwidth", .parse = bandwidth_of},
                                Query{.id = "generator.drive", .command = "power", .parse = drive_of},
                                Query{.id = "calibration.apply", .command = "cal", .parse = correction_of},
                                Query{.id = "s11.delay", .command = "edelay", .parse = scaled<pico>},
                                Query{.id = "s21.offset", .command = "s21offset", .parse = scaled<0>},
                                Query{.id = "battery.voltage", .command = "vbat", .parse = scaled<milli>}};
  return table;
}

std::string command_for(Id const &id, Value const &value) {
  if(id == "if_bandwidth") {
    return std::format("bandwidth {:.0f} 1", as_number(value).value_or(0)); // the second argument makes the first one hertz
  }
  if(id == "generator.drive") {
    auto const &drive = std::get<std::string>(value);
    return drive == "auto" ? "power 255" : std::format("power {}", (drive.front() - '2') / 2);
  }
  if(id == "calibration.apply") {
    return std::get<bool>(value) ? "cal on" : "cal off";
  }
  if(id == "s11.delay") {
    return std::format("edelay {:.3f}", as_number(value).value_or(0) / std::pow(10.0, pico));
  }
  return std::format("s21offset {:.3f}", as_number(value).value_or(0));
}

/** The highest bandwidth, from the one held now: the highest is a power of two in kHz and the others are parts of it. */
double highest_bandwidth(std::string_view reply, double held_hz) {
  double const index = std::clamp(number_in(reply).value_or(0), 0.0, bandwidth_steps - 1);
  return 1e3 * std::exp2(std::round(std::log2(held_hz * (index + 1) / 1e3)));
}

class Shell final : public Instrument {
public:
  Shell(Line line, NanoVnaOptions const &options) : Instrument{std::move(line)} {
    frequencies = Range{.min = min_frequency_hz, .max = options.max_frequency_hz.value_or(max_frequency_hz), .step = 1};
    max_points = max_sweep_points;
  }

  Shell(Shell const &) = delete;
  Shell &operator=(Shell const &) = delete;
  Shell(Shell &&) = delete;
  Shell &operator=(Shell &&) = delete;

  /** A scan stops the device's own sweep, and older firmware keeps the scan's points. */
  ~Shell() override {
    if(scanned) {
      Quiet const quiet;
      auto const send = [&](std::string const &command) {
        if(line.send(command + "\r").has_value()) {
          std::ignore = line.until(prompt, restore_timeout, quiet);
        }
      };
      send("sweep " + own_sweep);
      send("resume");
    }
  }

  Result<void> open(Progress &progress) override {
    line.drain();
    if(auto const synced = ask("", progress); !synced.has_value()) {
      return std::unexpected(synced.error());
    }
    auto const version = ask("version", progress);
    if(!version.has_value()) {
      return std::unexpected(version.error());
    }
    auto const lines = lines_of(*version);
    if(lines.empty() || lines.front().contains('?')) {
      return failure(Code::unsupported, "'version' answered '" + *version + "'");
    }
    firmware = lines.front();
    if(auto const held = read_window(progress); !held.has_value()) {
      return held;
    }
    for(Query const &query : queries()) {
      auto const reply = ask(query.command, progress);
      if(!reply.has_value()) {
        return std::unexpected(reply.error());
      }
      if(Value const value = query.parse(*reply); !std::holds_alternative<std::monostate>(value)) {
        values.emplace_back(query.id, value);
        parameters.push_back(parameter_for(query.id, *reply, value));
      }
    }
    Parameter slot =
        described(param(slot_id, "Stored setup", Type::choice, "", "", true), "Loads the window and the calibration of a slot of the device.");
    for(int number = 0; number < slot_count; ++number) {
      slot.choices.push_back(Choice{.id = std::to_string(number), .label = "Slot " + std::to_string(number), .tag_value = ""});
    }
    slot.group = "calibration";
    parameters.push_back(slot);
    values.emplace_back(slot_id, Value{}); // the device does not tell which one it holds
    return {};
  }

  Result<void> refresh(Id const &id, Progress &progress) override {
    auto const query = std::ranges::find(queries(), id, &Query::id);
    auto const held = std::ranges::find(values, id, &std::pair<Id, Value>::first);
    if(query == queries().end() || held == values.end()) {
      return {};
    }
    auto const reply = ask(query->command, progress);
    if(!reply.has_value()) {
      return std::unexpected(reply.error());
    }
    Value const value = query->parse(*reply);
    if(std::holds_alternative<std::monostate>(value)) {
      return failure(Code::device_error, "'" + std::string{query->command} + "' answered '" + *reply + "'", id);
    }
    held->second = value;
    return {};
  }

  Result<void> set(Id const &id, Value const &value, Progress &progress) override {
    if(id == slot_id) {
      return recall(std::get<std::string>(value), progress);
    }
    if(auto const sent = ask(command_for(id, value), progress); !sent.has_value()) {
      return std::unexpected(sent.error());
    }
    return refresh(id, progress);
  }

  Result<void> advance(Sweep &sweep, Progress &progress) override {
    auto const done = static_cast<std::int64_t>(sweep.s11.size());
    std::int64_t const points = sweep.window.points;
    RFBENCH_ASSERT(done < points && points >= 2);
    // Equal parts, so that none is a single point, which the firmware cannot scan.
    std::int64_t const size = chunk_points();
    std::int64_t const parts = (points + size - 1) / size;
    std::int64_t end = done;
    for(std::int64_t part = 1; end <= done; ++part) {
      end = points * part / parts;
    }
    RFBENCH_ASSERT(end - done >= 2 && end <= points);
    auto const frequency = [&](std::int64_t index) {
      return std::round(std::lerp(sweep.window.start_hz, sweep.window.stop_hz, static_cast<double>(index) / static_cast<double>(points - 1)));
    };
    scanned = true;
    // The mask 6 asks for S11 and S21.
    auto const reply =
        ask(std::format("scan {:.0f} {:.0f} {} 6", frequency(done), frequency(end - 1), end - done), progress, scan_timeout(end - done));
    if(!reply.has_value()) {
      return std::unexpected(reply.error());
    }
    auto const lines = lines_of(*reply);
    if(std::cmp_not_equal(lines.size(), end - done)) {
      return failure(Code::device_error, "a scan answered '" + (lines.empty() ? std::string{} : lines.front()) + "'");
    }
    for(std::string const &entry : lines) {
      auto const parts_of_point = numbers_of(entry);
      if(parts_of_point.size() != 4) {
        return failure(Code::device_error, "a scan answered '" + entry + "'");
      }
      sweep.s11.emplace_back(static_cast<float>(parts_of_point[0]), static_cast<float>(parts_of_point[1]));
      sweep.s21.emplace_back(static_cast<float>(parts_of_point[2]), static_cast<float>(parts_of_point[3]));
    }
    return {};
  }

  [[nodiscard]] bool corrected() const override {
    auto const *const applied = find_value(values, "calibration.apply");
    return applied != nullptr && std::get<bool>(*applied);
  }

private:
  /** The destructor has no caller to ask. */
  class Quiet final : public Progress {
  public:
    void report(double /*fraction*/, std::string_view /*note*/) override {}
    void busy_until(std::chrono::steady_clock::time_point /*expected_end*/, std::string_view /*note*/) override {}
    void not_busy() override {}
    [[nodiscard]] StopReason stop_requested() const override { return StopReason::none; }
  };

  /** The output without the echo and the prompt. */
  Result<std::string> ask(std::string_view command, Progress const &progress, milliseconds timeout = reply_timeout) {
    if(stale) {
      line.drain();
      stale = false;
    }
    if(auto const sent = line.send(std::string{command} + "\r"); !sent.has_value()) {
      return std::unexpected(sent.error());
    }
    auto reply = line.until(prompt, timeout, progress);
    if(!reply.has_value()) {
      stale = true;
      return reply;
    }
    reply->resize(reply->size() - prompt.size());
    auto const echo = reply->find('\n');
    return echo == std::string::npos ? std::string{} : reply->substr(echo + 1);
  }

  /** An empty slot loads the defaults of the firmware, and is then not the one held. */
  Result<void> recall(std::string const &slot, Progress &progress) {
    auto const reply = ask("recall " + slot, progress);
    if(!reply.has_value()) {
      return std::unexpected(reply.error());
    }
    if(auto const held = read_window(progress); !held.has_value()) {
      return held;
    }
    for(auto &[id, value] : values) {
      if(id == slot_id) {
        value = lines_of(*reply).empty() ? Value{slot} : Value{};
      } else if(auto const read = refresh(id, progress); !read.has_value()) {
        return read;
      }
    }
    return {};
  }

  Result<void> read_window(Progress &progress) {
    auto const reply = ask("sweep", progress);
    if(!reply.has_value()) {
      return std::unexpected(reply.error());
    }
    auto const lines = lines_of(*reply);
    auto const fields = lines.empty() ? std::vector<double>{} : numbers_of(lines.front());
    if(fields.size() != 3) {
      return failure(Code::device_error, "'sweep' answered '" + *reply + "'");
    }
    own_sweep = lines.front();
    constexpr double fewest_points = 2;
    Window window;
    window.start_hz = std::clamp(fields[0], frequencies.min, frequencies.max);
    window.stop_hz = std::clamp(fields[1], window.start_hz, frequencies.max);
    window.points = static_cast<std::int64_t>(std::clamp(fields[2], fewest_points, static_cast<double>(max_points)));
    loaded = window;
    return {};
  }

  [[nodiscard]] double bandwidth_hz() const {
    auto const *const held = find_value(values, "if_bandwidth");
    return held == nullptr ? 0 : as_number(*held).value_or(0);
  }

  [[nodiscard]] std::int64_t chunk_points() const {
    double const bandwidth = bandwidth_hz();
    return bandwidth > 0 ? std::clamp(static_cast<std::int64_t>(bandwidth * chunk_s), min_chunk, max_chunk) : unknown_chunk;
  }

  [[nodiscard]] milliseconds scan_timeout(std::int64_t points) const {
    double const bandwidth = bandwidth_hz() > 0 ? bandwidth_hz() : 10; // the slowest any firmware has
    double const expected_s = static_cast<double>(points) * ((2 / bandwidth) + point_overhead_s);
    return reply_timeout + std::chrono::duration_cast<milliseconds>(std::chrono::duration<double>(2 * expected_s));
  }

  static Parameter parameter_for(Id const &id, std::string_view reply, Value const &value) {
    if(id == "if_bandwidth") {
      double const highest = highest_bandwidth(reply, as_number(value).value_or(1));
      Parameter bandwidth = param(id, "IF bandwidth", Type::real, "Hz", "vna.if_bandwidth", true);
      bandwidth.ranges = {Range{.min = std::floor(highest / bandwidth_steps), .max = highest, .step = 0}};
      bandwidth.log_scale = true;
      bandwidth.default_value = Value{1e3};
      bandwidth.group = "bandwidth";
      return bandwidth;
    }
    if(id == "generator.drive") {
      Parameter drive = described(param(id, "Drive", Type::choice, "", "", true), "The drive current of the clock generator behind both ports.");
      drive.choices = {Choice{.id = "auto", .label = "Auto", .tag_value = ""}, Choice{.id = "2ma", .label = "2 mA", .tag_value = ""},
                       Choice{.id = "4ma", .label = "4 mA", .tag_value = ""}, Choice{.id = "6ma", .label = "6 mA", .tag_value = ""},
                       Choice{.id = "8ma", .label = "8 mA", .tag_value = ""}};
      drive.default_value = Value{std::string{"auto"}};
      drive.group = "generator";
      return drive;
    }
    if(id == "calibration.apply") {
      Parameter apply = described(param(id, "Device calibration", Type::boolean, "", "", true), "Corrects with the calibration held by the device.");
      apply.group = "calibration";
      return apply;
    }
    if(id == "s11.delay") {
      Parameter delay = param(id, "S11 delay", Type::real, "s", "", true);
      delay.group = "calibration";
      delay.ranges = {Range{.min = -most_delay_s, .max = most_delay_s, .step = 0}};
      delay.default_value = Value{0.0};
      return delay;
    }
    if(id == "s21.offset") {
      Parameter offset = param(id, "S21 offset", Type::real, "dB", "", true);
      offset.group = "calibration";
      offset.ranges = {Range{.min = -most_offset_db, .max = most_offset_db, .step = 0}};
      offset.default_value = Value{0.0};
      return offset;
    }
    Parameter battery = read_only(param(id, "Battery", Type::real, "V"), "The battery voltage.");
    battery.group = "status";
    return battery;
  }

  bool stale = false; // a reply may still be on its way
  bool scanned = false;
  std::string own_sweep; // the device's sweep as it said it
};

} // namespace

std::unique_ptr<Instrument> make_shell(Line line, NanoVnaOptions const &options) { return std::make_unique<Shell>(std::move(line), options); }

} // namespace rfbench::plugins::nanovna
