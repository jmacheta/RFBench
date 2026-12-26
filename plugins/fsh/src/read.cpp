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
constexpr std::string_view transducer_dir = "\\Public\\Transducers";
constexpr std::string_view gps_state_query = "SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?"; // one round trip
// Sent only while the receiver is on and connected.
constexpr std::string_view gps_position_query = "SYST:POS:VAL?;:SYST:POS:LAT?;:SYST:POS:LONG?;:SYST:POS:ALT?;:SYST:POS:GPS:SAT?;:SYST:POS:GPS:QUAL?";

// `""` for no factor selected, `"label"` for one
std::string_view unquote(std::string_view text) {
  text = trim(text);
  if(text.size() >= 2 && text.front() == '"' && text.back() == '"') {
    text = text.substr(1, text.size() - 2);
  }
  return trim(text);
}

// Everything but the mode, the watch state, the readings and the GPS ids.
bool is_spectrum_id(std::string_view id) {
  return id != "mode" && id != "continuous" && id != "options" && id != "power_source" && id != "battery_percent" && id != "sweep.points" &&
         !id.starts_with("correction.transducer") && !id.starts_with("gps.") && !id.starts_with("position.");
}

} // namespace

// An id the mode's schema does not carry ends the read.
Result<ReadPlan> FshDevice::plan_read(std::vector<Id> const &wanted) const {
  ReadPlan plan;
  for(Id const &id : wanted) {
    Parameter const *const parameter = find_parameter(built_schema.parameters, id);
    if(parameter == nullptr || parameter->access == Access::write) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "fsh: not a readable parameter", .id = id});
    }
    plan.mode = plan.mode || id == "mode";
    plan.power = plan.power || id == "power_source" || id == "battery_percent";
    if(mode == "network_analyzer") {
      // The ids the plugin's copy answers need no query.
      plan.nan_settings = plan.nan_settings || is_spectrum_id(id);
    } else {
      plan.settings = plan.settings || is_spectrum_id(id);
      plan.transducers = plan.transducers || id.starts_with("correction.transducer");
      plan.gps = plan.gps || id.starts_with("gps.") || id.starts_with("position.");
    }
  }
  return plan;
}

// A changed mode rebuilds the schema and re-plans the read; the next acquire's mode check reports it. A third mode ends the read.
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
  built_schema = build_schema(); // rebuilt again once its values are read
  wanted = readable_ids();
  auto replanned = plan_read(wanted);
  if(!replanned.has_value()) {
    return std::unexpected(replanned.error());
  }
  plan = *replanned; // a trivially copyable struct: the move would be no move
  return true;
}

// The transducer catalog only on the read of every id.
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
    wanted = readable_ids();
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
    built_schema = build_schema(); // the schema follows the values of the new mode
  }
  if(!synced &&
     !std::ranges::equal(before, shapes_now(), [](auto const &first, auto const &second) { return same_value(first.second, second.second); })) {
    ++sequence; // the position values are no shapes_data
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

// The network analyzer mode answers no transducer or GPS query, so they are read on the first entry into the analyzer mode.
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

// The state queries go only for a selected transducer: without a factor they get no reply and hang the connection.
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
    // The FSH drops a query that follows a bare `;`: the separator is `;:`.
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

// The directory goes back in the same round trip as the catalog query.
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
  auto const back = send("MMEM:CDIR '" + original + "'"); // also after a failed catalog
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  transducer_catalog = std::move(*parsed);
  if(!back.has_value()) {
    return std::unexpected(back.error());
  }
  return read_transducer_state();
}

// The position line only while the receiver is on and connected; else its copy resets.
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

// Only while the receiver is on and connected; a `VAL?` of `0` resets the copy.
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

// The position copy resets while the receiver is off or the connection lost.
void FshDevice::apply_gps_state(FshGpsState const &state) {
  gps_state = state;
  if(!gps_state.receiver || !gps_state.connected) {
    gps_position = FshGpsPosition{};
  }
}

// The FSH is deaf for 12-16 s after INST SAN or INST NAN, so INST? is repeated until the target mode answers.
Result<void> FshDevice::mode_switch(Progress &progress, std::string_view target) {
  return enter_mode(progress, "INST " + std::string{target}, target,
                    target == "SAN" ? "switching to the spectrum analyzer" : "switching to the network analyzer");
}

// An empty target takes whichever mode answers first.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the mode to wait for, then the text for the user
Result<void> FshDevice::enter_mode(Progress &progress, std::string const &command, std::string_view target, std::string_view note) {
  auto const end = std::chrono::steady_clock::now() + options.mode_switch_limit;
  progress.busy_until(end, note);
  auto const leave = [&](Error error) -> Result<void> {
    progress.not_busy();
    return std::unexpected{std::move(error)};
  };
  if(auto const sent = scpi.write(command); !sent.has_value()) {
    return leave(lift(sent.error()));
  }
  for(;;) {
    if(auto const ok = stopped(progress); !ok.has_value()) {
      return leave(ok.error());
    }
    auto const left = end - std::chrono::steady_clock::now();
    if(left <= std::chrono::steady_clock::duration::zero()) {
      return leave(Error{.code = Code::timeout, .message = "fsh: the FSH did not answer in time after " + command, .id = ""});
    }
    if(auto const sent = scpi.write("INST?"); !sent.has_value()) {
      return leave(lift(sent.error()));
    }
    auto const reply =
        scpi.read_reply(std::min<std::chrono::milliseconds>(options.mode_reply_wait, std::chrono::ceil<std::chrono::milliseconds>(left)));
    if(auto const found = reply.has_value() ? mode_of(*reply) : std::nullopt; found.has_value() && (target.empty() || *reply == target)) {
      mode = *found;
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
  return {};
}

} // namespace rfbench::plugins::fsh
