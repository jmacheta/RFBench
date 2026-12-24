// The write and its report of the fsh plugin: the validation of the entries, the window plan, the commands in their
// order, their sending, the transducer read-back and the values the report carries.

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

// The read-back query and the slots it covers: STAT? of every written transducer, UNIT? after a .select entry, in one
// line (safe: a factor is selected then).
struct TransducerReadBack {
  std::string query;
  std::vector<std::size_t> slots;
};

// The target mode of a write: a written mode entry decides, else the copy the plugin holds.
bool target_is_nan(Values const &changes, std::string const &mode) {
  for(auto const &entry : changes) {
    if(entry.first != Id{"mode"}) {
      continue;
    }
    auto const *text = std::get_if<std::string>(&entry.second);
    if(text == nullptr || (*text != "analyzer" && *text != "network_analyzer")) {
      continue; // a value the plugin cannot enter is rejected; the copy's mode decides the rest
    }
    return *text == "network_analyzer";
  }
  return mode == "network_analyzer";
}

TransducerReadBack transducer_read_back(WriteState const &state) {
  TransducerReadBack read_back;
  for(std::size_t const slot : iota(std::size_t{0}, transducer_count)) {
    if(!state.select_sent[slot] && !state.state_sent[slot]) {
      continue;
    }
    read_back.slots.push_back(slot);
    if(!read_back.query.empty()) {
      read_back.query += ";:"; // the separator of the settings query: a bare `;` drops the query that follows
    }
    read_back.query += std::string{slot == 0 ? "CORR:TRAN1:STAT?" : "CORR:TRAN2:STAT?"};
    if(state.select_sent[slot]) {
      read_back.query += ";:" + std::string{slot == 0 ? "CORR:TRAN1:UNIT?" : "CORR:TRAN2:UNIT?"};
    }
  }
  return read_back;
}

} // namespace

// Why a requested value is rejected, "" when it passes: the schema's check, then the rules the schema does not hold.
// `target` is the schema of the mode the write ends in and `other` the other mode's. `write_selects` and `state_write`
// describe the rest of the write: a `.state` entry whose factor the same write selects first, and a `unit.power` entry
// whose transducer the write switches — the axis may move, so its unit goes against the manual's list.
std::string FshDevice::check_entry(Schema const &target, Schema const &other, bool nan, Id const &id, Value const &value, bool write_selects,
                                   bool state_write) const {
  auto const *text = std::get_if<std::string>(&value);
  if(auto const why = check_change(target.parameters, id, value); why.has_value()) {
    if(find_parameter(target.parameters, id) == nullptr && find_parameter(other.parameters, id) != nullptr) {
      return std::string{"the "} + (nan ? "network analyzer" : "analyzer") + " mode does not offer it";
    }
    if(id == "unit.power" && state_write && text != nullptr && find_name(units, *text).has_value()) {
      return "";
    }
    return *why;
  }
  if(id == "mode" && *text == "other") {
    return "only the analyzer and the network analyzer modes can be entered";
  }
  // The plugin sends no transducer command while no factor is selected: the instrument answers the state queries with
  // an execution error there and hangs the connection.
  if(id.starts_with("correction.transducer") && id.ends_with(".state") && !write_selects &&
     transducers[id.starts_with("correction.transducer[1]") ? 0 : 1].select.empty()) {
    return "no factor is selected; select one first";
  }
  return "";
}

// The entries the plugin accepts, in request order, against the target mode's schema. A `.state` entry is validated
// after the selections it may need. A point count other than the FSH's is accepted and has no command: the report
// carries the count it sweeps.
void FshDevice::validate_entries(Values const &changes, WriteState &state, bool state_write, bool nan) const {
  Schema const target = schema_of(nan);
  Schema const other = schema_of(!nan);
  auto const check = [&](std::size_t index, bool write_selects) {
    auto const &[id, value] = changes[index];
    auto const problem = check_entry(target, other, nan, id, value, write_selects, state_write);
    state.results[index] =
        WriteResult{.id = id, .outcome = problem.empty() ? Outcome::applied : Outcome::rejected, .value = Value{}, .message = problem};
    if(problem.empty()) {
      state.valid[id] = index;
    }
  };
  state.results.resize(changes.size());
  std::vector<std::size_t> deferred;
  for(std::size_t const index : iota(std::size_t{0}, changes.size())) {
    auto const &id = changes[index].first;
    if(id.starts_with("correction.transducer") && id.ends_with(".state")) {
      deferred.push_back(index);
    } else {
      check(index, false);
    }
  }
  for(std::size_t const index : deferred) {
    auto const *const number = changes[index].first.starts_with("correction.transducer[1]") ? "1" : "2";
    check(index, state.valid.contains(std::string{"correction.transducer["} + number + "].select"));
  }
}
// Whether the schema marks this id as shaping the measured data.
bool FshDevice::shapes_id(std::string_view id) const {
  Parameter const *const parameter = find_parameter(built_schema.parameters, id);
  return parameter != nullptr && parameter->shapes_data;
}

// The write drops a measurement it shapes: ABOR and *CLS, and the awaited reply goes with it.
Result<void> FshDevice::drop_pending_measurement(WriteState const &state) {
  bool const shapes_entry = std::ranges::any_of(state.valid, [this](auto const &item) { return shapes_id(item.first); });
  if(!pending.has_value() || !shapes_entry) {
    return {};
  }
  if(auto const aborted = send("ABOR"); !aborted.has_value()) {
    return std::unexpected(aborted.error());
  }
  if(auto const cleared = send("*CLS"); !cleared.has_value()) {
    return std::unexpected(cleared.error());
  }
  pending.reset();
  awaiting = Await::none;
  reply.reset();
  return {};
}

// The mode entry of a write: the FSH is asked for its mode, and a mode that is not the target's is switched to it; a
// device already in the target mode while the plugin's copy says otherwise is a mode change found, not a no-op. A
// changed mode reads the target mode's settings and rebuilds the schema, so the rest of the write plans from them; the
// return says whether the mode changed.
Result<bool> FshDevice::apply_mode_write(Progress &progress, std::string_view target) {
  auto const reply = read_mode();
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  std::string const target_mode = target == "SAN" ? "analyzer" : "network_analyzer";
  if(*reply != target) {
    if(auto const switched = mode_switch(progress, target); !switched.has_value()) {
      return std::unexpected(switched.error());
    }
  } else if(mode == target_mode) {
    return false;
  }
  mode = target_mode;
  sweeping = false; // the sweep state belongs to the mode; the next watch sends INIT:CONT ON again
  if(auto const ok = read_mode_values(); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  built_schema = build_schema(); // the schema is mode-dependent
  return true;
}

// Sends the planned commands in their order; a command the instrument refuses rejects its entries.
Result<void> FshDevice::send_commands(Values const &changes, std::vector<WriteCommand> const &commands, WriteState &state) {
  for(WriteCommand const &command : commands) {
    auto const done = scpi.command(command.text);
    // The receiver switch is no settings command: a write whose only entries are gps.receiver ends without the settings
    // query.
    if(!command.text.starts_with("SYST:POS:GPS ")) {
      state.sent = true;
    }
    // The sequence rises for a command of a shapes_data parameter only; the display range command shapes no data.
    state.shapes_sent = state.shapes_sent || std::ranges::any_of(command.entries, [&](std::size_t index) { return shapes_id(changes[index].first); });
    if(done.has_value() && command.text.starts_with("SYST:POS:GPS ")) {
      state.gps_sent = true; // the write reads the state line back
    }
    if(!done.has_value()) {
      if(done.error().status != transport::Status::device) {
        return std::unexpected(lift(done.error()));
      }
      for(std::size_t const index : command.entries) {
        state.results[index] =
            WriteResult{.id = changes[index].first, .outcome = Outcome::rejected, .value = Value{}, .message = lift(done.error()).message};
      }
    } else if(command.transducer >= 0) {
      auto const slot = static_cast<std::size_t>(command.transducer);
      if(command.is_select) {
        state.select_sent[slot] = true;
      } else {
        state.state_sent[slot] = true;
      }
    }
  }
  return {};
}

// The read-back: the written file names of the accepted SEL commands, then STAT? after a .state entry and STAT? plus
// UNIT? after a .select entry, in one line (safe: a factor is selected then).
Result<void> FshDevice::read_back_transducers(Values const &changes, WriteState const &state) {
  if(state.select_sent[0]) {
    transducers[0].select = std::get<std::string>(changes[state.valid.at("correction.transducer[1].select")].second);
  }
  if(state.select_sent[1]) {
    transducers[1].select = std::get<std::string>(changes[state.valid.at("correction.transducer[2].select")].second);
  }
  auto const read_back = transducer_read_back(state);
  if(read_back.query.empty()) {
    return {};
  }
  auto const reply = ask(read_back.query);
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const values = split(*reply, ';');
  std::size_t expected = 0;
  for(std::size_t const slot : read_back.slots) {
    expected += state.select_sent[slot] ? std::size_t{2} : std::size_t{1};
  }
  if(values.size() != expected) {
    return std::unexpected(device_error("the transducer read-back reply has " + std::to_string(values.size()) + " values, not " +
                                        std::to_string(expected) + ": '" + *reply + "'"));
  }
  std::size_t index = 0;
  for(std::size_t const slot : read_back.slots) {
    auto const state_number = parse_number(values[index]);
    if(!state_number.has_value() || (*state_number != 0 && *state_number != 1)) {
      return std::unexpected(device_error("the transducer read-back holds '" + std::string{values[index]} + "', no 0 or 1"));
    }
    transducers[slot].state = *state_number != 0;
    ++index;
    if(state.select_sent[slot]) {
      auto const unit = trim(values[index]);
      if(unit.empty()) {
        return std::unexpected(device_error("the transducer read-back holds no unit: '" + *reply + "'"));
      }
      transducers[slot].unit = std::string{unit};
      ++index;
    }
  }
  return {};
}

// The continuous entry: the watch stops sweeping with the FSH when it is turned off.
void FshDevice::apply_continuous(Values const &changes, WriteState const &state) {
  if(!state.valid.contains("continuous")) {
    return;
  }
  continuous = std::get<bool>(changes[state.valid.at("continuous")].second);
  if(!continuous && sweeping) {
    std::ignore = scpi.write("INIT:CONT OFF"); // unchecked, no read-back
    sweeping = false;
  }
}

// After a write that sent commands: the mode's settings are read back, a unit or selection change rebuilds the schema,
// and the first frame of a sweeping watch waits one sweep time.
Result<void> FshDevice::reread_settings_after_write(WriteReport &report) {
  if(mode == "network_analyzer") {
    std::string const select_before = nan_settings.s_parameter;
    if(auto const ok = read_nan_settings(); !ok.has_value()) {
      return ok;
    }
    if(nan_settings.s_parameter != select_before) {
      built_schema = build_schema(); // the stream's channels follow the selection
      report.schema_changed = true;
    }
  } else {
    std::string const unit_before = settings.unit;
    if(auto const ok = read_settings(); !ok.has_value()) {
      return ok;
    }
    if(settings.unit != unit_before) {
      built_schema = build_schema(); // a unit change is a schema change: the ref_level unit string follows
      report.schema_changed = true;
    }
  }
  if(sweeping) {
    sweep_started = std::chrono::steady_clock::now(); // the first frame after this write waits one sweep time + 100 ms
  }
  return {};
}

// The read-back of the entries: every entry reports the value the settings hold now, a rejected one too; the entries of
// a coerced window write report the window the FSH holds, whatever the read-back equality would say.
void FshDevice::finalize_results(Values const &changes, WriteState &state, WindowPlan const &window) const {
  for(std::size_t const index : iota(std::size_t{0}, changes.size())) {
    auto const &[id, value] = changes[index];
    WriteResult &result = state.results[index];
    if(find_parameter(built_schema.parameters, id) != nullptr) {
      result.value = value_of(id);
    }
    if(result.outcome != Outcome::rejected &&
       ((window.coerced && std::ranges::find(window.entries, index) != window.entries.end()) || !matches(value, result.value))) {
      result.outcome = Outcome::coerced;
    }
  }
}
// The changed values of the write: every value that differs from `before` goes to changed, and a shapes_data change
// raises the sequence and drops the held frame. The two snapshots pair by id: a mode switch changes the id list itself.
void FshDevice::report_write_changes(WriteReport &report, Values const &before, bool shapes_sent) {
  bool shapes_changed = shapes_sent;
  auto const after = snapshot();
  for(auto const &[entry_index, value] : enumerate(after)) {
    auto const found = std::ranges::find_if(before, [&](auto const &old) { return old.first == value.first; });
    if(found == before.end() || !same_value(found->second, value.second)) {
      report.changed.push_back(value);
      shapes_changed = shapes_changed || shapes_id(value.first);
      if(value.first == "mode") {
        mode_unreported = false; // the report carries the mode; a read's unreported sync is superseded
      }
    }
  }
  if(shapes_changed) {
    ++sequence;
    held_frame.reset(); // a write that changes a shapes_data value drops the held frame
  }
}

Result<WriteReport> FshDevice::write(Values const &changes, Progress &progress) {
  Current const current{*this, progress};
  if(trace.has_value()) { // a trace read in progress is finished first: its block would otherwise be overtaken
    if(auto const ok = hold_trace(progress); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if(auto const ok = settle(progress); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  WriteReport report;
  bool const state_write = std::ranges::any_of(
      changes, [](auto const &entry) { return entry.first.starts_with("correction.transducer") && entry.first.ends_with(".state"); });
  bool const nan = target_is_nan(changes, mode);
  WriteState state;
  validate_entries(changes, state, state_write, nan);
  Values const before = snapshot();
  if(auto const dropped = drop_pending_measurement(state); !dropped.has_value()) {
    return std::unexpected(dropped.error());
  }
  if(state.valid.contains("mode")) { // first: the rest of the write plans from the target mode's settings
    auto const written = std::get<std::string>(changes[state.valid.at("mode")].second);
    auto const switched = apply_mode_write(progress, written == "analyzer" ? "SAN" : "NAN");
    if(!switched.has_value()) {
      return std::unexpected(switched.error());
    }
    if(*switched) {
      state.shapes_sent = true;
      report.schema_changed = true; // the schema is mode-dependent
    }
  }
  WindowPlan const window = plan_window(changes, state, nan);
  if(window.rejected) {
    for(std::size_t const index : window.entries) {
      state.results[index] = WriteResult{.id = changes[index].first,
                                         .outcome = Outcome::rejected,
                                         .value = Value{},
                                         .message = changes[index].first + ": the window must end above its start"};
      state.valid.erase(changes[index].first);
    }
  }
  auto const commands = plan_commands(changes, state, window, nan);
  if(auto const sent = send_commands(changes, commands, state); !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if(auto const read_back = read_back_transducers(changes, state); !read_back.has_value()) {
    return std::unexpected(read_back.error());
  }
  if(state.gps_sent) {
    if(auto const ok = read_gps(); !ok.has_value()) { // the state line, and the position line while connected
      return std::unexpected(ok.error());
    }
  }
  apply_continuous(changes, state);
  if(state.sent) {
    if(auto const ok = reread_settings_after_write(report); !ok.has_value()) {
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
