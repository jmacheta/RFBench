#include "esr_internal.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <numeric>
#include <thread>
#include <tuple>

namespace rfbench::plugins::esr {

using namespace rfbench::device;

namespace {

constexpr auto longest_sleep = std::chrono::milliseconds(20);
constexpr double almost = 0.99; // progress before the end is known
constexpr double unknown = std::numeric_limits<double>::quiet_NaN();
constexpr unsigned uncalibrated_bit = 1U << 8U;     // of STAT:QUES
constexpr unsigned overload_bits = 1U | (1U << 2U); // of STAT:QUES:POW: input and IF

std::vector<double> joined_axis(std::vector<ScanRange> const &ranges) {
  double points = 0;
  for(auto const &range : ranges) {
    if(range.step_hz <= 0 || range.start_hz > range.stop_hz) {
      return {};
    }
    points += ((range.stop_hz - range.start_hz) / range.step_hz) + 1;
  }
  std::vector<double> all;
  if(points <= static_cast<double>(max_scan_points)) {
    for(auto const &range : ranges) {
      all.append_range(scan_frequencies(range));
    }
  }
  return all;
}

/** Where two ranges meet the frequency stands twice; the second one goes. */
void drop_repeated(std::vector<double> &axis, std::span<std::vector<float>> traces) {
  for([[maybe_unused]] auto const &trace : traces) {
    RFBENCH_ASSERT(trace.size() == axis.size());
  }
  std::size_t kept = 0;
  for(auto const point : iota(std::size_t{0}, axis.size())) {
    if(kept > 0 && axis[point] <= axis[kept - 1]) {
      continue;
    }
    axis[kept] = axis[point];
    for(auto &trace : traces) {
      trace[kept] = trace[point];
    }
    ++kept;
  }
  axis.resize(kept);
  for(auto &trace : traces) {
    trace.resize(kept);
  }
}

std::vector<double> between(double start, double stop, std::size_t points) RFBENCH_PRE(points >= 1) {
  double const step = points > 1 ? (stop - start) / static_cast<double>(points - 1) : 0;
  return iota(std::size_t{0}, points) | std::views::transform([=](std::size_t point) { return start + (static_cast<double>(point) * step); }) |
         std::ranges::to<std::vector>();
}

constexpr std::string_view flag_queries = "STAT:QUES?;:STAT:QUES:POW?";

/** The replies to `flag_queries`, at the head of `registers`. */
void flag(Frame &frame, std::span<std::string_view const> registers) {
  auto const bits = [&registers](std::size_t which) {
    constexpr double all_bits = 0xFFFF;
    return static_cast<unsigned>(std::clamp(which < registers.size() ? parse_number(registers[which]).value_or(0) : 0.0, 0.0, all_bits));
  };
  frame.uncalibrated = (bits(0) & uncalibrated_bit) != 0;
  frame.overload = (bits(1) & overload_bits) != 0;
}

} // namespace

Result<void> EsrDevice::acquire(Sink &sink) {
  ProgressScope const running{current, sink};
  for(;;) {
    if(auto const stop = sink.stop_requested(); stop != StopReason::none) {
      if(stop == StopReason::idle && !(pending.has_value() && pending->single)) {
        release();
      }
      return ended_by(stop);
    }
    auto const stepped = pending.has_value() ? step_measurement(sink, *pending) : idle_step(sink);
    if(!stepped.has_value()) {
      if(pending.has_value()) {
        std::ignore = scpi.write("ABOR"); // else the instrument goes on measuring
        pending.reset();
      }
      return stepped;
    }
  }
}

Result<void> EsrDevice::idle_step(Sink &sink) {
  if(look_due || std::chrono::steady_clock::now() - last_look >= options.status_interval) {
    if(auto const looked = look_for_changes(sink); !looked.has_value()) {
      return looked;
    }
    look_due = false;
  }
  if(continuous || armed) {
    return start_measurement();
  }
  if(receiving() && !readings_refused && std::chrono::steady_clock::now() >= next_reading) {
    return read_level_frame(sink);
  }
  std::this_thread::sleep_for(longest_sleep);
  return {};
}

/** Settings changed on the front panel. */
Result<void> EsrDevice::look_for_changes(Sink &sink) {
  if(auto const done = reread(); !done.has_value()) {
    return done;
  }
  last_look = std::chrono::steady_clock::now();
  auto news = take_news();
  if(!news.values.empty()) {
    readings_refused = false;
    sink.changed(std::move(news.values), sequence);
  }
  if(news.schema) {
    sink.schema_changed();
  }
  return {};
}

double EsrDevice::expected_seconds() const {
  double const count = std::max(1.0, held_number(held, "trace[1].average_count", 1));
  if(!receiving()) {
    return held_text(held, "trigger.source") == "free_run" ? count * held_number(held, "sweep_time", unknown) : unknown;
  }
  if(held_text(held, "scan.method") != "stepped" || held_text(held, "scan.steps") != "linear") {
    return unknown;
  }
  return count * std::transform_reduce(ranges.begin(), ranges.end(), 0.0, std::plus{}, [](ScanRange const &range) {
           return range.step_hz > 0 ? range.time_s * (((range.stop_hz - range.start_hz) / range.step_hz) + 1) : unknown;
         });
}

Result<void> EsrDevice::start_measurement() {
  RFBENCH_ASSERT(!pending.has_value());
  bool const single = std::exchange(armed, false);
  if(receiving() && held_text(held, "scan.method") == "cw") {
    return fail(Code::unsupported, "it scans at a fixed frequency; choose a scan method", "scan.method");
  }
  // The end of a continuous measurement cannot be waited for.
  taken = true;
  if(auto const sent = send(init_command() + ":CONT OFF;:DISP:TRAC1 ON"); !sent.has_value()) {
    return sent;
  }
  if(auto const sent = scpi.write("*CLS;:" + init_command() + ";*OPC"); !sent.has_value()) {
    return std::unexpected(to_device_error(sent.error()));
  }
  pending = Pending{.start = std::chrono::steady_clock::now(),
                    .wall_start = std::chrono::system_clock::now(),
                    .sequence = sequence,
                    .expected_s = expected_seconds(),
                    .single = single};
  return {};
}

Result<void> EsrDevice::step_measurement(Sink &sink, Pending const measurement) {
  // the panel may end the measurement, and then *ESR? never says so
  if(std::chrono::steady_clock::now() - last_look >= options.status_interval) {
    if(auto const looked = look_for_changes(sink); !looked.has_value() || !pending.has_value()) {
      return looked;
    }
  }
  auto const ended = measurement_ended();
  if(!ended.has_value()) {
    return std::unexpected(ended.error());
  }
  if(*ended) {
    auto frame = measured_frame(measurement);
    pending.reset();
    if(!frame.has_value()) {
      return std::unexpected(frame.error());
    }
    if(frame->has_value()) {
      sink.frame(**std::move(frame));
    }
    return {};
  }
  double const elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - measurement.start).count();
  bool const waits = !receiving() && held_text(held, "trigger.source") != "free_run";
  sink.report(measurement.expected_s > 0 ? std::min(almost, elapsed_s / measurement.expected_s) : unknown,
              waits ? "waiting for trigger" : "measuring");
  std::this_thread::sleep_for(options.poll_interval);
  return {};
}

/** A single measurement starts again; a continuous one does anyway. */
void EsrDevice::abort_measurement() {
  if(pending.has_value()) {
    std::ignore = scpi.write("ABOR");
    armed = armed || pending->single;
    pending.reset();
  }
}

/** Leaves the instrument measuring as it was found. */
void EsrDevice::release() {
  abort_measurement();
  if(std::exchange(taken, false) && found_continuous) {
    std::ignore = scpi.write(init_command() + ":CONT ON");
  }
}

Frame EsrDevice::frame_of(std::string_view stream_id, WallTime start) const {
  Frame frame;
  frame.stream = stream_id;
  frame.settings_sequence = sequence;
  frame.time_start = start;
  frame.time = std::chrono::system_clock::now();
  Values const all = values();
  auto const shaping = [this](Id const &id) {
    auto const &table = tables.at(mode);
    return id == "mode" || id == "scan.ranges" ||
           std::ranges::any_of(table, [&id](Setting const &setting) { return setting.id == id && setting.shapes; });
  };
  std::ranges::copy_if(all, std::back_inserter(frame.provenance), [&shaping](auto const &entry) { return shaping(entry.first); });
  return frame;
}

/** FREQ:STAR and FREQ:STOP as held; nothing for a scan of ranges. */
std::optional<std::pair<double, double>> EsrDevice::held_window() const {
  if(receiving()) {
    return ranges_in_use || ranges.empty() ? std::nullopt : std::optional{std::pair{ranges.front().start_hz, ranges.front().stop_hz}};
  }
  if(!held.contains("sweep.start") || !held.contains("sweep.stop")) {
    return std::nullopt;
  }
  return std::pair{held_number(held, "sweep.start", 0), held_number(held, "sweep.stop", 0)};
}

/** Whether the reply to `CALC:UNIT:POW?` is the held unit; a unit never read is not asked. */
bool EsrDevice::unit_is(std::string_view reply) const {
  auto const found = held.find("unit.power");
  auto const &table = tables.at(mode);
  auto const setting = std::ranges::find(table, Id{"unit.power"}, &Setting::id);
  if(found == held.end() || setting == table.end()) {
    return true;
  }
  auto const now = device::scpi::value_of(*setting, reply);
  return now.has_value() && same_value(*now, found->second);
}

/** Nothing when the window or the unit was changed at the panel: the trace is not of the held axis and label. */
Result<std::optional<Frame>> EsrDevice::measured_frame(Pending const &measurement) {
  auto const window = held_window();
  bool const unit_known = held.contains("unit.power");
  std::string query{flag_queries};
  if(unit_known) {
    query += ";:CALC:UNIT:POW?";
  }
  if(window.has_value()) {
    query += ";:FREQ:STAR?;:FREQ:STOP?";
  } else if(ranges_in_use) {
    query += ";:SCAN:RANG:COUN?";
  }
  auto const status = ask(query);
  if(!status.has_value()) {
    return std::unexpected(status.error());
  }
  auto const registers = split(*status, ';');
  std::size_t next = 2;
  auto const reply = [&registers, &next] { return next < registers.size() ? registers[next++] : std::string_view{}; };
  bool same = !unit_known || unit_is(reply());
  if(window.has_value()) {
    same = same && parse_number(reply()) == window->first;
    same = same && parse_number(reply()) == window->second;
  } else if(ranges_in_use) {
    same = same && parse_number(reply()) == static_cast<double>(ranges.size());
  }
  if(!same) {
    look_due = true;
    armed = armed || measurement.single;
    return std::nullopt;
  }
  auto const shown = shown_traces();
  std::vector<std::vector<float>> traces;
  for(auto const trace : shown) {
    auto levels_of = ask_block(std::format("TRAC? TRACE{}", trace));
    if(!levels_of.has_value()) {
      return std::unexpected(levels_of.error());
    }
    if(levels_of->empty() || (!traces.empty() && levels_of->size() != traces.front().size())) {
      return fail(Code::device_error, std::format("trace {} has {} points", trace, levels_of->size()));
    }
    traces.push_back(*std::move(levels_of));
  }
  Frame frame = frame_of(receiving() ? "scan" : "spectrum", measurement.wall_start);
  frame.settings_sequence = measurement.sequence;
  flag(frame, registers);
  std::size_t const points = traces.front().size();
  if(receiving()) {
    auto axis = scan_axis(points);
    if(!axis.has_value()) {
      return std::unexpected(axis.error());
    }
    drop_repeated(*axis, traces);
    frame.x = Axis{.points = *std::move(axis), .unit = "Hz"};
  } else {
    bool const zero_span = held_number(held, "sweep.span", 0) == 0;
    frame.x = zero_span ? Axis{.points = Grid{.start = 0, .stop = held_number(held, "sweep_time", 0), .count = static_cast<std::uint32_t>(points)},
                               .unit = "s"}
                        : Axis{.points = Grid{.start = held_number(held, "sweep.start", 0),
                                              .stop = held_number(held, "sweep.stop", 0),
                                              .count = static_cast<std::uint32_t>(points)},
                               .unit = "Hz"};
  }
  for(auto const &[index, trace] : enumerate(traces)) {
    frame.channels.push_back(
        Channel{.id = std::format("trace[{}]", shown[static_cast<std::size_t>(index)]), .unit = unit(), .data = std::move(trace)});
  }
  return frame;
}

/** The ranges give it for even steps; else the instrument is asked, and one range alone is divided evenly. */
Result<std::vector<double>> EsrDevice::scan_axis(std::size_t points) {
  bool const from_table = held_text(held, "scan.method") == "stepped" && held_text(held, "scan.steps") == "linear" && ranges_in_use;
  if(from_table) {
    auto all = joined_axis(ranges);
    if(all.size() == points) {
      return all;
    }
    drop_repeated(all, {});
    if(all.size() == points) {
      return all;
    }
  }
  if(axis_sequence == sequence && asked_axis.size() == points) {
    return asked_axis;
  }
  auto asked = ask_list("TRAC:X? TRACE1");
  if(asked.has_value() && asked->size() == points) {
    asked_axis = *std::move(asked);
    axis_sequence = sequence;
    return asked_axis;
  }
  if(!asked.has_value() && asked.error().code != Code::device_error) {
    return std::unexpected(asked.error());
  }
  if(ranges.size() == 1 && held_text(held, "scan.steps") != "log" && ranges.front().start_hz < ranges.front().stop_hz) {
    asked_axis = between(ranges.front().start_hz, ranges.front().stop_hz, points);
    axis_sequence = sequence;
    return asked_axis;
  }
  return fail(Code::device_error, std::format("the scan has {} points, which are not those of its ranges", points));
}

Result<void> EsrDevice::read_level_frame(Sink &sink) {
  auto const wall = std::chrono::system_clock::now();
  std::chrono::duration<double> const time{std::clamp(held_number(held, "receiver.time", 0), 0.0, 100.0)};
  next_reading = std::chrono::steady_clock::now() + std::max(options.reading_interval, std::chrono::duration_cast<std::chrono::milliseconds>(time));
  auto const readings = ask_list("TRAC? SINGLE");
  auto const active = std::ranges::count_if(levels, [](std::string const &detector) { return detector != "off"; });
  if(!readings.has_value() && readings.error().code != Code::device_error) {
    return std::unexpected(readings.error());
  }
  if(!readings.has_value() || std::ssize(*readings) != active) {
    readings_refused = true;         // until a setting changes
    look_due = readings.has_value(); // another count: a detector may have been switched at the panel
    host.log(Level::warning,
             "esr: no readings of the receiver: " + (readings.has_value() ? std::format("{} levels", readings->size()) : readings.error().message));
    return {};
  }
  bool const unit_known = held.contains("unit.power");
  auto const status = ask(std::string{flag_queries} + (unit_known ? ";:CALC:UNIT:POW?" : ""));
  if(!status.has_value()) {
    return std::unexpected(status.error());
  }
  auto const registers = split(*status, ';');
  if(unit_known && (registers.size() < 3 || !unit_is(registers[2]))) {
    look_due = true;
    return {};
  }
  Frame frame = frame_of("level", wall);
  flag(frame, registers);
  for(auto const &[index, detector] : enumerate(levels)) {
    if(detector != "off") {
      frame.provenance.emplace_back(std::format("level[{}].detector", index + 1), detector);
    }
  }
  double const now_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - opened).count();
  frame.x = Axis{.points = Grid{.start = now_s, .stop = now_s, .count = 1}, .unit = "s"};
  frame.provenance.emplace_back("receiver.frequency", held_number(held, "receiver.frequency", 0));
  frame.provenance.emplace_back("receiver.rbw", held_number(held, "receiver.rbw", 0));
  for(auto const &[index, level] : enumerate(*readings)) {
    frame.channels.push_back(
        Channel{.id = std::format("level[{}]", index + 1), .unit = unit(), .data = std::vector<float>{static_cast<float>(level)}});
  }
  sink.frame(std::move(frame));
  return {};
}

} // namespace rfbench::plugins::esr
