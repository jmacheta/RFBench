// The read, the single_sweep action and the marker result actions of the fsh plugin: the values as read, the re-queries
// a read triggers, the mode switch out of another instrument mode, and the three device marker results.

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

constexpr auto late_reply_time = std::chrono::milliseconds(300); // an INST? reply to an abandoned poll arrives within it
constexpr std::string_view settings_query =
    "FREQ:CENT?;:FREQ:SPAN?;:BAND?;:BAND:AUTO?;:BAND:VID?;:BAND:VID:AUTO?;:DET?;:DISP:TRAC:MODE?;:SWE:COUN?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:"
    "Y:RLEV:OFFS?;:INP:ATT?;:INP:ATT:AUTO?;:INP:GAIN:STAT?;:SWE:TIME?;:SWE:TIME:AUTO?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?;:DISP:TRAC:"
    "Y?;:UNIT:POW?;:FREQ:OFFS?;:DISP:TRAC:Y:RPOS?;:DISP:TRAC:Y:SPAC?;:TRIG:LEV:VID?;:FREQ:CENT:STEP?";
// The five marker values a marker result action saves before it changes anything and puts back after it.
constexpr std::string_view marker_save_query =
    "CALC:MARK1:STAT?;:CALC:MARK1:COUN:STAT?;:CALC:MARK1:FUNC:NOIS:STAT?;:CALC:MARK1:FUNC:NDBD:STAT?;:CALC:MARK1:FUNC:NDBD?";
// The no-value sentinel the marker result queries answer when the FSH finds no value (99.1e+36), as the battery query
// does.
constexpr double marker_no_value = 9.9e37;
constexpr auto counter_reask_delay = std::chrono::milliseconds(500); // the count lands about 0.5 s after the sweep
constexpr std::string_view transducer_dir = "\\Public\\Transducers"; // the factor directory
constexpr std::string_view gps_state_query = "SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?"; // the state line, one round trip
constexpr std::string_view gps_position_query =
    "SYST:POS:VAL?;:SYST:POS:LAT?;:SYST:POS:LONG?;:SYST:POS:ALT?;:SYST:POS:GPS:SAT?;:SYST:POS:GPS:QUAL?"; // the position line, sent only while on and
                                                                                                          // connected

// A string reply without its surrounding quotes and whitespace: `""` for no factor selected, `"label"` for one.
std::string_view unquote(std::string_view text) {
  text = trim(text);
  if(text.size() >= 2 && text.front() == '"' && text.back() == '"') {
    text = text.substr(1, text.size() - 2);
  }
  return trim(text);
}

// The ids whose value shapes the measured data: everything but the mode, the watch state, the readings and the GPS ids.
bool is_spectrum_id(std::string_view id) {
  return id != "mode" && id != "continuous" && id != "options" && id != "power_source" && id != "battery_percent" && id != "sweep.points" &&
         !id.starts_with("correction.transducer") && !id.starts_with("gps.") && !id.starts_with("position.");
}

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
    auto const number = real_of(found->second);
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

// What a read must re-query on the device for the ids it was asked for; an id the mode's schema does not carry ends the
// read.
Result<ReadPlan> FshDevice::plan_read(std::vector<Id> const &wanted) const {
  ReadPlan plan;
  for(Id const &id : wanted) {
    if(std::ranges::find(readable_ids(), id) == readable_ids().end()) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "fsh: not a readable parameter", .id = id});
    }
    plan.mode = plan.mode || id == "mode";
    plan.power = plan.power || id == "power_source" || id == "battery_percent";
    if(mode == "network_analyzer") {
      // The ids the plugin's copy answers (`is_spectrum_id` is false for them) need no query; the rest share the settings query.
      plan.nan_settings = plan.nan_settings || is_spectrum_id(id);
    } else {
      plan.settings = plan.settings || is_spectrum_id(id);
      plan.transducers = plan.transducers || id.starts_with("correction.transducer");
      plan.gps = plan.gps || id.starts_with("gps.") || id.starts_with("position.");
    }
  }
  return plan;
}

// The mode read: the `INST?` reply; a third mode ends the read, and a mode that differs from the copy updates it,
// rebuilds the schema and re-plans the read for the new mode's values. The change goes unreported — the next acquire's
// mode check reports it — so the read does not raise the sequence for it.
Result<bool> FshDevice::sync_mode(std::vector<Id> &wanted, ReadPlan &plan) {
  auto const reply = read_mode();
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const found = mode_of(*reply);
  if(!found.has_value()) {
    return std::unexpected(device_error(mode_message(*reply), "mode"));
  }
  if(*found == mode) {
    return false;
  }
  mode = *found;
  mode_unreported = true;
  wanted.clear();
  for(auto const id : readable_ids()) {
    wanted.emplace_back(id);
  }
  auto replanned = plan_read(wanted);
  if(!replanned.has_value()) {
    return std::unexpected(replanned.error());
  }
  plan = *replanned; // a trivially copyable struct: the move would be no move
  return true;
}

// The queries a read plan asks the device for: the mode's settings, the power, and in the analyzer mode the transducers
// — the catalog on the read of every id, the state on a targeted read — and the GPS state line.
Result<void> FshDevice::query_values(ReadPlan const &plan, bool full) {
  if(plan.nan_settings) {
    if(auto const ok = read_nan_settings(); !ok.has_value()) {
      return ok;
    }
  }
  if(plan.settings) {
    if(auto const ok = read_settings(); !ok.has_value()) {
      return ok;
    }
  }
  if(plan.power) {
    if(auto const ok = read_power(); !ok.has_value()) {
      return ok;
    }
  }
  if(plan.transducers) {
    if(auto const ok = full ? read_transducers() : read_transducer_state(); !ok.has_value()) {
      return ok;
    }
  }
  if(plan.gps) {
    if(auto const ok = read_gps(); !ok.has_value()) {
      return ok;
    }
  }
  return {};
}

Result<Values> FshDevice::read(std::span<Id const> ids, Progress &progress) {
  Current const current{*this, progress};
  if(trace.has_value()) { // a trace read in progress is finished first: its block would otherwise be overtaken
    if(auto const ok = hold_trace(progress); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if(auto const ok = settle(progress); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  std::vector<Id> wanted{ids.begin(), ids.end()};
  if(wanted.empty()) {
    for(auto const id : readable_ids()) {
      wanted.emplace_back(id);
    }
  }
  auto const plan = plan_read(wanted);
  if(!plan.has_value()) {
    return std::unexpected(plan.error());
  }
  ReadPlan active = *plan;
  Values const before = shapes_now();
  bool synced = false;
  if(active.mode) {
    auto const did_sync = sync_mode(wanted, active);
    if(!did_sync.has_value()) {
      return std::unexpected(did_sync.error());
    }
    synced = *did_sync;
  }
  if(auto const ok = query_values(active, ids.empty() || synced);
     !ok.has_value()) { // a synced read is the read of every id: the full transducer path
    return std::unexpected(ok.error());
  }
  if(synced) {
    built_schema = build_schema(); // the schema is mode-dependent; it follows the values the new mode's read holds
  }
  if(!synced &&
     !std::ranges::equal(before, shapes_now(), [](auto const &first, auto const &second) { return value_equals(first.second, second.second); })) {
    ++sequence; // a shaping value changed on the device; the position values are no shapes_data
  }
  Values out;
  for(Id const &id : wanted) {
    out.emplace_back(id, value_of(id));
  }
  return out;
}

Result<void> FshDevice::read_settings() {
  auto const reply = ask(settings_query);
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const parsed = parse_fsh_settings(*reply);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  settings = *parsed;
  return {};
}

Result<void> FshDevice::read_nan_settings() {
  auto const reply = ask(nan_settings_query);
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const parsed = parse_fsh_nan_settings(*reply);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  nan_settings = *parsed;
  return {};
}

// The values of the mode the copy holds: its settings, and on the first entry into the analyzer mode after an open in
// the network analyzer mode the transducers and the GPS state, which the network analyzer mode does not answer.
Result<void> FshDevice::read_mode_values() {
  if(mode == "network_analyzer") {
    return read_nan_settings();
  }
  if(auto const ok = read_settings(); !ok.has_value()) {
    return ok;
  }
  if(spectrum_unread) {
    if(auto const ok = read_transducers(); !ok.has_value()) {
      return ok;
    }
    if(auto const ok = read_gps(); !ok.has_value()) {
      return ok;
    }
    spectrum_unread = false;
  }
  return {};
}

Result<void> FshDevice::read_power() {
  auto const source = ask("SYST:POW:SOUR?");
  if(!source.has_value()) {
    return std::unexpected(source.error());
  }
  if(*source == "ADAP") {
    power_source = "mains";
  } else if(*source == "BATT") {
    power_source = "battery";
  } else {
    return std::unexpected(device_error("SYST:POW:SOUR? answers '" + *source + "'"));
  }
  auto const state = ask("SYST:POW:STAT?");
  if(!state.has_value()) {
    return std::unexpected(state.error());
  }
  auto const charge = parse_fsh_charge(*state);
  if(!charge.has_value()) {
    return std::unexpected(charge.error());
  }
  battery_percent = *charge;
  return {};
}

Result<std::string> FshDevice::read_mode() { return ask("INST?"); }

// The state half of the transducer read: the two selections, then the state and unit of the selected factors in one
// line. The state queries go only for a selected transducer: they get no reply while no factor is selected and hang the
// connection.
Result<void> FshDevice::read_transducer_state() {
  std::size_t selected = 0;
  for(std::size_t const slot : iota(std::size_t{0}, transducer_count)) {
    auto const sel = ask(slot == 0 ? "CORR:TRAN1:SEL?" : "CORR:TRAN2:SEL?");
    if(!sel.has_value()) {
      return std::unexpected(sel.error());
    }
    auto &transducer = transducers[slot];
    transducer.select = match_selection(unquote(*sel));
    transducer.state = !transducer.select.empty();
    transducer.unit.reset();
    if(transducer.state) {
      ++selected;
    }
  }
  if(selected == 0) {
    return {};
  }
  std::string line;
  for(std::size_t const slot : iota(std::size_t{0}, transducer_count)) {
    if(!transducers[slot].state) {
      continue;
    }
    // The `;:` separator as in the settings query: the FSH drops a query that follows a bare `;`.
    if(!line.empty()) {
      line += ";:";
    }
    line += std::string{slot == 0 ? "CORR:TRAN1:STAT?" : "CORR:TRAN2:STAT?"} + ";:" + (slot == 0 ? "CORR:TRAN1:UNIT?" : "CORR:TRAN2:UNIT?");
  }
  auto const reply = ask(line);
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const values = split(*reply, ';');
  if(values.size() != 2 * selected) {
    return std::unexpected(device_error("the transducer state reply has " + std::to_string(values.size()) + " values, not " +
                                        std::to_string(2 * selected) + ": '" + *reply + "'"));
  }
  std::size_t index = 0;
  for(std::size_t const slot : iota(std::size_t{0}, transducer_count)) {
    if(!transducers[slot].state) {
      continue;
    }
    auto const state_number = parse_number(values[index++]);
    if(!state_number.has_value() || (*state_number != 0 && *state_number != 1)) {
      return std::unexpected(device_error("the transducer state reply holds '" + std::string{values[index - 1]} + "', no 0 or 1"));
    }
    transducers[slot].state = *state_number != 0;
    auto const unit = trim(values[index++]);
    if(unit.empty()) {
      return std::unexpected(device_error("the transducer state reply holds no unit: '" + *reply + "'"));
    }
    transducers[slot].unit = std::string{unit};
  }
  return {};
}

// The transducer read: the catalog (`MMEM:CDIR?`, `MMEM:CDIR`, `MMEM:CAT?`, `MMEM:CDIR` back, in the same round trip as
// the catalog query), then the state.
Result<void> FshDevice::read_transducers() {
  auto const dir = ask("MMEM:CDIR?");
  if(!dir.has_value()) {
    return std::unexpected(dir.error());
  }
  std::string const original{unquote(*dir)};
  if(auto const sent = send("MMEM:CDIR '" + std::string{transducer_dir} + "'"); !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  auto parsed = ask("MMEM:CAT?").and_then([](std::string const &catalog) { return parse_fsh_transducer_catalog(catalog); });
  auto const back = send("MMEM:CDIR '" + original + "'"); // also after a failed catalog: the directory goes back
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  transducer_catalog = std::move(*parsed);
  if(!back.has_value()) {
    return std::unexpected(back.error());
  }
  return read_transducer_state();
}

// The GPS read: the state line in every receiver state, then — while the receiver is on and connected — the position
// line; the position copy resets while the receiver is off or not connected.
Result<void> FshDevice::read_gps() {
  auto const reply = ask(gps_state_query);
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const parsed = parse_fsh_gps_state(*reply);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  apply_gps_state(*parsed);
  if(!gps_state.receiver || !gps_state.connected) {
    return {};
  }
  return read_gps_position();
}

// The position line: sent only while the receiver is on and connected; a reply with `VAL?` `0` resets the copy to the
// state `none` without coordinates.
Result<void> FshDevice::read_gps_position() {
  auto const reply = ask(gps_position_query);
  if(!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const parsed = parse_fsh_gps_position(*reply);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  gps_position = *parsed;
  return {};
}

// The state line into the copy: the receiver, the connection and the correction; the position copy resets while the
// receiver is off or the connection lost.
void FshDevice::apply_gps_state(FshGpsState const &state) {
  gps_state = state;
  if(!gps_state.receiver || !gps_state.connected) {
    gps_position = FshGpsPosition{};
  }
}

// The mode switch: the FSH is deaf for 12-16 s after INST SAN or INST NAN, so INST? is repeated until the target mode
// answers.
Result<void> FshDevice::mode_switch(Progress &progress, std::string_view target) {
  auto const end = std::chrono::steady_clock::now() + options.mode_switch_limit;
  progress.busy_until(end, target == "SAN" ? "switching to the spectrum analyzer" : "switching to the network analyzer");
  auto const leave = [&](Error error) -> Result<void> {
    progress.not_busy();
    return std::unexpected{std::move(error)};
  };
  if(auto const sent = scpi.write("INST " + std::string{target}); !sent.has_value()) {
    return leave(lift(sent.error()));
  }
  for(;;) {
    if(auto const ok = stopped(progress); !ok.has_value()) {
      return leave(ok.error());
    }
    auto const left = end - std::chrono::steady_clock::now();
    if(left <= std::chrono::steady_clock::duration::zero()) {
      return leave(Error{.code = Code::timeout, .message = "fsh: the FSH did not enter the mode " + std::string{target} + " in time", .id = ""});
    }
    if(auto const sent = scpi.write("INST?"); !sent.has_value()) {
      return leave(lift(sent.error()));
    }
    auto const reply = scpi.read_reply(std::min<std::chrono::milliseconds>(1000ms, std::chrono::ceil<std::chrono::milliseconds>(left)));
    if(reply.has_value() && *reply == target) {
      break;
    }
    if(reply.has_value()) { // the old mode still answers
      if(auto const ok = wait_for(progress, std::min<SteadyTime::duration>(late_reply_time, left)); !ok.has_value()) {
        return leave(ok.error());
      }
    } else if(reply.error().status != transport::Status::timeout) {
      return leave(lift(reply.error()));
    }
  }
  if(auto const ok = wait_for(progress, late_reply_time); !ok.has_value()) {
    return leave(ok.error());
  }
  if(auto const cleared = send("*CLS"); !cleared.has_value()) {
    return leave(cleared.error());
  }
  progress.not_busy();
  mode = target == "SAN" ? "analyzer" : "network_analyzer";
  return {};
}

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
    std::ignore = scpi.write("CALC:MARK1:X " + format("%.3f", *found.position_hz));
  }
  std::ignore = scpi.write(std::string{"CALC:MARK1:COUN "} + (found.counter ? "ON" : "OFF"));
  std::ignore = scpi.write(std::string{"CALC:MARK1:FUNC:NOIS "} + (found.noise ? "ON" : "OFF"));
  std::ignore = scpi.write("CALC:MARK1:FUNC:NDBD " + format("%g", found.ndb_distance_db));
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
    unsigned bits = 0;
    auto const text = trim(*esr);
    if(std::from_chars(text.data(), text.data() + text.size(), bits).ec != std::errc{}) {
      return std::unexpected(device_error("*ESR? answers '" + *esr + "'"));
    }
    if((bits & error_bits) != 0) {
      auto const queue = scpi.check_errors();
      return std::unexpected(device_error("the FSH reports an error during the measurement (event status " + *esr + ")" +
                                          (queue.has_value() ? "" : ": " + queue.error().message)));
    }
    if((bits & 1U) != 0) {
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
    std::this_thread::sleep_for(poll_interval);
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
  if(auto const placed = send("CALC:MARK1:X " + format("%.3f", numbers.frequency_hz)); !placed.has_value()) {
    return restore_and_fail(placed.error());
  }
  Result<void> turned_on;
  if(action == "ndb_down") {
    // The distance write alone leaves the state at 0: the distance first, then the switch on.
    turned_on = send("CALC:MARK1:FUNC:NDBD " + format("%g", numbers.distance_db));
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
