// The write and its report of the fsh plugin (doc/plugins/fsh.md §2c, device model §4.2): the validation of the
// entries, the window plan, the commands in their order, their sending, the transducer read-back and the values the
// report carries.

#include "fsh_internal.hpp"

#include <algorithm>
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

constexpr double min_span_hz = 10; // the smallest span the FSH accepts (§2c, bench 2026-12-11)
// Numbers are equal when |a - b| <= 1e-6 + 1e-9 |a| (§2c).
constexpr double value_tolerance_abs = 1e-6;
constexpr double value_tolerance_rel = 1e-9;

// Whether the requested and the read-back value are the same (§2c): numbers within their tolerance, others equal.
bool same_value(Value const &requested, Value const &read_back) {
  auto const requested_number = real_of(requested);
  auto const read_back_number = real_of(read_back);
  if (requested_number.has_value() && read_back_number.has_value() && requested.index() == read_back.index()) {
    return std::abs(*requested_number - *read_back_number) <=
           value_tolerance_abs + (value_tolerance_rel * std::abs(*requested_number));
  }
  return value_equals(requested, read_back);
}

// The empty message when `text` is one of the table's ids, else `id` with the message (fsh.md §2c, §4).
template <class Table>
std::string check_choice(Id const &id, std::string const *text, Table const &table, std::string_view message) {
  return text != nullptr && find_scpi(table, *text).has_value() ? "" : std::string{id} + ": " + std::string{message};
}

// One command with the entries that asked for it; a command no accepted entry asked for is not sent (§2c).
void add_command(std::vector<WriteCommand> &commands, WriteState const &state, std::string text,
                 std::initializer_list<char const *> ids, int transducer = -1, bool is_select = false) {
  WriteCommand command{.text = std::move(text), .entries = {}, .transducer = transducer, .is_select = is_select};
  for (auto const *id : ids) {
    if (state.valid.contains(id)) {
      command.entries.push_back(state.valid.at(id));
    }
  }
  if (!command.entries.empty()) {
    commands.push_back(std::move(command));
  }
}

// The read-back query of §2c and the slots it covers: STAT? of every written transducer, UNIT? after a .select
// entry, in one line (safe: a factor is selected then).
struct TransducerReadBack {
  std::string query;
  std::vector<std::size_t> slots;
};

// The target mode of a write: a written mode entry decides, else the copy the plugin holds (§2c).
bool target_is_nan(Values const &changes, std::string const &mode) {
  for (auto const &entry : changes) {
    if (entry.first != Id{"mode"}) {
      continue;
    }
    auto const *text = std::get_if<std::string>(&entry.second);
    if (text == nullptr || (*text != "analyzer" && *text != "network_analyzer")) {
      continue; // a value the plugin cannot enter is rejected; the copy's mode decides the rest (§2c)
    }
    return *text == "network_analyzer";
  }
  return mode == "network_analyzer";
}

TransducerReadBack transducer_read_back(WriteState const &state) {
  TransducerReadBack read_back;
  for (std::size_t const slot : iota(std::size_t{0}, transducer_count)) {
    if (!state.select_sent[slot] && !state.state_sent[slot]) {
      continue;
    }
    read_back.slots.push_back(slot);
    if (!read_back.query.empty()) {
      read_back.query += ";:"; // the separator of the settings query: a bare `;` drops the query that follows (fsh.md §3)
    }
    read_back.query += std::string{slot == 0 ? "CORR:TRAN1:STAT?" : "CORR:TRAN2:STAT?"};
    if (state.select_sent[slot]) {
      read_back.query += ";:" + std::string{slot == 0 ? "CORR:TRAN1:UNIT?" : "CORR:TRAN2:UNIT?"};
    }
  }
  return read_back;
}

} // namespace

// What is wrong with a requested value, "" when nothing (fsh.md §2c). `write_selects` and `state_write` describe the
// rest of the write: a `.state` entry whose factor the same write selects first, and a `unit.power` entry whose
// transducer the write switches — the axis may move, so its unit goes against the manual's list. `nan` validates the
// entry against the network analyzer mode's schema, the write's target mode (§2c).
std::string FshDevice::check_entry(Id const &id, Value const &value, bool write_selects, bool state_write, bool nan) const {
  if (nan) {
    return check_nan_entry(id, value);
  }
  static std::set<std::string_view> const reals{"sweep.start", "sweep.stop", "sweep.center", "sweep.span", "rbw", "vbw",
                                                "ref_level", "ref_level.offset", "display.range", "attenuation", "sweep_time",
                                                "input_impedance", "freq.offset", "sweep.center_step", "display.ref_position",
                                                "trigger.level"};
  static std::set<std::string_view> const flags{"rbw.auto", "vbw.auto", "attenuation.auto", "preamp", "sweep_time.auto", "continuous", "gps.receiver"};
  if (id == "options" || id == "power_source" || id == "battery_percent" || id == "gps.correction" ||
      id.starts_with("position.")) {
    return id + " is read-only";
  }
  if (id == "if_bandwidth" || id == "generator.level" || id == "s_parameters.select" || id == "calibration.active") {
    return id + ": the analyzer mode does not offer it"; // the network analyzer mode's ids, §2c's Mode bullet
  }
  if (id.starts_with("correction.transducer")) {
    return check_transducer_entry(id, value, write_selects);
  }
  if (reals.contains(id)) {
    auto const number = real_of(value);
    if (!number.has_value()) {
      return id + ": a number is expected";
    }
    return std::isfinite(*number) ? "" : id + ": the number is not finite";
  }
  if (flags.contains(id)) {
    return std::holds_alternative<bool>(value) ? "" : id + ": true or false is expected";
  }
  if (id == "sweep.points") {
    auto const *whole = std::get_if<std::int64_t>(&value);
    if (whole == nullptr) {
      return id + ": a whole number is expected";
    }
    return *whole == trace_points ? "" : id + ": the FSH sweeps 631 points";
  }
  if (id == "trace[1].average_count") {
    return std::holds_alternative<std::int64_t>(value) ? "" : id + ": a whole number is expected";
  }
  return check_choice_entry(id, value, state_write);
}

// The check of a transducer entry: the `.unit` is read-only, the `.state` needs a selected factor unless the same
// write selects one, and the `.select` needs a name the catalog holds (fsh.md §3).
std::string FshDevice::check_transducer_entry(Id const &id, Value const &value, bool write_selects) const {
  auto const slot = id.starts_with("correction.transducer[1]") ? std::size_t{0} : std::size_t{1};
  if (id.ends_with(".unit")) {
    return id + " is read-only";
  }
  if (id.ends_with(".state")) {
    if (!std::holds_alternative<bool>(value)) {
      return id + ": true or false is expected";
    }
    // The plugin sends no transducer command while no factor is selected: the instrument answers the state queries
    // with an execution error there and hangs the connection (fsh.md §3).
    return transducers[slot].select.empty() && !write_selects ? id + ": no factor is selected; select one first" : "";
  }
  auto const *text = std::get_if<std::string>(&value);
  if (text == nullptr) {
    return id + ": a factor name is expected";
  }
  return holds_factor(slot, *text) ? "" : id + ": not a factor the FSH holds";
}

// The check of an entry in the network analyzer mode (fsh.md §2c, §4): only the mode's ids are offered, everything
// else is rejected with the mode's message.
std::string FshDevice::check_nan_entry(Id const &id, Value const &value) {
  auto const *text = std::get_if<std::string>(&value);
  if (id == "mode") {
    if (text == nullptr || (*text != "analyzer" && *text != "network_analyzer" && *text != "other")) {
      return id + ": analyzer, network_analyzer or other is expected";
    }
    return *text == "other" ? id + ": only the analyzer and the network analyzer modes can be entered" : "";
  }
  if (id == "options" || id == "power_source" || id == "battery_percent" || id == "calibration.active") {
    return id + " is read-only";
  }
  if (id == "s_parameters.select") {
    return check_choice(id, text, nan_selects, "not one of the S-parameter selections");
  }
  if (id == "sweep.start" || id == "sweep.stop" || id == "if_bandwidth" || id == "generator.level") {
    auto const number = real_of(value);
    if (!number.has_value()) {
      return id + ": a number is expected";
    }
    return std::isfinite(*number) ? "" : id + ": the number is not finite";
  }
  if (id == "sweep.points") {
    auto const *whole = std::get_if<std::int64_t>(&value);
    if (whole == nullptr) {
      return id + ": a whole number is expected";
    }
    return *whole == trace_points ? "" : id + ": the FSH sweeps 631 points";
  }
  if (id == "continuous") {
    return std::holds_alternative<bool>(value) ? "" : id + ": true or false is expected";
  }
  return id + ": the network analyzer mode does not offer it";
}

// The check of the choice entries: the mode, the table-backed choices and the unit (fsh.md §2c, §3, §4).
std::string FshDevice::check_choice_entry(Id const &id, Value const &value, bool state_write) const {
  auto const *text = std::get_if<std::string>(&value);
  if (id == "mode") {
    if (text == nullptr || (*text != "analyzer" && *text != "network_analyzer" && *text != "other")) {
      return id + ": analyzer, network_analyzer or other is expected";
    }
    return *text == "other" ? id + ": only the analyzer and the network analyzer modes can be entered" : "";
  }
  if (id == "detector") {
    return check_choice(id, text, detectors, "not one of the detectors");
  }
  if (id == "trace[1].mode") {
    return check_choice(id, text, trace_modes, "not one of the trace modes");
  }
  if (id == "trigger.source") {
    return check_choice(id, text, trigger_sources, "not one of the trigger sources");
  }
  if (id == "trigger.slope") {
    return check_choice(id, text, trigger_slopes, "not one of the trigger slopes");
  }
  if (id == "clock.source") {
    return check_choice(id, text, reference_sources, "not one of the reference sources");
  }
  if (id == "display.scale") {
    return check_choice(id, text, display_scales, "not one of the Y scales");
  }
  if (id == "unit.power") {
    if (state_write) {
      // The write switches a transducer and the axis may move to its unit, so the manual's whole list goes and the
      // instrument refuses what its final state does not accept (§2c, fsh.md §3).
      return text != nullptr && find_name(units, *text).has_value() ? "" : id + ": not one of the units";
    }
    auto const allowed = unit_names();
    return text != nullptr && std::ranges::find(allowed, *text) != allowed.end() ? "" : id + ": not one of the units";
  }
  return id + ": no such parameter";
}

// The entries the plugin accepts, in request order, against the target mode's schema. A `.state` entry is validated
// after the selections it may need, so it waits in `deferred` (§2c).
void FshDevice::validate_entries(Values const &changes, WriteState &state, bool state_write, bool nan) const {
  std::vector<std::size_t> deferred;
  for (auto const &[entry_index, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
    auto const &[id, value] = entry;
    if (!nan && id.starts_with("correction.transducer") && id.ends_with(".state")) {
      deferred.push_back(index);
      state.results.push_back(WriteResult{.id = id, .outcome = Outcome::applied, .value = Value{}, .message = ""}); // the placeholder; the pass below sets it
      continue;
    }
    auto const problem = check_entry(id, value, false, state_write, nan);
    state.results.push_back(WriteResult{.id = id, .outcome = problem.empty() ? Outcome::applied : Outcome::rejected,
                                        .value = Value{}, .message = problem});
    if (problem.empty()) {
      state.valid[id] = index;
    }
  }
  for (std::size_t const index : deferred) {
    auto const &[id, value] = changes[index];
    auto const select_id =
        "correction.transducer[" + std::to_string(id.starts_with("correction.transducer[1]") ? 1 : 2) + "].select";
    auto const problem = check_entry(id, value, state.valid.contains(select_id), false, nan);
    state.results[index] = WriteResult{.id = id, .outcome = problem.empty() ? Outcome::applied : Outcome::rejected,
                                       .value = Value{}, .message = problem};
    if (problem.empty()) {
      state.valid[id] = index;
    }
  }
}

// The window the entries of a write end with: they act in request order on the center and span of the last settings
// query — the network analyzer mode's of fields 1–2 (§2c). An edge entry that would leave the span negative collapses
// the window onto the written edge; a negative sweep.span rejects every window entry, there is no edge to keep.
WindowPlan FshDevice::plan_window(Values const &changes, WriteState const &state, bool nan) const {
  WindowPlan plan{};
  plan.center = nan ? nan_settings.center_hz : settings.center_hz; // the window the device holds now seeds the candidate
  plan.span = nan ? nan_settings.span_hz : settings.span_hz;
  for (auto const &[entry_index, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
    auto const &id = entry.first;
    if (!state.valid.contains(id) || state.valid.at(id) != index ||
        !(id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span")) {
      continue;
    }
    plan.entries.push_back(index);
    auto const wanted_number = real_of(entry.second);
    if (!wanted_number.has_value()) {
      continue; // unreachable: the entry passed validation, and a window entry is a finite number
    }
    double const wanted = wanted_number.value();
    double const start = plan.center - (plan.span / 2);
    double const stop = plan.center + (plan.span / 2);
    if (id == "sweep.start") {
      if (wanted > stop) { // the written edge wins, the other edge moves toward it (§2c)
        plan.span = min_span_hz;
        plan.center = wanted + (min_span_hz / 2);
        plan.coerced = true;
      } else {
        plan.span = stop - wanted;
        plan.center = (wanted + stop) / 2;
        plan.coerced = false; // a later edge entry that lands as written ends the collapse
      }
    } else if (id == "sweep.stop") {
      if (wanted < start) {
        plan.span = min_span_hz;
        plan.center = wanted - (min_span_hz / 2);
        plan.coerced = true;
      } else {
        plan.coerced = false; // a later edge entry that lands as written ends the collapse
        plan.span = wanted - start;
        plan.center = (start + wanted) / 2;
      }
    } else if (id == "sweep.center") {
      plan.center = wanted;
    } else {
      if (wanted < 0) {
        plan.rejected = true;
      }
      plan.span = wanted;
    }
  }
  return plan;
}

// The transducer commands of §2c position (2): SELect before the state whatever the request order, and both before
// unit.power — a field-strength factor moved the axis when it is switched on (§3).
void FshDevice::add_transducer_commands(Values const &changes, WriteState const &state,
                                        std::vector<WriteCommand> &commands) {
  auto const has = [&](char const *id) { return state.valid.contains(id); };
  auto const entry = [&](char const *id) -> Value const & { return changes[state.valid.at(id)].second; };
  auto const on_off = [&](char const *id) { return std::get<bool>(entry(id)) ? "ON" : "OFF"; };
  auto const add = [&](std::string text, std::initializer_list<char const *> ids, int transducer = -1,
                       bool is_select = false) {
    add_command(commands, state, std::move(text), ids, transducer, is_select);
  };
  if (has("correction.transducer[1].select")) {
    add("CORR:TRAN1:SEL '" + std::get<std::string>(entry("correction.transducer[1].select")) + "'",
        {"correction.transducer[1].select"}, 0, true);
  }
  if (has("correction.transducer[1].state")) {
    add(std::string{"CORR:TRAN1 "} + on_off("correction.transducer[1].state"), {"correction.transducer[1].state"}, 0);
  }
  if (has("correction.transducer[2].select")) {
    add("CORR:TRAN2:SEL '" + std::get<std::string>(entry("correction.transducer[2].select")) + "'",
        {"correction.transducer[2].select"}, 1, true);
  }
  if (has("correction.transducer[2].state")) {
    add(std::string{"CORR:TRAN2 "} + on_off("correction.transducer[2].state"), {"correction.transducer[2].state"}, 1);
  }
}

// The commands of a network analyzer write (§2c): the level first, so that a lower level holds before anything else
// restarts a sweep (v1), then the window, the IF bandwidth and the selection.
std::vector<WriteCommand> FshDevice::plan_nan_commands(Values const &changes, WriteState const &state,
                                                       WindowPlan const &window) const {
  auto const has = [&](char const *id) { return state.valid.contains(id); };
  auto const entry = [&](char const *id) -> Value const & { return changes[state.valid.at(id)].second; };
  auto const number = [&](char const *id) { return *real_of(entry(id)); };
  std::vector<WriteCommand> commands;
  auto const add = [&](std::string text, std::initializer_list<char const *> ids) {
    add_command(commands, state, std::move(text), ids);
  };
  if (has("generator.level")) {
    add("SOUR:TG:POW " + format("%g", number("generator.level")), {"generator.level"});
  }
  if (!window.rejected && !window.entries.empty()) {
    // The edges go in the order that keeps the start below the stop at every point: FREQ:STOP first when the new
    // start is not below the old stop, else FREQ:STAR (v1); only the edges that move are sent.
    double const new_start = window.center - (window.span / 2);
    double const new_stop = window.center + (window.span / 2);
    double const old_start = nan_settings.center_hz - (nan_settings.span_hz / 2);
    double const old_stop = nan_settings.center_hz + (nan_settings.span_hz / 2);
    auto const moved = [](double first, double second) { return std::abs(first - second) > value_tolerance_abs; };
    auto const stop_first = new_start >= old_stop;
    if (stop_first && moved(new_stop, old_stop)) {
      add("FREQ:STOP " + format("%.0f", new_stop), {"sweep.start", "sweep.stop"});
    }
    if (moved(new_start, old_start)) {
      add("FREQ:STAR " + format("%.0f", new_start), {"sweep.start", "sweep.stop"});
    }
    if (!stop_first && moved(new_stop, old_stop)) {
      add("FREQ:STOP " + format("%.0f", new_stop), {"sweep.start", "sweep.stop"});
    }
  }
  if (has("if_bandwidth")) {
    add("BAND " + format("%.0f", number("if_bandwidth")), {"if_bandwidth"});
  }
  if (has("s_parameters.select")) {
    // The choice spells its command through the table of its names (§2c); validation accepted the name, the
    // value_or is a guard for that, no path reaches it.
    auto const &name = std::get<std::string>(entry("s_parameters.select"));
    add("MEAS:FUNC:SEL " + std::string{find_scpi(nan_selects, name).value_or(name)}, {"s_parameters.select"});
  }
  return commands;
}

// The commands of a spectrum analyzer write in the order of §2c, each belonging to the entries that asked for it.
std::vector<WriteCommand> FshDevice::plan_commands(Values const &changes, WriteState const &state,
                                                    WindowPlan const &window, bool nan) const {
  auto const has = [&](char const *id) { return state.valid.contains(id); };
  auto const entry = [&](char const *id) -> Value const & { return changes[state.valid.at(id)].second; };
  auto const number = [&](char const *id) { return *real_of(entry(id)); };
  auto const flag = [&](char const *id) { return std::get<bool>(entry(id)); };
  auto const on_off = [&](char const *id) { return flag(id) ? "ON" : "OFF"; };
  std::vector<WriteCommand> commands;
  auto const add = [&](std::string text, std::initializer_list<char const *> ids, int transducer = -1,
                       bool is_select = false) {
    add_command(commands, state, std::move(text), ids, transducer, is_select);
  };
  // A choice spells its command through the table of its names (§2c); validation accepts only a name the table holds,
  // the value_or is a guard for that, no path reaches it.
  auto const add_choice = [&](char const *id, std::string_view prefix, auto const &table) {
    if (!has(id)) {
      return;
    }
    auto const &name = std::get<std::string>(entry(id));
    add(std::string{prefix} + " " + std::string{find_scpi(table, name).value_or(name)}, {id});
  };
  if (nan) {
    return plan_nan_commands(changes, state, window);
  }
  add_transducer_commands(changes, state, commands);
  if (has("unit.power")) {
    add("UNIT:POW " + std::get<std::string>(entry("unit.power")), {"unit.power"});
  }
  // The offset and the step of §2c position (4); no coupling between them, the commands follow the list, and the
  // offset goes before the window: with an offset set, FREQ:CENT lands the measurement center at what is written (§2c).
  if (has("freq.offset")) {
    add("FREQ:OFFS " + format("%.3f", number("freq.offset")), {"freq.offset"});
  }
  if (has("sweep.center_step")) {
    add("FREQ:CENT:STEP " + format("%.3f", number("sweep.center_step")), {"sweep.center_step"});
  }
  if (!window.rejected && !window.entries.empty()) {
    // The window parameters are the frequency-domain setters (the manual lists FREQ:SPAN under SWEep), and the
    // instrument prints no FREQ:MODE to read: the write puts it in the mode it needs (§2b).
    add("FREQ:MODE SWE", {"sweep.start", "sweep.stop", "sweep.span", "sweep.center"});
    add("FREQ:SPAN " + format("%.3f", window.span), {"sweep.start", "sweep.stop", "sweep.span"});
    add("FREQ:CENT " + format("%.3f", window.center), {"sweep.start", "sweep.stop", "sweep.center"});
  }
  if (has("rbw.auto")) {
    add(std::string{"BAND:AUTO "} + on_off("rbw.auto"), {"rbw.auto"});
  }
  if (has("rbw")) {
    add("BAND " + format("%.0f", number("rbw")), {"rbw"});
  }
  if (has("vbw.auto")) {
    add(std::string{"BAND:VID:AUTO "} + on_off("vbw.auto"), {"vbw.auto"});
  }
  if (has("vbw")) {
    add("BAND:VID " + format("%.0f", number("vbw")), {"vbw"});
  }
  add_choice("trace[1].mode", "DISP:TRAC:MODE", trace_modes);
  if (has("trace[1].average_count")) {
    add("SWE:COUN " + std::to_string(std::get<std::int64_t>(entry("trace[1].average_count"))),
        {"trace[1].average_count"});
  }
  add_choice("detector", "DET", detectors);
  if (has("attenuation.auto") && flag("attenuation.auto")) {
    add("INP:ATT:AUTO ON", {"attenuation.auto"});
  }
  if (has("ref_level.offset")) {
    add("DISP:TRAC:Y:RLEV:OFFS " + format("%g", number("ref_level.offset")), {"ref_level.offset"});
  }
  if (has("ref_level")) {
    add("DISP:TRAC:Y:RLEV " + format("%g", number("ref_level")), {"ref_level"});
  }
  if (has("display.range")) {
    add("DISP:TRAC:Y " + format("%g", number("display.range")), {"display.range"});
  }
  // The two display settings of §2c position (10); neither shapes data (§2c).
  add_choice("display.scale", "DISP:TRAC:Y:SPAC", display_scales);
  if (has("display.ref_position")) {
    add("DISP:TRAC:Y:RPOS " + format("%g", number("display.ref_position")), {"display.ref_position"});
  }
  if (has("attenuation.auto") && !flag("attenuation.auto")) {
    add("INP:ATT:AUTO OFF", {"attenuation.auto"});
  }
  if (has("attenuation")) {
    add("INP:ATT " + format("%g", number("attenuation")), {"attenuation"});
  }
  if (has("preamp")) {
    add(std::string{"INP:GAIN:STAT "} + on_off("preamp"), {"preamp"});
  }
  if (has("sweep_time.auto")) {
    add(std::string{"SWE:TIME:AUTO "} + on_off("sweep_time.auto"), {"sweep_time.auto"});
  }
  if (has("sweep_time")) {
    add("SWE:TIME " + format("%g", number("sweep_time")), {"sweep_time"});
  }
  // The five of §2c position (14); no coupling between them, the commands follow the list.
  if (has("input_impedance")) {
    add("INP:IMP " + format("%g", number("input_impedance")), {"input_impedance"});
  }
  add_choice("trigger.source", "TRIG:SOUR", trigger_sources);
  if (has("trigger.level")) {
    add("TRIG:LEV:VID " + format("%g", number("trigger.level")), {"trigger.level"});
  }
  add_choice("trigger.slope", "TRIG:SLOP", trigger_slopes);
  add_choice("clock.source", "ROSC:SOUR", reference_sources);
  if (has("gps.receiver")) {
    add(std::string{"SYST:POS:GPS "} + on_off("gps.receiver"), {"gps.receiver"});
  }
  return commands;
}

// Whether the schema marks this id as shaping the measured data (§2c, §5).
bool FshDevice::shapes_id(std::string_view id) const {
  auto const parameter = std::ranges::find(built_schema.parameters, id, &Parameter::id);
  return parameter != built_schema.parameters.end() && parameter->shapes_data;
}

// The write drops a measurement it shapes (§4.2): ABOR and *CLS, and the awaited reply goes with it.
Result<void> FshDevice::drop_pending_measurement(WriteState const &state) {
  bool const shapes_entry = std::ranges::any_of(state.valid, [this](auto const &item) { return shapes_id(item.first); });
  if (!pending.has_value() || !shapes_entry) {
    return {};
  }
  if (auto const aborted = send("ABOR"); !aborted.has_value()) {
    return std::unexpected(aborted.error());
  }
  if (auto const cleared = send("*CLS"); !cleared.has_value()) {
    return std::unexpected(cleared.error());
  }
  pending.reset();
  awaiting = Await::none;
  reply.reset();
  return {};
}

// The mode entry of a write: the FSH is asked for its mode, and a mode that is not the target's is switched to it (§2c);
// a device already in the target mode while the plugin's copy says otherwise is a mode change found, not a no-op. A
// changed mode reads the target mode's settings and rebuilds the schema, so the rest of the write plans from them; the
// return says whether the mode changed.
Result<bool> FshDevice::apply_mode_write(Progress &progress, std::string_view target) {
  auto const reply = read_mode();
  if (!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  std::string const target_mode = target == "SAN" ? "analyzer" : "network_analyzer";
  if (*reply != target) {
    if (auto const switched = mode_switch(progress, target); !switched.has_value()) {
      return std::unexpected(switched.error());
    }
  } else if (mode == target_mode) {
    return false;
  }
  mode = target_mode;
  sweeping = false; // the sweep state belongs to the mode; the next watch sends INIT:CONT ON again (§2d)
  if (auto const ok = read_mode_values(); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  built_schema = build_schema(); // the schema is mode-dependent (§2c)
  return true;
}

// Sends the planned commands in their order; a command the instrument refuses rejects its entries (§2c).
Result<void> FshDevice::send_commands(Values const &changes, std::vector<WriteCommand> const &commands,
                                      WriteState &state) {
  for (WriteCommand const &command : commands) {
    auto const done = scpi.command(command.text);
    // The receiver switch is no settings command: a write whose only entries are gps.receiver ends without the
    // settings query (§2c).
    if (!command.text.starts_with("SYST:POS:GPS ")) {
      state.sent = true;
    }
    // The sequence rises for a command of a shapes_data parameter only; the display range command shapes no data (§2c).
    state.shapes_sent =
        state.shapes_sent ||
        std::ranges::any_of(command.entries, [&](std::size_t index) { return shapes_id(changes[index].first); });
    if (done.has_value() && command.text.starts_with("SYST:POS:GPS ")) {
      state.gps_sent = true; // the write reads the state line back (§2c)
    }
    if (!done.has_value()) {
      if (done.error().status != transport::Status::device) {
        return std::unexpected(lift(done.error()));
      }
      for (std::size_t const index : command.entries) {
        state.results[index] = WriteResult{.id = changes[index].first, .outcome = Outcome::rejected, .value = Value{},
                                           .message = lift(done.error()).message};
      }
    } else if (command.transducer >= 0) {
      auto const slot = static_cast<std::size_t>(command.transducer);
      if (command.is_select) {
        state.select_sent[slot] = true;
      } else {
        state.state_sent[slot] = true;
      }
    }
  }
  return {};
}

// The read-back of §2c: the written file names of the accepted SEL commands, then STAT? after a .state entry and
// STAT? plus UNIT? after a .select entry, in one line (safe: a factor is selected then).
Result<void> FshDevice::read_back_transducers(Values const &changes, WriteState const &state) {
  if (state.select_sent[0]) {
    transducers[0].select = std::get<std::string>(changes[state.valid.at("correction.transducer[1].select")].second);
  }
  if (state.select_sent[1]) {
    transducers[1].select = std::get<std::string>(changes[state.valid.at("correction.transducer[2].select")].second);
  }
  auto const read_back = transducer_read_back(state);
  if (read_back.query.empty()) {
    return {};
  }
  auto const reply = ask(read_back.query);
  if (!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const values = split(*reply, ';');
  std::size_t expected = 0;
  for (std::size_t const slot : read_back.slots) {
    expected += state.select_sent[slot] ? std::size_t{2} : std::size_t{1};
  }
  if (values.size() != expected) {
    return std::unexpected(device_error("the transducer read-back reply has " + std::to_string(values.size()) +
                                        " values, not " + std::to_string(expected) + ": '" + *reply + "'"));
  }
  std::size_t index = 0;
  for (std::size_t const slot : read_back.slots) {
    auto const state_number = parse_number(values[index]);
    if (!state_number.has_value() || (*state_number != 0 && *state_number != 1)) {
      return std::unexpected(
          device_error("the transducer read-back holds '" + std::string{values[index]} + "', no 0 or 1"));
    }
    transducers[slot].state = *state_number != 0;
    ++index;
    if (state.select_sent[slot]) {
      auto const unit = trim(values[index]);
      if (unit.empty()) {
        return std::unexpected(device_error("the transducer read-back holds no unit: '" + *reply + "'"));
      }
      transducers[slot].unit = std::string{unit};
      ++index;
    }
  }
  return {};
}

// The continuous entry: the watch stops sweeping with the FSH when it is turned off (§2c).
void FshDevice::apply_continuous(Values const &changes, WriteState const &state) {
  if (!state.valid.contains("continuous")) {
    return;
  }
  continuous = std::get<bool>(changes[state.valid.at("continuous")].second);
  if (!continuous && sweeping) {
    std::ignore = scpi.write("INIT:CONT OFF"); // unchecked, no read-back (§2c)
    sweeping = false;
  }
}

// After a write that sent commands: the mode's settings are read back, a unit or selection change rebuilds the
// schema, and the first frame of a sweeping watch waits one sweep time (§2c, §2d).
Result<void> FshDevice::reread_settings_after_write(WriteReport &report) {
  if (mode == "network_analyzer") {
    std::string const select_before = nan_settings.s_parameter;
    if (auto const ok = read_nan_settings(); !ok.has_value()) {
      return ok;
    }
    if (nan_settings.s_parameter != select_before) {
      built_schema = build_schema(); // the stream's channels follow the selection (§2c)
      report.schema_changed = true;
    }
  } else {
    std::string const unit_before = settings.unit;
    if (auto const ok = read_settings(); !ok.has_value()) {
      return ok;
    }
    if (settings.unit != unit_before) {
      built_schema = build_schema(); // a unit change is a schema change: the ref_level unit string follows (fsh.md §2c)
      report.schema_changed = true;
    }
  }
  if (sweeping) {
    sweep_started = std::chrono::steady_clock::now(); // the first frame after this write waits one sweep time + 100 ms (§2d)
  }
  return {};
}

// The read-back of the entries: every accepted entry reports the value the settings hold now; the entries of a
// coerced window write report the window the FSH holds, whatever the read-back equality would say (§2c).
void FshDevice::finalize_results(Values const &changes, WriteState &state, WindowPlan const &window) const {
  for (auto const &[entry_index, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
    if (state.results[index].outcome == Outcome::rejected) {
      continue;
    }
    state.results[index].value = value_of(entry.first);
    if ((window.coerced && std::ranges::find(window.entries, index) != window.entries.end()) ||
        !same_value(entry.second, state.results[index].value)) {
      state.results[index].outcome = Outcome::coerced;
    }
  }
}

// The changed values of the write: every value that differs from `before` goes to changed, and a shapes_data change
// raises the sequence and drops the held frame (§6.1, §2c). The two snapshots pair by id: a mode switch changes the
// id list itself.
void FshDevice::report_write_changes(WriteReport &report, Values const &before, bool shapes_sent) {
  bool shapes_changed = shapes_sent;
  auto const after = snapshot();
  for (auto const &[entry_index, value] : enumerate(after)) {
    auto const found = std::ranges::find_if(before, [&](auto const &old) { return old.first == value.first; });
    if (found == before.end() || !value_equals(found->second, value.second)) {
      report.changed.push_back(value);
      shapes_changed = shapes_changed || shapes_id(value.first);
      if (value.first == "mode") {
        mode_unreported = false; // the report carries the mode; a read's unreported sync is superseded (§2c, §2d)
      }
    }
  }
  if (shapes_changed) {
    ++sequence;
    held_frame.reset(); // a write that changes a shapes_data value drops the held frame (§2c)
  }
}

Result<WriteReport> FshDevice::write(Values const &changes, Progress &progress) {
  Current const current{*this, progress};
  if (trace.has_value()) { // a trace read in progress is finished first: its block would otherwise be overtaken (§2d)
    if (auto const ok = hold_trace(progress); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if (auto const ok = settle(progress); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  WriteReport report;
  bool const state_write = std::ranges::any_of(changes, [](auto const &entry) {
    return entry.first.starts_with("correction.transducer") && entry.first.ends_with(".state");
  });
  bool const nan = target_is_nan(changes, mode);
  WriteState state;
  validate_entries(changes, state, state_write, nan);
  Values const before = snapshot();
  if (auto const dropped = drop_pending_measurement(state); !dropped.has_value()) {
    return std::unexpected(dropped.error());
  }
  if (state.valid.contains("mode")) { // first: the rest of the write plans from the target mode's settings (§2c)
    auto const written = std::get<std::string>(changes[state.valid.at("mode")].second);
    auto const switched = apply_mode_write(progress, written == "analyzer" ? "SAN" : "NAN");
    if (!switched.has_value()) {
      return std::unexpected(switched.error());
    }
    if (*switched) {
      state.shapes_sent = true;
      report.schema_changed = true; // the schema is mode-dependent (§2c)
    }
  }
  WindowPlan const window = plan_window(changes, state, nan);
  if (window.rejected) {
    for (std::size_t const index : window.entries) {
      state.results[index] = WriteResult{.id = changes[index].first, .outcome = Outcome::rejected, .value = Value{},
                                         .message = changes[index].first + ": the window must end above its start"};
      state.valid.erase(changes[index].first);
    }
  }
  auto const commands = plan_commands(changes, state, window, nan);
  if (auto const sent = send_commands(changes, commands, state); !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if (auto const read_back = read_back_transducers(changes, state); !read_back.has_value()) {
    return std::unexpected(read_back.error());
  }
  if (state.gps_sent) {
    if (auto const ok = read_gps(); !ok.has_value()) { // the state line, and the position line while connected (§2c)
      return std::unexpected(ok.error());
    }
  }
  apply_continuous(changes, state);
  if (state.sent) {
    if (auto const ok = reread_settings_after_write(report); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  finalize_results(changes, state, window);
  report_write_changes(report, before, state.shapes_sent);
  report.results = std::move(state.results);
  report.settings_sequence = sequence;
  return report;
}

} // namespace rfbench::plugins::fsh