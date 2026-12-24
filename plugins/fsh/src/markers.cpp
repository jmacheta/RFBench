// The actions of the fsh plugin: single_sweep and the three device marker results, each one synchronised sweep under
// marker 1 with the device put back as the action found it.

#include "fsh_internal.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace rfbench::plugins::fsh {

using namespace rfbench::device;
using namespace std::chrono_literals;

namespace {

// The five marker values a marker result action saves before it changes anything and puts back after it.
constexpr std::string_view marker_save_query =
    "CALC:MARK1:STAT?;:CALC:MARK1:COUN:STAT?;:CALC:MARK1:FUNC:NOIS:STAT?;:CALC:MARK1:FUNC:NDBD:STAT?;:CALC:MARK1:FUNC:NDBD?";
// The no-value sentinel the marker result queries answer when the FSH finds no value (99.1e+36), as the battery query
// does.
constexpr double marker_no_value = 9.9e37;
constexpr auto counter_reask_delay = std::chrono::milliseconds(500); // the count lands about 0.5 s after the sweep
// The values of the save line: the marker and the three function states and the N dB distance.
constexpr std::size_t marker_save_fields = 5;

// The number a marker result query answers: nothing inside a Result for the no-value sentinel, an error for text that
// is no number.
Result<std::optional<double>> parse_marker_number(std::string_view text) {
  auto const value = parse_number(text);
  if(!value.has_value()) {
    return std::unexpected(device_error("the marker result answers '" + std::string{text} + "'"));
  }
  if(*value > marker_no_value) {
    return std::optional<double>{};
  }
  return value;
}

// The two numbers of a marker result action: the frequency the marker goes to and, for ndb_down, the distance.
struct MarkerNumbers {
  double frequency_hz = 0;
  double distance_db = 0;
};

// The arguments of a marker result action: `frequency` a finite number, `db` (only `ndb_down`) a finite number; the
// error names the argument.
Result<void> parse_marker_arguments(Id const &action, Values const &arguments, MarkerNumbers &numbers) {
  auto const argument = [&](char const *name) -> Result<double> {
    auto const found = std::ranges::find_if(arguments, [&](auto const &entry) { return entry.first == name; });
    if(found == arguments.end()) {
      return std::unexpected(invalid(std::string{"the argument "} + name + " is missing"));
    }
    auto const number = as_number(found->second);
    if(!number.has_value() || !std::isfinite(*number)) {
      return std::unexpected(invalid(std::string{name} + ": a finite number is expected"));
    }
    return *number;
  };
  auto const frequency = argument("frequency");
  if(!frequency.has_value()) {
    return std::unexpected(frequency.error());
  }
  numbers.frequency_hz = *frequency;
  if(action == "ndb_down") {
    auto const distance = argument("db");
    if(!distance.has_value()) {
      return std::unexpected(distance.error());
    }
    numbers.distance_db = *distance;
  }
  return {};
}

// One parsed number as the action's result value: the no-value sentinel becomes a Value without a value.
Result<Value> one_value(Result<std::optional<double>> parsed) {
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  return parsed->has_value() ? Result<Value>{Value{**parsed}} : Result<Value>{Value{}};
}

// The three N dB down results: the two crossings from one reply and the bandwidth from the other.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the two views are different replies; every caller names them
Result<Values> parse_ndb_results(std::string_view crossings, std::string_view width) {
  auto const parts = split(crossings, ',');
  if(parts.size() != 2) {
    return std::unexpected(device_error("the N dB down reply holds '" + std::string{crossings} + "', not two crossings"));
  }
  auto const left = one_value(parse_marker_number(parts[0]));
  if(!left.has_value()) {
    return std::unexpected(left.error());
  }
  auto const right = one_value(parse_marker_number(parts[1]));
  if(!right.has_value()) {
    return std::unexpected(right.error());
  }
  auto const bandwidth = one_value(parse_marker_number(width));
  if(!bandwidth.has_value()) {
    return std::unexpected(bandwidth.error());
  }
  return Values{std::pair{Id{"left_frequency"}, *left}, std::pair{Id{"right_frequency"}, *right}, std::pair{Id{"bandwidth"}, *bandwidth}};
}

} // namespace

Result<Values> FshDevice::run(Id const &action, Values const &arguments, Progress &progress) {
  Current const current{*this, progress};
  if(mode == "network_analyzer" && (action == "frequency_counter" || action == "noise_marker" || action == "ndb_down")) {
    return std::unexpected(invalid("the device marker results need the analyzer mode")); // the actions are the spectrum analyzer's
  }
  if(trace.has_value()) { // a trace read in progress is finished first: its block would otherwise be overtaken
    if(auto const ok = hold_trace(progress); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if(auto const ok = settle(progress); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  if(action == "single_sweep") {
    armed = true;
    return Values{};
  }
  if(action == "frequency_counter" || action == "noise_marker" || action == "ndb_down") {
    return run_marker_action(action, arguments, progress);
  }
  return std::unexpected(Error{.code = Code::invalid_argument, .message = "fsh: no such action", .id = action});
}

// The five marker values of the save line; a field that is no 0 or 1, or no five values, is a device error.
Result<MarkerState> FshDevice::parse_marker_save(std::string_view reply) {
  auto const bad = [&](std::string const &why) { return std::unexpected(device_error(why + ": '" + std::string{reply} + "'")); };
  auto const parts = split(reply, ';');
  if(parts.size() != marker_save_fields) {
    return bad("the marker save reply has " + std::to_string(parts.size()) + " values, not 5");
  }
  std::array<bool, 4> flags{};
  for(std::size_t const field : iota(std::size_t{0}, flags.size())) {
    auto const value = parse_number(parts[field]);
    if(!value.has_value() || (*value != 0 && *value != 1)) {
      return bad("the marker save reply's field " + std::to_string(field + 1) + " is not 0 or 1");
    }
    flags[field] = *value != 0;
  }
  auto const distance = parse_number(parts[4]);
  if(!distance.has_value()) {
    return bad("field 5 of the marker save reply is no number");
  }
  return MarkerState{
      .marker = flags[0], .counter = flags[1], .noise = flags[2], .ndb = flags[3], .ndb_distance_db = *distance, .position_hz = std::nullopt};
}

// The device back as the action found it: the marker, the three function states and the N dB distance, then the sweep
// state — all unchecked, the action's own writes are the only ones the device keeps. The N dB distance goes before its
// state, as the switch-on does: the distance write leaves `STAT?` at 0, so the state write last restores the found
// state whatever the distance write does to it.
void FshDevice::restore_marker_state(MarkerState const &found, bool continuous_before) {
  std::ignore = scpi.write(std::string{"CALC:MARK1 "} + (found.marker ? "ON" : "OFF"));
  if(found.position_hz.has_value()) {
    std::ignore = scpi.write("CALC:MARK1:X " + std::format("{:.3f}", *found.position_hz));
  }
  std::ignore = scpi.write(std::string{"CALC:MARK1:COUN "} + (found.counter ? "ON" : "OFF"));
  std::ignore = scpi.write(std::string{"CALC:MARK1:FUNC:NOIS "} + (found.noise ? "ON" : "OFF"));
  std::ignore = scpi.write("CALC:MARK1:FUNC:NDBD " + std::format("{:g}", found.ndb_distance_db));
  std::ignore = scpi.write(std::string{"CALC:MARK1:FUNC:NDBD:STAT "} + (found.ndb ? "ON" : "OFF"));
  if(continuous_before) {
    std::ignore = scpi.write("INIT:CONT ON");
  }
}

// The sweep of a marker action synchronised to its end: *ESR? polled in slices with the stop checked between them, the
// progress reported every 200 ms, the wait for a signal trigger bounded only by the user, and the limit max(floor, 2 ×
// T) otherwise.
Result<void> FshDevice::wait_marker_sweep(Progress &progress) {
  bool const waiting = waits_for_trigger(settings.trigger_source);
  double const estimate_s = static_cast<double>(std::max<std::int64_t>(1, settings.sweep_count)) * (settings.sweep_time_s + sweep_overhead_s);
  double const limit_s = std::max(std::chrono::duration<double>(options.sweep_limit_floor).count(), 2 * estimate_s);
  auto const start = std::chrono::steady_clock::now();
  auto last_report = start;
  for(;;) {
    if(auto const ok = stopped(progress); !ok.has_value()) {
      return ok;
    }
    auto const esr = ask("*ESR?");
    if(!esr.has_value()) {
      return std::unexpected(esr.error());
    }
    auto const ended = operation_ended(*esr);
    if(!ended.has_value()) {
      return std::unexpected(ended.error());
    }
    if(*ended) {
      return {};
    }
    auto const now = std::chrono::steady_clock::now();
    auto const elapsed = std::chrono::duration<double>(now - start).count();
    if(!waiting && elapsed > limit_s) {
      return std::unexpected(Error{.code = Code::timeout, .message = "fsh: the measurement did not end in time", .id = ""});
    }
    if(now - last_report >= progress_interval) {
      last_report = now;
      progress.report(waiting ? std::numeric_limits<double>::quiet_NaN() : std::min(max_progress_fraction, elapsed / estimate_s),
                      waiting ? "waiting for trigger" : "sweep");
    }
    std::this_thread::sleep_for(options.poll_interval);
  }
}

// The result queries of a marker action, each one safe in the state the sweep just left the device in: the counter's
// count asked once more after 500 ms when the first answer is the sentinel, the two N dB crossings from one reply and
// the bandwidth from the other.
Result<Values> FshDevice::read_marker_results(Id const &action, Progress &progress) {
  if(action == "frequency_counter") {
    auto const count = ask("CALC:MARK1:COUN:FREQ?");
    if(!count.has_value()) {
      return std::unexpected(count.error());
    }
    auto number = parse_marker_number(*count);
    if(number.has_value() && !number->has_value()) { // the sentinel: the count lands about 0.5 s later, asked once more
      if(auto const ok = wait_for(progress, counter_reask_delay); !ok.has_value()) {
        return std::unexpected(ok.error());
      }
      auto const again = ask("CALC:MARK1:COUN:FREQ?");
      if(!again.has_value()) {
        return std::unexpected(again.error());
      }
      number = parse_marker_number(*again);
    }
    if(!number.has_value()) {
      return std::unexpected(number.error());
    }
    return Values{std::pair{Id{"frequency"}, number->has_value() ? Value{**number} : Value{}}};
  }
  if(action == "noise_marker") {
    auto const noise = ask("CALC:MARK1:FUNC:NOIS:RES?");
    if(!noise.has_value()) {
      return std::unexpected(noise.error());
    }
    auto const value = one_value(parse_marker_number(*noise));
    if(!value.has_value()) {
      return std::unexpected(value.error());
    }
    return Values{std::pair{Id{"noise"}, *value}};
  }
  auto const crossings = ask("CALC:MARK1:FUNC:NDBD:FREQ?");
  if(!crossings.has_value()) {
    return std::unexpected(crossings.error());
  }
  auto const width = ask("CALC:MARK1:FUNC:NDBD:RES?");
  if(!width.has_value()) {
    return std::unexpected(width.error());
  }
  return parse_ndb_results(*crossings, *width);
}

// One marker result action: the arguments checked, the marker state saved, the function on, one sweep synchronised to
// its end under marker 1, the result read and the device put back as the action found it.
Result<Values> FshDevice::run_marker_action(Id const &action, Values const &arguments, Progress &progress) {
  MarkerNumbers numbers;
  if(auto const parsed = parse_marker_arguments(action, arguments, numbers); !parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if(settings.span_hz == 0) { // in zero span CALC:MARK1:X takes seconds, not Hz, and the plugin does not convert
    return std::unexpected(invalid("the marker actions need a frequency window"));
  }
  if(pending.has_value()) { // a pending single measurement is dropped, as a shapes_data write drops it
    if(auto const aborted = send("ABOR"); !aborted.has_value()) {
      return std::unexpected(aborted.error());
    }
    pending.reset();
    awaiting = Await::none;
    reply.reset();
  }
  auto const save = ask(marker_save_query);
  if(!save.has_value()) {
    return std::unexpected(save.error());
  }
  auto const found = parse_marker_save(*save);
  if(!found.has_value()) {
    return std::unexpected(found.error());
  }
  MarkerState saved = *found;
  if(saved.marker) { // the action moves marker 1: a marker that was on goes back where it stood
    auto const position = ask("CALC:MARK1:X?");
    if(!position.has_value()) {
      return std::unexpected(position.error());
    }
    saved.position_hz = parse_number(*position);
    if(!saved.position_hz.has_value()) {
      return std::unexpected(device_error("the marker position is no number: '" + *position + "'"));
    }
  }
  bool const continuous_before = continuous;
  auto const restore_and_fail = [&](Error const &error) -> Result<Values> {
    restore_marker_state(saved, continuous_before);
    return std::unexpected(error);
  };
  if(auto const marker_on = send("CALC:MARK1 ON"); !marker_on.has_value()) {
    return restore_and_fail(marker_on.error());
  }
  if(auto const placed = send("CALC:MARK1:X " + std::format("{:.3f}", numbers.frequency_hz)); !placed.has_value()) {
    return restore_and_fail(placed.error());
  }
  Result<void> turned_on;
  if(action == "ndb_down") {
    // The distance write alone leaves the state at 0: the distance first, then the switch on.
    turned_on = send("CALC:MARK1:FUNC:NDBD " + std::format("{:g}", numbers.distance_db));
    if(turned_on.has_value()) {
      turned_on = send("CALC:MARK1:FUNC:NDBD:STAT ON");
    }
  } else {
    turned_on = send(action == "frequency_counter" ? "CALC:MARK1:COUN ON" : "CALC:MARK1:FUNC:NOIS ON");
  }
  if(!turned_on.has_value()) {
    return restore_and_fail(turned_on.error());
  }
  if(continuous_before) {
    std::ignore = scpi.write("INIT:CONT OFF"); // the sweep of the action is a single measurement
  }
  std::ignore = scpi.write("*CLS;:INIT;*OPC");
  if(auto const swept = wait_marker_sweep(progress); !swept.has_value()) {
    if(swept.error().code == Code::cancelled || swept.error().code == Code::timeout) {
      std::ignore = scpi.write("ABOR"); // the running sweep ends with the call
    }
    return restore_and_fail(swept.error());
  }
  auto results = read_marker_results(action, progress);
  restore_marker_state(saved, continuous_before);
  if(!results.has_value()) {
    return std::unexpected(results.error());
  }
  return results;
}

} // namespace rfbench::plugins::fsh
