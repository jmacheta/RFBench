// The read and the single_sweep action of the fsh plugin (doc/plugins/fsh.md §2b, §2c, device model §4.2): the values
// as read, the re-queries a read triggers, and the mode switch out of another instrument mode.

#include "fsh_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rfbench::plugins::fsh {

using namespace rfbench::device;
using namespace std::chrono_literals;

namespace {

constexpr auto late_reply_time = std::chrono::milliseconds(300); // an INST? reply to an abandoned poll arrives within it (v1)
constexpr std::string_view settings_query =
    "FREQ:CENT?;:FREQ:SPAN?;:BAND?;:BAND:AUTO?;:BAND:VID?;:BAND:VID:AUTO?;:DET?;:DISP:TRAC:MODE?;:SWE:COUN?;:DISP:TRAC:Y:RLEV?;:DISP:TRAC:"
    "Y:RLEV:OFFS?;:INP:ATT?;:INP:ATT:AUTO?;:INP:GAIN:STAT?;:SWE:TIME?;:SWE:TIME:AUTO?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?;:DISP:TRAC:"
    "Y?;:UNIT:POW?";
constexpr std::string_view transducer_dir = "\\Public\\Transducers"; // the factor directory of §2b step 6 (fsh.md §3)
constexpr std::string_view gps_state_query =
    "SYST:POS:GPS?;:SYST:POS:GPS:CONN?;:SYST:POS:GPS:CORR:FREQ?"; // the state line of §2b step 7, one round trip
constexpr std::string_view gps_position_query =
    "SYST:POS:VAL?;:SYST:POS:LAT?;:SYST:POS:LONG?;:SYST:POS:ALT?;:SYST:POS:GPS:SAT?;:SYST:POS:GPS:QUAL?"; // the position line, sent only while on and connected

// A string reply without its surrounding quotes and whitespace: `""` for no factor selected, `"label"` for one (fsh.md §3).
std::string_view unquote(std::string_view text) {
  text = trim(text);
  if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
    text = text.substr(1, text.size() - 2);
  }
  return trim(text);
}

// The ids whose value shapes the measured data: everything but the mode, the watch state, the readings and the GPS
// ids (§5).
bool is_spectrum_id(std::string_view id) {
  return id != "mode" && id != "continuous" && id != "options" && id != "power_source" && id != "battery_percent" &&
         id != "sweep.points" && !id.starts_with("correction.transducer") && !id.starts_with("gps.") &&
         !id.starts_with("position.");
}

} // namespace

// What a read must re-query on the device for the ids it was asked for; an id the plugin cannot read ends the read (§4.2).
Result<ReadPlan> FshDevice::plan_read(std::vector<Id> const &wanted) {
  ReadPlan plan;
  for (Id const &id : wanted) {
    if (std::ranges::find(readable, id) == readable.end()) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "fsh: not a readable parameter", .id = id});
    }
    plan.settings = plan.settings || is_spectrum_id(id);
    plan.mode = plan.mode || id == "mode";
    plan.power = plan.power || id == "power_source" || id == "battery_percent";
    plan.transducers = plan.transducers || id.starts_with("correction.transducer");
    plan.gps = plan.gps || id.starts_with("gps.") || id.starts_with("position.");
  }
  return plan;
}

Result<Values> FshDevice::read(std::span<const Id> ids, Progress &progress) {
  Current const current{*this, progress};
  if (trace.has_value()) { // a trace read in progress is finished first: its block would otherwise be overtaken (§2d)
    if (auto const ok = hold_trace(progress); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if (auto const ok = settle(progress); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  std::vector<Id> wanted{ids.begin(), ids.end()};
  if (wanted.empty()) {
    for (auto const id : readable) {
      wanted.emplace_back(id);
    }
  }
  auto const plan = plan_read(wanted);
  if (!plan.has_value()) {
    return std::unexpected(plan.error());
  }
  Values const before = shapes_now();
  if (plan->mode) {
    auto const reply = read_mode();
    if (!reply.has_value()) {
      return std::unexpected(reply.error());
    }
    if (*reply != "SAN") {
      return std::unexpected(device_error(mode_message(*reply), "mode"));
    }
    mode = "analyzer";
  }
  if (plan->settings) {
    if (auto const ok = read_settings(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if (plan->power) {
    if (auto const ok = read_power(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if (plan->transducers) {
    // The read of every id re-reads the catalog and the state; a targeted read queries the state against the
    // catalog the open or the last refresh read (§2c).
    if (auto const ok = ids.empty() ? read_transducers() : read_transducer_state(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if (plan->gps) {
    if (auto const ok = read_gps(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if (!std::ranges::equal(before, shapes_now(),
                          [](auto const &first, auto const &second) { return value_equals(first.second, second.second); })) {
    ++sequence; // a shaping value changed on the device (§6.1); the position values are no shapes_data
  }
  Values out;
  for (Id const &id : wanted) {
    out.emplace_back(id, value_of(id));
  }
  return out;
}

Result<void> FshDevice::read_settings() {
  auto const reply = ask(settings_query);
  if (!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const parsed = parse_fsh_settings(*reply);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  settings = *parsed;
  return {};
}

Result<void> FshDevice::read_power() {
  auto const source = ask("SYST:POW:SOUR?");
  if (!source.has_value()) {
    return std::unexpected(source.error());
  }
  if (*source == "ADAP") {
    power_source = "mains";
  } else if (*source == "BATT") {
    power_source = "battery";
  } else {
    return std::unexpected(device_error("SYST:POW:SOUR? answers '" + *source + "'"));
  }
  auto const state = ask("SYST:POW:STAT?");
  if (!state.has_value()) {
    return std::unexpected(state.error());
  }
  auto const charge = parse_fsh_charge(*state);
  if (!charge.has_value()) {
    return std::unexpected(charge.error());
  }
  battery_percent = *charge;
  return {};
}

Result<std::string> FshDevice::read_mode() { return ask("INST?"); }

// The state half of the transducer read (§2b step 6): the two selections, then the state and unit of the selected
// factors in one line. The state queries go only for a selected transducer: they get no reply while no factor is
// selected and hang the connection (fsh.md §3).
Result<void> FshDevice::read_transducer_state() {
  std::size_t selected = 0;
  for (std::size_t const slot : iota(std::size_t{0}, transducer_count)) {
    auto const sel = ask(slot == 0 ? "CORR:TRAN1:SEL?" : "CORR:TRAN2:SEL?");
    if (!sel.has_value()) {
      return std::unexpected(sel.error());
    }
    auto &transducer = transducers[slot];
    transducer.select = match_selection(unquote(*sel));
    transducer.state = !transducer.select.empty();
    transducer.unit.reset();
    if (transducer.state) {
      ++selected;
    }
  }
  if (selected == 0) {
    return {};
  }
  std::string line;
  for (std::size_t const slot : iota(std::size_t{0}, transducer_count)) {
    if (!transducers[slot].state) {
      continue;
    }
    // The `;:` separator as in the settings query: the FSH drops a query that follows a bare `;` (fsh.md §3).
    if (!line.empty()) {
      line += ";:";
    }
    line += std::string{slot == 0 ? "CORR:TRAN1:STAT?" : "CORR:TRAN2:STAT?"} + ";:" +
            (slot == 0 ? "CORR:TRAN1:UNIT?" : "CORR:TRAN2:UNIT?");
  }
  auto const reply = ask(line);
  if (!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const values = split(*reply, ';');
  if (values.size() != 2 * selected) {
    return std::unexpected(device_error("the transducer state reply has " + std::to_string(values.size()) +
                                        " values, not " + std::to_string(2 * selected) + ": '" + *reply + "'"));
  }
  std::size_t index = 0;
  for (std::size_t const slot : iota(std::size_t{0}, transducer_count)) {
    if (!transducers[slot].state) {
      continue;
    }
    auto const state_number = parse_number(values[index++]);
    if (!state_number.has_value() || (*state_number != 0 && *state_number != 1)) {
      return std::unexpected(
          device_error("the transducer state reply holds '" + std::string{values[index - 1]} + "', no 0 or 1"));
    }
    transducers[slot].state = *state_number != 0;
    auto const unit = trim(values[index++]);
    if (unit.empty()) {
      return std::unexpected(device_error("the transducer state reply holds no unit: '" + *reply + "'"));
    }
    transducers[slot].unit = std::string{unit};
  }
  return {};
}

// The transducer read of §2b step 6: the catalog (`MMEM:CDIR?`, `MMEM:CDIR`, `MMEM:CAT?`, `MMEM:CDIR` back, in the
// same round trip as the catalog query), then the state.
Result<void> FshDevice::read_transducers() {
  auto const dir = ask("MMEM:CDIR?");
  if (!dir.has_value()) {
    return std::unexpected(dir.error());
  }
  std::string const original{unquote(*dir)};
  if (auto const sent = send("MMEM:CDIR '" + std::string{transducer_dir} + "'"); !sent.has_value()) {
    return std::unexpected(sent.error());
  }
  auto const catalog = ask("MMEM:CAT?");
  if (!catalog.has_value()) {
    return std::unexpected(catalog.error());
  }
  auto parsed = parse_fsh_transducer_catalog(*catalog);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  transducer_catalog = std::move(*parsed);
  if (auto const back = send("MMEM:CDIR '" + original + "'"); !back.has_value()) {
    return std::unexpected(back.error());
  }
  return read_transducer_state();
}

// The GPS read of §2b step 7: the state line in every receiver state, then — while the receiver is on and
// connected — the position line; the position copy resets while the receiver is off or not connected (§3).
Result<void> FshDevice::read_gps() {
  auto const reply = ask(gps_state_query);
  if (!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const parsed = parse_fsh_gps_state(*reply);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  apply_gps_state(*parsed);
  if (!gps_state.receiver || !gps_state.connected) {
    return {};
  }
  return read_gps_position();
}

// The position line of §2b step 7: sent only while the receiver is on and connected; a reply with `VAL?` `0`
// resets the copy to the state `none` without coordinates (§3).
Result<void> FshDevice::read_gps_position() {
  auto const reply = ask(gps_position_query);
  if (!reply.has_value()) {
    return std::unexpected(reply.error());
  }
  auto const parsed = parse_fsh_gps_position(*reply);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  gps_position = *parsed;
  return {};
}

// The state line into the copy: the receiver, the connection and the correction; the position copy resets while
// the receiver is off or the connection lost (§3).
void FshDevice::apply_gps_state(FshGpsState const &state) {
  gps_state = state;
  if (!gps_state.receiver || !gps_state.connected) {
    gps_position = FshGpsPosition{};
  }
}

// The mode switch of §2b: the FSH is deaf for 12-16 s after INST SAN, so INST? is repeated until it answers SAN.
Result<void> FshDevice::mode_switch(Progress &progress) {
  auto const end = std::chrono::steady_clock::now() + options.mode_switch_limit;
  progress.busy_until(end, "switching to the spectrum analyzer");
  auto const leave = [&](Error error) -> Result<void> {
    progress.not_busy();
    return std::unexpected{std::move(error)};
  };
  if (auto const sent = scpi.write("INST SAN"); !sent.has_value()) {
    return leave(lift(sent.error()));
  }
  for (;;) {
    if (auto const ok = stopped(progress); !ok.has_value()) {
      return leave(ok.error());
    }
    auto const left = end - std::chrono::steady_clock::now();
    if (left <= std::chrono::steady_clock::duration::zero()) {
      return leave(Error{.code = Code::timeout, .message = "fsh: the FSH did not enter the mode SAN in time", .id = ""});
    }
    if (auto const sent = scpi.write("INST?"); !sent.has_value()) {
      return leave(lift(sent.error()));
    }
    auto const reply =
        scpi.read_reply(std::min<std::chrono::milliseconds>(1000ms, std::chrono::ceil<std::chrono::milliseconds>(left)));
    if (reply.has_value() && *reply == "SAN") {
      break;
    }
    if (reply.has_value()) { // the old mode still answers
      if (auto const ok = wait_for(progress, std::min<SteadyTime::duration>(late_reply_time, left)); !ok.has_value()) {
        return leave(ok.error());
      }
    } else if (reply.error().status != transport::Status::timeout) {
      return leave(lift(reply.error()));
    }
  }
  if (auto const ok = wait_for(progress, late_reply_time); !ok.has_value()) {
    return leave(ok.error());
  }
  if (auto const cleared = send("*CLS"); !cleared.has_value()) {
    return leave(cleared.error());
  }
  progress.not_busy();
  mode = "analyzer";
  return {};
}

Result<Values> FshDevice::run(Id const &action, [[maybe_unused]] Values const &arguments, Progress &progress) {
  Current const current{*this, progress};
  if (trace.has_value()) { // a trace read in progress is finished first: its block would otherwise be overtaken (§2d)
    if (auto const ok = hold_trace(progress); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  }
  if (auto const ok = settle(progress); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  if (action != "single_sweep") {
    return std::unexpected(Error{.code = Code::invalid_argument, .message = "fsh: no such action", .id = action});
  }
  armed = true;
  return Values{};
}

} // namespace rfbench::plugins::fsh