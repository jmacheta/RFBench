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

// A written mode entry decides, else the copy the plugin holds.
Mode target_mode_of(Values const &changes, Mode held) {
  for(auto const &entry : changes) {
    if(entry.first != Id{"mode"}) {
      continue;
    }
    auto const *text = std::get_if<std::string>(&entry.second);
    if(text == nullptr || (*text != "analyzer" && *text != "network_analyzer")) {
      continue; // a value the plugin cannot enter is rejected; the copy's mode decides the rest
    }
    return *text == "network_analyzer" ? Mode::network : Mode::analyzer;
  }
  return held == Mode::network ? Mode::network : Mode::analyzer;
}

} // namespace

// "" when it passes. `target` is the schema of the mode the write ends in, `other` the other mode's. With `state_write` the axis
// may move, so a unit.power goes against the manual's list.
std::string FshDevice::check_entry(Schema const &target, Schema const &other, Mode in_mode, Id const &id, Value const &value, bool write_selects,
                                   bool state_write) const {
  auto const *text = std::get_if<std::string>(&value);
  if(auto const why = check_change(target.parameters, id, value); why.has_value()) {
    if(find_parameter(target.parameters, id) == nullptr && find_parameter(other.parameters, id) != nullptr) {
      return std::string{"the "} + (in_mode == Mode::network ? "network analyzer" : "analyzer") + " mode does not offer it";
    }
    if(id == "unit.power" && state_write && text != nullptr && find_name(units, *text).has_value()) {
      return "";
    }
    return *why;
  }
  if(id == "mode" && *text == "other") {
    return "only the analyzer and the network analyzer modes can be entered";
  }
  // Without a selected factor the instrument answers the state queries with an execution error and hangs the connection.
  if(id.starts_with("correction.transducer") && id.ends_with(".state") && !write_selects &&
     transducers[id.starts_with("correction.transducer[1]") ? 0 : 1].select.empty()) {
    return "no factor is selected; select one first";
  }
  return "";
}

// A `.state` entry is validated after the selections it may need. Another point count than the FSH's is accepted without a command:
// the report carries the count it sweeps.
void FshDevice::validate_entries(Values const &changes, WriteState &state, bool state_write, Mode in_mode) const {
  Schema const target = schema_of(in_mode, true); // the video trigger is judged below, by the span the write ends in
  Schema const other = schema_of(in_mode == Mode::network ? Mode::analyzer : Mode::network);
  auto const check = [&](std::size_t index, bool write_selects) {
    auto const &[id, value] = changes[index];
    auto const problem = check_entry(target, other, in_mode, id, value, write_selects, state_write);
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
  if(auto const found = state.valid.find("trigger.source"); in_mode == Mode::analyzer && found != state.valid.end() &&
                                                            changes[found->second].second == Value{std::string{"video"}} &&
                                                            plan_window(changes, state, in_mode).span != 0) {
    state.results[found->second] =
        WriteResult{.id = found->first, .outcome = Outcome::rejected, .value = Value{}, .message = "the video trigger works only in zero span"};
    state.valid.erase(found);
  }
}

bool FshDevice::shapes_id(std::string_view id) const {
  Schema const current_schema = schema_of(mode);
  Parameter const *const parameter = find_parameter(current_schema.parameters, id);
  return parameter != nullptr && parameter->shapes_data;
}

// ABOR and *CLS, and the awaited reply goes with it.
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
  armed = true; // the single sweep the write dropped starts again
  pending.reset();
  awaiting = Await::none;
  reply.reset();
  return {};
}

// The FSH is asked, so a mode changed at its front panel is found here too. Returns whether the mode changed.
Result<bool> FshDevice::apply_mode_write(Progress &progress, std::string_view target) {
  auto const reply = read_mode();
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  Mode const target_mode = target == "SAN" ? Mode::analyzer : Mode::network;
  if(*reply != target) {
    if(auto const switched = mode_switch(progress, target); !switched.has_value()) {
      return std::unexpected(switched.error());
    }
  } else if(mode == target_mode) {
    return false;
  }
  mode = target_mode;
  sweeping = false; // the next watch sends INIT:CONT ON again
  if(auto const ok = read_mode_values(); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  return true;
}

// *RST is the PRESET key; the mode it is pressed in stays.
Result<Values> FshDevice::preset(Progress &progress) {
  std::string const target{scpi_name(mode)};
  if(auto const reset = enter_mode(progress, "*RST", "", "preset"); !reset.has_value()) {
    return std::unexpected(reset.error());
  }
  pending.reset();
  awaiting = Await::none;
  reply.reset();
  if(mode_of(target) != mode) {
    if(auto const switched = mode_switch(progress, target); !switched.has_value()) {
      return std::unexpected(switched.error());
    }
  }
  sweeping = false; // the next watch sends INIT:CONT ON again
  held_still = false;
  real32 = false; // *RST goes back to ASCII
  armed = false;
  spectrum_unread = true;
  if(auto const ok = read_mode_values(); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  ++sequence;
  last_status = SteadyTime::clock::now() - options.status_interval; // the next acquire tells what the preset changed
  return Values{};
}

// The FSH creates a factor for a name it does not have, so the catalog is read again before a selection.
Result<void> FshDevice::confirm_factors(Values const &changes, WriteState &state) {
  std::array<std::string, transducer_count> const select_ids{"correction.transducer[1].select", "correction.transducer[2].select"};
  if(std::ranges::none_of(select_ids, [&](auto const &id) { return state.valid.contains(id); })) {
    return {};
  }
  if(auto const ok = read_transducers(); !ok.has_value()) {
    return ok;
  }
  auto const reject = [&](std::string const &id, char const *why) {
    auto const index = state.valid.at(id);
    state.results[index] = WriteResult{.id = changes[index].first, .outcome = Outcome::rejected, .value = Value{}, .message = why};
    state.valid.erase(id);
  };
  for(std::size_t const slot : iota(std::size_t{0}, transducer_count)) {
    auto const &select = select_ids[slot];
    if(!state.valid.contains(select) ||
       std::ranges::contains(factor_choices(slot), std::get<std::string>(changes[state.valid.at(select)].second), &Choice::id)) {
      continue;
    }
    reject(select, "the instrument no longer has this factor");
    auto const state_id = "correction.transducer[" + std::to_string(slot + 1) + "].state";
    if(state.valid.contains(state_id) && transducers[slot].select.empty()) {
      reject(state_id, "no factor is selected; select one first");
    }
  }
  return {};
}

// A command the instrument refuses rejects its entries.
Result<void> FshDevice::send_commands(Values const &changes, std::vector<WriteCommand> const &commands, WriteState &state) {
  for(WriteCommand const &command : commands) {
    auto const done = scpi.command(command.text);
    // A write whose only entries are gps.receiver ends without the settings query.
    state.sent = state.sent || command.read_back != ReadBack::gps;
    state.shapes_sent = state.shapes_sent || std::ranges::any_of(command.entries, [&](std::size_t index) { return shapes_id(changes[index].first); });
    state.gps_sent = state.gps_sent || (done.has_value() && command.read_back == ReadBack::gps);
    if(!done.has_value()) {
      if(done.error().status != transport::Status::device) {
        return std::unexpected(lift(done.error()));
      }
      for(std::size_t const index : command.entries) {
        state.results[index] =
            WriteResult{.id = changes[index].first, .outcome = Outcome::rejected, .value = Value{}, .message = lift(done.error()).message};
      }
    } else if(command.read_back == ReadBack::transducer) {
      (command.is_select ? state.select_sent : state.state_sent)[command.slot] = true;
    }
  }
  return {};
}

// STAT? after a .state entry, STAT? and UNIT? after a .select one.
Result<void> FshDevice::read_back_transducers(Values const &changes, WriteState const &state) {
  if(state.select_sent[0]) {
    transducers[0].select = std::get<std::string>(changes[state.valid.at("correction.transducer[1].select")].second);
  }
  if(state.select_sent[1]) {
    transducers[1].select = std::get<std::string>(changes[state.valid.at("correction.transducer[2].select")].second);
  }
  // The unit follows a new factor only.
  TransducerQueries queries;
  for(std::size_t const slot : iota(std::size_t{0}, transducer_count)) {
    if(state.select_sent[slot] || state.state_sent[slot]) {
      queries[slot] = state.select_sent[slot];
    }
  }
  return query_transducers(queries);
}

void FshDevice::apply_continuous(Values const &changes, WriteState const &state) {
  if(!state.valid.contains("continuous")) {
    return;
  }
  continuous = std::get<bool>(changes[state.valid.at("continuous")].second);
  if(!continuous && sweeping) {
    std::ignore = set_continuous(false);
    sweeping = false;
  }
}

Result<void> FshDevice::reread_settings_after_write() {
  if(auto const ok = mode == Mode::network ? read_nan_settings() : read_settings(); !ok.has_value()) {
    return ok;
  }
  if(sweeping) {
    sweep_started = std::chrono::steady_clock::now(); // the first frame after this write waits one sweep time + 100 ms
  }
  return {};
}

// Every entry reports the value the settings hold now, a rejected one too; those of a coerced window the window the FSH holds.
void FshDevice::finalize_results(Values const &changes, WriteState &state, WindowPlan const &window) const {
  Schema const current_schema = schema_of(mode);
  for(std::size_t const index : iota(std::size_t{0}, changes.size())) {
    auto const &[id, value] = changes[index];
    WriteResult &result = state.results[index];
    if(find_parameter(current_schema.parameters, id) != nullptr) {
      result.value = value_of(id);
    }
    if(result.outcome != Outcome::rejected &&
       ((window.coerced && std::ranges::find(window.entries, index) != window.entries.end()) || !matches(value, result.value))) {
      result.outcome = Outcome::coerced;
    }
  }
}

void FshDevice::report_write_changes(WriteReport &report, bool shapes_sent) {
  auto const before = sequence;
  auto news = take_news();
  if(shapes_sent && sequence == before) { // also when the values held are the old ones
    ++sequence;
  }
  if(sequence != before) {
    held_frame.reset();
  }
  report.changed = std::move(news.values);
  report.schema_changed = news.schema;
}

Result<WriteReport> FshDevice::write(Values const &changes, Progress &progress) {
  device::scpi::ProgressScope const running{current, progress};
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
  Mode const target = target_mode_of(changes, mode);
  WriteState state;
  validate_entries(changes, state, state_write, target);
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
    }
  }
  WindowPlan const window = plan_window(changes, state, target);
  if(window.rejected) {
    for(std::size_t const index : window.entries) {
      state.results[index] = WriteResult{.id = changes[index].first,
                                         .outcome = Outcome::rejected,
                                         .value = Value{},
                                         .message = changes[index].first + ": the window must end above its start"};
      state.valid.erase(changes[index].first);
    }
  }
  if(auto const ok = confirm_factors(changes, state); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  auto const commands = plan_commands(changes, state, window, target);
  if(auto const sent = send_commands(changes, commands, state); !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  if(auto const read_back = read_back_transducers(changes, state); !read_back.has_value()) {
    return std::unexpected(read_back.error());
  }
  if(state.gps_sent) {
    if(auto const ok = read_gps(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  apply_continuous(changes, state);
  if(state.sent) {
    if(auto const ok = reread_settings_after_write(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  finalize_results(changes, state, window);
  report_write_changes(report, state.shapes_sent);
  flags_due = flags_due || (state.shapes_sent && sweeping); // without a watch the next poll is soon enough
  report.results = std::move(state.results);
  report.settings_sequence = sequence;
  return report;
}

} // namespace rfbench::plugins::fsh
