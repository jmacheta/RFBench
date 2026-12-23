// The commands of a write of the fsh plugin: the window the write ends with and the SCPI commands in their order.

#include "fsh_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rfbench::plugins::fsh {

using namespace rfbench::device;

namespace {

constexpr double min_span_hz = 10; // the smallest span the FSH accepts

// One command with the entries that asked for it; a command no accepted entry asked for is not sent.
void add_command(std::vector<WriteCommand> &commands, WriteState const &state, std::string text, std::initializer_list<char const *> ids,
                 int transducer = -1, bool is_select = false) {
  WriteCommand command{.text = std::move(text), .entries = {}, .transducer = transducer, .is_select = is_select};
  for(auto const *id : ids) {
    if(state.valid.contains(id)) {
      command.entries.push_back(state.valid.at(id));
    }
  }
  if(!command.entries.empty()) {
    commands.push_back(std::move(command));
  }
}

// One setting and its command: the entry's argument follows `command`, ON or OFF for a flag, the name `names` holds for
// a choice (the choice itself without a table), a number as `pattern` writes it. `only` keeps the row to one value of a
// flag, for a command whose place depends on it.
// NOLINTBEGIN(readability-redundant-member-init): the initializers let a row name only what it has, without a warning
struct Row {
  char const *id;
  std::string_view command;
  std::string_view pattern = {};
  std::span<std::pair<std::string_view, std::string_view> const> names = {};
  std::optional<bool> only = {};
};
// NOLINTEND(readability-redundant-member-init)

// The spectrum analyzer's settings in the order they are sent: those before the window, then those after it. The offset
// goes before the window: with an offset set, FREQ:CENT lands the measurement center at what is written.
constexpr auto before_window = std::to_array<Row>({
    {.id = "unit.power", .command = "UNIT:POW "},
    {.id = "freq.offset", .command = "FREQ:OFFS ", .pattern = "{:.3f}"},
    {.id = "sweep.center_step", .command = "FREQ:CENT:STEP ", .pattern = "{:.3f}"},
});
constexpr auto after_window = std::to_array<Row>({
    {.id = "rbw.auto", .command = "BAND:AUTO "},
    {.id = "rbw", .command = "BAND ", .pattern = "{:.0f}"},
    {.id = "vbw.auto", .command = "BAND:VID:AUTO "},
    {.id = "vbw", .command = "BAND:VID ", .pattern = "{:.0f}"},
    {.id = "trace[1].mode", .command = "DISP:TRAC:MODE ", .names = trace_modes},
    {.id = "trace[1].average_count", .command = "SWE:COUN ", .pattern = "{:.0f}"},
    {.id = "detector", .command = "DET ", .names = detectors},
    {.id = "attenuation.auto", .command = "INP:ATT:AUTO ", .only = true},
    {.id = "ref_level.offset", .command = "DISP:TRAC:Y:RLEV:OFFS ", .pattern = "{:g}"},
    {.id = "ref_level", .command = "DISP:TRAC:Y:RLEV ", .pattern = "{:g}"},
    {.id = "display.range", .command = "DISP:TRAC:Y ", .pattern = "{:g}"},
    {.id = "display.scale", .command = "DISP:TRAC:Y:SPAC ", .names = display_scales},
    {.id = "display.ref_position", .command = "DISP:TRAC:Y:RPOS ", .pattern = "{:g}"},
    {.id = "attenuation.auto", .command = "INP:ATT:AUTO ", .only = false},
    {.id = "attenuation", .command = "INP:ATT ", .pattern = "{:g}"},
    {.id = "preamp", .command = "INP:GAIN:STAT "},
    {.id = "sweep_time.auto", .command = "SWE:TIME:AUTO "},
    {.id = "sweep_time", .command = "SWE:TIME ", .pattern = "{:g}"},
    {.id = "input_impedance", .command = "INP:IMP ", .pattern = "{:g}"},
    {.id = "trigger.source", .command = "TRIG:SOUR ", .names = trigger_sources},
    {.id = "trigger.level", .command = "TRIG:LEV:VID ", .pattern = "{:g}"},
    {.id = "trigger.slope", .command = "TRIG:SLOP ", .names = trigger_slopes},
    {.id = "clock.source", .command = "ROSC:SOUR ", .names = reference_sources},
    {.id = "gps.receiver", .command = "SYST:POS:GPS "},
});
// The network analyzer's: the level first, so that a lower level holds before anything else restarts a sweep.
constexpr auto nan_before_window = std::to_array<Row>({
    {.id = "generator.level", .command = "SOUR:TG:POW ", .pattern = "{:g}"},
});
constexpr auto nan_after_window = std::to_array<Row>({
    {.id = "if_bandwidth", .command = "BAND ", .pattern = "{:.0f}"},
    {.id = "s_parameters.select", .command = "MEAS:FUNC:SEL ", .names = nan_selects},
});

// The commands of the rows whose entry the write accepted; validation left only values of the row's kind.
void add_rows(std::vector<WriteCommand> &commands, std::span<Row const> rows, Values const &changes, WriteState const &state) {
  for(Row const &row : rows) {
    if(!state.valid.contains(row.id)) {
      continue;
    }
    Value const &value = changes[state.valid.at(row.id)].second;
    std::string argument;
    if(auto const *flag = std::get_if<bool>(&value); flag != nullptr) {
      if(row.only.has_value() && *row.only != *flag) {
        continue;
      }
      argument = *flag ? "ON" : "OFF";
    } else if(auto const *name = std::get_if<std::string>(&value); name != nullptr) {
      argument = find_scpi(row.names, *name).value_or(*name);
    } else {
      double const number = as_number(value).value_or(0);
      argument = std::vformat(row.pattern, std::make_format_args(number));
    }
    add_command(commands, state, std::string{row.command} + argument, {row.id});
  }
}

} // namespace

// The window the entries of a write end with: they act in request order on the center and span of the last settings
// query — the network analyzer mode's of fields 1–2. An edge entry that would leave the span negative collapses the
// window onto the written edge; a negative sweep.span rejects every window entry, there is no edge to keep.
WindowPlan FshDevice::plan_window(Values const &changes, WriteState const &state, bool nan) const {
  WindowPlan plan{};
  plan.center = nan ? nan_settings.center_hz : settings.center_hz; // the window the device holds now seeds the candidate
  plan.span = nan ? nan_settings.span_hz : settings.span_hz;
  for(auto const &[entry_index, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
    auto const &id = entry.first;
    if(!state.valid.contains(id) || state.valid.at(id) != index ||
       !(id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span")) {
      continue;
    }
    plan.entries.push_back(index);
    auto const wanted_number = as_number(entry.second);
    if(!wanted_number.has_value()) {
      continue; // unreachable: the entry passed validation, and a window entry is a finite number
    }
    double const wanted = wanted_number.value();
    double const start = plan.center - (plan.span / 2);
    double const stop = plan.center + (plan.span / 2);
    if(id == "sweep.start") {
      if(wanted > stop) { // the written edge wins, the other edge moves toward it
        plan.span = min_span_hz;
        plan.center = wanted + (min_span_hz / 2);
        plan.coerced = true;
      } else {
        plan.span = stop - wanted;
        plan.center = (wanted + stop) / 2;
        plan.coerced = false; // a later edge entry that lands as written ends the collapse
      }
    } else if(id == "sweep.stop") {
      if(wanted < start) {
        plan.span = min_span_hz;
        plan.center = wanted - (min_span_hz / 2);
        plan.coerced = true;
      } else {
        plan.coerced = false; // a later edge entry that lands as written ends the collapse
        plan.span = wanted - start;
        plan.center = (start + wanted) / 2;
      }
    } else if(id == "sweep.center") {
      plan.center = wanted;
    } else {
      if(wanted < 0) {
        plan.rejected = true;
      }
      plan.span = wanted;
    }
  }
  return plan;
}

// The transducer commands: SELect before the state whatever the request order, and both before unit.power — a
// field-strength factor moved the axis when it is switched on.
void FshDevice::add_transducer_commands(Values const &changes, WriteState const &state, std::vector<WriteCommand> &commands) {
  for(int const slot : {0, 1}) {
    std::string const number = std::to_string(slot + 1);
    std::string const id = "correction.transducer[" + number + "]";
    auto const select = id + ".select";
    auto const state_id = id + ".state";
    if(state.valid.contains(select)) {
      add_command(commands, state, "CORR:TRAN" + number + ":SEL '" + std::get<std::string>(changes[state.valid.at(select)].second) + "'",
                  {select.c_str()}, slot, true);
    }
    if(state.valid.contains(state_id)) {
      add_command(commands, state, "CORR:TRAN" + number + (std::get<bool>(changes[state.valid.at(state_id)].second) ? " ON" : " OFF"),
                  {state_id.c_str()}, slot);
    }
  }
}

// The window of a network analyzer write. The edges go in the order that keeps the start below the stop at every point:
// FREQ:STOP first when the new start is not below the old stop, else FREQ:STAR; only the edges that move are sent.
void FshDevice::add_nan_window_commands(WriteState const &state, WindowPlan const &window, std::vector<WriteCommand> &commands) const {
  double const new_start = window.center - (window.span / 2);
  double const new_stop = window.center + (window.span / 2);
  double const old_start = nan_settings.center_hz - (nan_settings.span_hz / 2);
  double const old_stop = nan_settings.center_hz + (nan_settings.span_hz / 2);
  auto const moved = [](double first, double second) { return std::abs(first - second) > value_tolerance_abs; };
  auto const stop_first = new_start >= old_stop;
  auto const add = [&](char const *command, double edge) {
    add_command(commands, state, command + std::format("{:.0f}", edge), {"sweep.start", "sweep.stop"});
  };
  if(stop_first && moved(new_stop, old_stop)) {
    add("FREQ:STOP ", new_stop);
  }
  if(moved(new_start, old_start)) {
    add("FREQ:STAR ", new_start);
  }
  if(!stop_first && moved(new_stop, old_stop)) {
    add("FREQ:STOP ", new_stop);
  }
}

// The commands of a write in their order, each belonging to the entries that asked for it.
std::vector<WriteCommand> FshDevice::plan_commands(Values const &changes, WriteState const &state, WindowPlan const &window, bool nan) const {
  std::vector<WriteCommand> commands;
  bool const windowed = !window.rejected && !window.entries.empty();
  if(nan) {
    add_rows(commands, nan_before_window, changes, state);
    if(windowed) {
      add_nan_window_commands(state, window, commands);
    }
    add_rows(commands, nan_after_window, changes, state);
    return commands;
  }
  add_transducer_commands(changes, state, commands);
  add_rows(commands, before_window, changes, state);
  if(windowed) {
    // The window parameters are the frequency-domain setters (the manual lists FREQ:SPAN under SWEep), and the
    // instrument prints no FREQ:MODE to read: the write puts it in the mode it needs.
    add_command(commands, state, "FREQ:MODE SWE", {"sweep.start", "sweep.stop", "sweep.span", "sweep.center"});
    add_command(commands, state, "FREQ:SPAN " + std::format("{:.3f}", window.span), {"sweep.start", "sweep.stop", "sweep.span"});
    add_command(commands, state, "FREQ:CENT " + std::format("{:.3f}", window.center), {"sweep.start", "sweep.stop", "sweep.center"});
  }
  add_rows(commands, after_window, changes, state);
  return commands;
}

} // namespace rfbench::plugins::fsh
