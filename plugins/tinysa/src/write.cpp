// The write and the action of the tinySA device: the entries with their coercion, clamping and read-back, the report's
// changed values, and the single_sweep action.

#include "tinysa_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

namespace {

WriteResult rejected(Id const &id, std::string message) {
  return WriteResult{.id = id, .outcome = Outcome::rejected, .value = Value{}, .message = std::move(message)};
}

// Applied, or coerced when what was taken differs from what was written; the value is filled in as the report is made.
WriteResult accepted(Id const &id, bool coerced) {
  return WriteResult{.id = id, .outcome = coerced ? Outcome::coerced : Outcome::applied, .value = Value{}, .message = ""};
}

// True when the device took the entry's command.
bool taken(Result<WriteResult> const &result) { return result.has_value() && result->outcome != Outcome::rejected; }

// A written number inside the parameter's range: what is outside is coerced to the nearest limit.
double fit(Parameter const &parameter, double wanted) {
  return parameter.ranges.empty() ? wanted : std::clamp(wanted, parameter.ranges.front().min, parameter.ranges.front().max);
}

} // namespace

// Sends the one command of a write entry: taken, or rejected when the device answered `?` or its usage line; an error
// when the call itself could not go on.
Result<WriteResult> TinySaDevice::send_entry(Id const &id, std::string const &command, bool coerced, WriteState &state) {
  auto const body = ask(command, state.progress);
  if(body.has_value()) {
    if(body->starts_with("usage:")) {
      return rejected(id, "tinysa: the device does not take '" + command + "'");
    }
    return accepted(id, coerced);
  }
  if(body.error().code == Code::device_error) {
    return rejected(id, body.error().message);
  }
  return std::unexpected(body.error());
}

// Reads back what the changes can affect; the device's answer is the value.
Result<void> TinySaDevice::read_back_entries(WriteState &state, Progress &progress) {
  if(state.read_back_rbw) {
    if(auto const error = refresh_rbw(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  }
  if(state.read_back_attenuation) {
    if(auto const error = refresh_attenuation(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  }
  if(state.read_back_sweep_time) {
    if(auto const error = refresh_sweep_time(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  }
  if(state.read_back_trace) {
    if(auto const error = refresh_trace(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  }
  if(state.read_back_ext_gain) {
    if(auto const error = refresh_ext_gain(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  }
  if(state.read_back_calc) {
    if(auto const error = refresh_calc(progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
  }
  return Result<void>{};
}

Result<WriteResult> TinySaDevice::write_rbw(Parameter const &parameter, double wanted, WriteState &state) {
  if(wanted <= 0) {
    return rejected(parameter.id, "not a positive number");
  }
  double const chosen =
      *std::ranges::min_element(parameter.allowed, [&](double lhs, double rhs) { return std::abs(lhs - wanted) < std::abs(rhs - wanted); });
  auto result = send_and_keep(parameter.id, "rbw " + format_khz(chosen), chosen != wanted, rbw_hz, chosen, state);
  if(taken(result)) {
    rbw_auto = false;
    state.read_back_rbw = true;
    state.read_back_sweep_time = true; // the device sets the sweep time from the span and the RBW
    state.round_check.emplace_back(state.index, chosen);
  }
  return result;
}

// The mode entry: the device switches between the two modes, each with a schema of its own.
Result<WriteResult> TinySaDevice::write_mode(std::string const &wanted, WriteState &state) {
  auto const before = std::pair{in_generator_mode(), level_range_dbm};
  auto result = send_entry("mode", wanted == "analyzer" ? "mode low input" : "mode low output", false, state);
  if(!taken(result)) {
    return result;
  }
  mode = wanted; // the copy answers: the device prints no mode
  current_schema = build_schema();
  forget_reset_settings();
  state.read_back_rbw = true;
  state.read_back_attenuation = true;
  state.read_back_sweep_time = true;
  measurement.reset();
  if(in_generator_mode()) {
    // A device that prints no range keeps the model's.
    if(auto const usage = ask("level", state.progress); usage.has_value()) {
      level_range_dbm = parse_range(*usage);
      current_schema = build_schema();
    }
  }
  if(in_generator_mode()) {
    if(auto const error = refresh_modulations(state.progress); !error.has_value()) {
      return std::unexpected(error.error());
    }
    current_schema = build_schema();
  }
  state.schema_changed = before != std::pair{in_generator_mode(), level_range_dbm};
  return result;
}

// The usage line of `modulation` lists the words the firmware takes; a firmware with ctcss prints its state.
Result<void> TinySaDevice::refresh_modulations(Progress &progress) {
  auto const usage = ask("modulation", progress);
  if(!usage.has_value()) {
    return std::unexpected(usage.error());
  }
  takes_burst = usage->contains("|burst|");
  takes_ctcss = usage->contains("|ctcss");
  return takes_ctcss ? refresh_ctcss(progress) : Result<void>{};
}

Result<void> TinySaDevice::refresh_ctcss(Progress &progress) {
  auto const body = ask("modulation ctcss", progress);
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  auto const word = value_line(*body);
  ctcss = word == "on" || word == "off" ? std::optional{word == "on"} : std::nullopt;
  return {};
}

// The burst period and on time: the device keeps the on time a microsecond inside the period and moves it without saying,
// so the plugin does the same with what it knows.
Result<WriteResult> TinySaDevice::write_burst_time(Parameter const &parameter, double wanted, WriteState &state) {
  bool const on_time = parameter.id == "generator.modulation.on_time";
  double sent = fit(parameter, wanted);
  if(on_time && burst_period_s.has_value()) {
    sent = std::min(sent, *burst_period_s - min_burst_on_time_s);
  }
  auto result = send_and_keep(parameter.id, (on_time ? "modulation ontime " : "modulation period ") + format_plain(sent, burst_time_decimals),
                              sent != wanted, on_time ? burst_on_time_s : burst_period_s, sent, state);
  if(taken(result) && !on_time && burst_on_time_s.has_value()) {
    burst_on_time_s = std::min(*burst_on_time_s, sent - min_burst_on_time_s);
  }
  return result;
}

// The generator's frequency sweep is the device's sweep window in the generator mode; the device moves the other edge as it
// needs, so the window is read back. The analyzer's window copy stays: every scan carries its own.
Result<WriteResult> TinySaDevice::write_generator_sweep(Parameter const &parameter, double wanted, WriteState &state) {
  double const sent = std::round(fit(parameter, wanted));
  auto const edge = parameter.id.substr(std::string_view{"generator.sweep."}.size());
  auto result = send_entry(parameter.id, "sweep " + edge + " " + format_plain(sent), sent != wanted, state);
  if(!taken(result)) {
    return result;
  }
  auto const body = ask("sweep", state.progress);
  if(!body.has_value()) {
    return std::unexpected(body.error());
  }
  auto const window = parse_window(value_line(*body));
  sweep_start_hz = window.has_value() ? std::optional{(*window)[0]} : std::nullopt;
  sweep_stop_hz = window.has_value() ? std::optional{(*window)[1]} : std::nullopt;
  generator_frequency_hz.reset(); // a sweep, not the one frequency last written
  state.round_check.emplace_back(state.index, sent);
  return result;
}

Result<WriteResult> TinySaDevice::write_generator_output(bool wanted, WriteState &state) {
  auto result = send_and_keep("generator.output", wanted ? "output on" : "output off", false, generator_output, wanted, state);
  // The device may have taken a switch-on whose reply was lost: it is not left emitting. An off that is not confirmed is
  // not off: the output reads on. The switch-on's error is the one to report.
  if(!result.has_value() && wanted && !generator_output) {
    generator_output = !ask("output off", state.progress).has_value();
  }
  return result;
}

// The calibration output is an RF output the device prints no state of. A switch-on whose reply does not come is followed by
// an off; an off that is not confirmed leaves the output reading on.
Result<WriteResult> TinySaDevice::write_calibration_output(std::string const &wanted, WriteState &state) {
  auto result = send_and_keep("calibration.output", "caloutput " + wanted, false, calibration_output, wanted, state);
  if(!result.has_value() && wanted != "off") {
    calibration_output = ask("caloutput off", state.progress).has_value() ? std::string{"off"} : wanted;
  }
  return result;
}

std::string TinySaDevice::measure_command() const {
  return "measure channel_power " + format_hz((start_hz + stop_hz) / 2) + " " + format_hz(channel_width_hz);
}

Result<WriteResult> TinySaDevice::write_measurement(std::string const &wanted, WriteState &state) {
  auto const low = ensure_low_input(state.progress);
  if(!low.has_value()) {
    return std::unexpected(low.error());
  }
  if(*low) { // the mode may have changed on the device, which resets these
    state.read_back_rbw = true;
    state.read_back_attenuation = true;
    state.read_back_sweep_time = true;
  }
  bool const switched_on = wanted == "channel_power";
  auto result = send_and_keep("measurement", switched_on ? measure_command() : "measure off", false, measurement, wanted, state);
  if(!taken(result)) {
    return result;
  }
  channel_power_dbm.reset();
  if(switched_on) { // the device set these for the measurement
    rbw_auto.reset();
    attenuation_auto.reset();
    state.read_back_rbw = true;
    state.read_back_attenuation = true;
    state.read_back_sweep_time = true;
    state.read_back_trace = true;
  } else if(auto const window = send_window(WindowPlan{.indices = {}, .clamped = {}, .start_hz = start_hz, .stop_hz = stop_hz}, state.progress);
            !window.has_value()) { // `measure off` leaves the measurement's window
    return std::unexpected(window.error());
  }
  return result;
}

Result<WriteResult> TinySaDevice::write_channel_width(Parameter const &parameter, double wanted, WriteState &state) {
  double const chosen = std::round(fit(parameter, wanted));
  double const held = std::exchange(channel_width_hz, chosen);
  if(!measuring()) {
    return accepted(parameter.id, chosen != wanted); // no device command: the next `measure` carries it
  }
  auto result = send_entry(parameter.id, measure_command(), chosen != wanted, state);
  if(!taken(result)) {
    channel_width_hz = held;
    return result;
  }
  state.read_back_rbw = true;
  state.read_back_sweep_time = true;
  return result;
}

// A number entry, already checked to be finite.
Result<WriteResult> TinySaDevice::apply_number(Parameter const &parameter, double wanted, WriteState &state) {
  Id const &id = parameter.id;
  double const chosen = fit(parameter, wanted);
  if(id == "sweep.points") {
    points = static_cast<std::int64_t>(chosen); // no device command; every scan sends it
    return accepted(id, chosen != wanted);
  }
  if(id == "rbw") {
    return write_rbw(parameter, wanted, state);
  }
  if(id == "attenuation") {
    double const steps = std::round(chosen);
    auto result = send_and_keep(id, "attenuate " + format_plain(steps), steps != wanted, attenuation_db, steps, state);
    if(taken(result)) {
      attenuation_auto = false;
      state.read_back_attenuation = true;
      state.round_check.emplace_back(state.index, steps);
    }
    return result;
  }
  if(id == "sweep_time" || id == "generator.sweep.time") { // the device's one sweep time
    auto result = send_and_keep(id, "sweeptime " + format_plain(chosen, sweep_time_decimals), chosen != wanted, sweep_time_s, chosen, state);
    if(taken(result)) {
      state.read_back_sweep_time = true;
      state.round_check.emplace_back(state.index, chosen);
    }
    return result;
  }
  if(id == "ref_level") {
    auto result = send_entry(id, "trace reflevel " + format_plain(wanted), false, state);
    if(taken(result)) {
      state.read_back_trace = true;
      state.round_check.emplace_back(state.index, wanted); // the device reads the level back unchanged, checked all the same
    }
    return result;
  }
  if(id == "display.range") {
    auto result = send_entry(id, "trace scale " + format_plain(chosen / display_divisions), chosen != wanted, state);
    if(taken(result)) {
      state.read_back_trace = true;
      state.round_check.emplace_back(state.index, chosen); // the device rounds the scale up to its ladder
    }
    return result;
  }
  if(id == "ext_gain") {
    auto result = send_and_keep(id, "ext_gain " + format_plain(chosen), chosen != wanted, ext_gain_db, chosen, state);
    if(taken(result)) {
      state.read_back_ext_gain = true;
      state.round_check.emplace_back(state.index, chosen);
    }
    return result;
  }
  if(id == "trigger.level") {
    return send_and_keep(id, "trigger " + format_plain(wanted), false, trigger_level_dbm, wanted, state);
  }
  if(id == "measurement.channel_width") {
    return write_channel_width(parameter, wanted, state);
  }
  if(id.starts_with("generator.sweep.")) {
    return write_generator_sweep(parameter, wanted, state);
  }
  if(id == "generator.modulation.period" || id == "generator.modulation.on_time") {
    return write_burst_time(parameter, wanted, state);
  }
  if(id == "generator.modulation.count" || id == "repeat") {
    return write_count(parameter, wanted, state);
  }
  return write_unreported(parameter, wanted, state);
}

// The whole counts: the bursts a trigger starts and the samples of a point.
Result<WriteResult> TinySaDevice::write_count(Parameter const &parameter, double wanted, WriteState &state) {
  auto const whole = std::llround(fit(parameter, wanted));
  bool const coerced = static_cast<double>(whole) != wanted;
  if(parameter.id == "generator.modulation.count") {
    return send_and_keep(parameter.id, "modulation count " + std::to_string(whole), coerced, burst_count, whole, state);
  }
  auto result = send_and_keep(parameter.id, "repeat " + std::to_string(whole), coerced, repeat, whole, state);
  if(taken(result)) {
    state.read_back_sweep_time = true; // more samples a point make the sweep longer
  }
  return result;
}

// The numbers the device does not report: the plugin's copy answers.
Result<WriteResult> TinySaDevice::write_unreported(Parameter const &parameter, double wanted, WriteState &state) {
  Id const &id = parameter.id;
  double const chosen = fit(parameter, wanted);
  struct Setting {
    std::string_view id;
    std::string_view command;
    std::optional<double> TinySaDevice::*copy;
    bool whole;
  };
  static constexpr std::array settings{
      Setting{.id = "generator.frequency", .command = "freq ", .copy = &TinySaDevice::generator_frequency_hz, .whole = true},
      Setting{.id = "generator.level", .command = "level ", .copy = &TinySaDevice::generator_level_dbm, .whole = false},
      Setting{.id = "generator.modulation.frequency", .command = "modulation freq ", .copy = &TinySaDevice::modulation_hz, .whole = true},
      Setting{.id = "generator.modulation.depth", .command = "modulation depth ", .copy = &TinySaDevice::modulation_depth, .whole = true},
      Setting{
          .id = "generator.modulation.deviation", .command = "modulation deviation ", .copy = &TinySaDevice::modulation_deviation_hz, .whole = true},
      Setting{.id = "generator.level_change", .command = "levelchange ", .copy = &TinySaDevice::level_change_db, .whole = false},
      Setting{.id = "direct.start", .command = "direct start ", .copy = &TinySaDevice::direct_start_hz, .whole = true},
      Setting{.id = "direct.stop", .command = "direct stop ", .copy = &TinySaDevice::direct_stop_hz, .whole = true},
  };
  std::span<Setting const> const known{settings};
  auto const setting = std::ranges::find(known, id, &Setting::id);
  if(setting == known.end()) {
    return rejected(id, "read-only");
  }
  double const sent = setting->whole ? std::round(chosen) : chosen;
  auto result = send_and_keep(id, std::string{setting->command} + format_plain(sent), sent != wanted, this->*(setting->copy), sent, state);
  if(taken(result) && id == "generator.frequency") {
    sweep_start_hz.reset(); // one frequency ends the sweep
    sweep_stop_hz.reset();
  }
  return result;
}

// A choice entry, already checked to be one of the schema's choices.
Result<WriteResult> TinySaDevice::apply_choice(Id const &id, std::string const &wanted, WriteState &state) {
  if(id == "mode") {
    return write_mode(wanted, state);
  }
  if(id == "measurement") {
    return write_measurement(wanted, state);
  }
  if(id == "calibration.output") {
    return write_calibration_output(wanted, state);
  }
  // The word-taking settings: the device takes the word silently, the plugin's copy answers.
  struct Setting {
    std::string_view id;
    std::string_view command;
    std::optional<std::string> TinySaDevice::*copy;
  };
  static constexpr std::array settings{
      Setting{.id = "spur_removal", .command = "spur ", .copy = &TinySaDevice::spur_removal},
      Setting{.id = "lna2", .command = "lna2 ", .copy = &TinySaDevice::lna2},
      Setting{.id = "agc", .command = "agc ", .copy = &TinySaDevice::agc},
      Setting{.id = "avoid", .command = "avoid ", .copy = &TinySaDevice::avoid},
      Setting{.id = "ultra", .command = "ultra ", .copy = &TinySaDevice::ultra},
      Setting{.id = "trigger.mode", .command = "trigger ", .copy = &TinySaDevice::trigger_mode},
      Setting{.id = "trace[1].mode", .command = "calc 1 ", .copy = &TinySaDevice::calc_mode},
      Setting{.id = "generator.modulation", .command = "modulation ", .copy = &TinySaDevice::modulation},
  };
  std::span<Setting const> const known{settings};
  auto const setting = std::ranges::find(known, id, &Setting::id);
  if(setting == known.end()) {
    return rejected(id, "read-only");
  }
  auto result = send_and_keep(id, std::string{setting->command} + wanted, false, this->*(setting->copy), wanted, state);
  if(taken(result) && id == "generator.modulation") {
    current_schema = build_schema(); // the burst's trigger action comes and goes with burst
    state.schema_changed = takes_burst;
  }
  if(taken(result) && id == "trace[1].mode") {
    state.read_back_calc = true; // the device prints the mode in caps; the read-back is the value
  }
  return result;
}

Result<WriteResult> TinySaDevice::apply_boolean(Id const &id, bool wanted, WriteState &state) {
  if(id == "continuous") {
    continuous = wanted; // no device command: acquire is what sends the scans
    return accepted(id, false);
  }
  if(id == "generator.output") {
    return write_generator_output(wanted, state);
  }
  if(id == "direct") {
    return send_and_keep(id, wanted ? "direct on" : "direct off", false, direct, wanted, state);
  }
  if(id == "generator.modulation.ctcss") {
    auto result = send_entry(id, wanted ? "modulation ctcss on" : "modulation ctcss off", false, state);
    if(taken(result)) {
      if(auto const error = refresh_ctcss(state.progress); !error.has_value()) {
        return std::unexpected(error.error());
      }
    }
    return result;
  }
  if(id == "preamp") {
    return send_and_keep(id, wanted ? "lna on" : "lna off", false, lna, wanted, state);
  }
  if(id == "rbw.auto") {
    auto result = send_and_keep(id, wanted ? "rbw auto" : "rbw " + format_khz(rbw_hz), false, rbw_auto, wanted, state);
    if(taken(result)) {
      state.read_back_rbw = true;
      state.read_back_sweep_time = true; // the device sets the sweep time from the span and the RBW it picked
    }
    return result;
  }
  auto result =
      send_and_keep(id, wanted ? "attenuate auto" : "attenuate " + format_plain(std::round(attenuation_db)), false, attenuation_auto, wanted, state);
  if(taken(result)) {
    state.read_back_attenuation = true;
  }
  return result;
}

// The write of one non-window entry against the current schema; an error ends the whole write.
Result<WriteResult> TinySaDevice::apply_entry(Id const &id, Value const &value, WriteState &state) {
  if(auto reason = check_change(current_schema.parameters, id, value); reason.has_value()) {
    return rejected(id, std::move(*reason));
  }
  Parameter const &parameter = *find_parameter(current_schema.parameters, id);
  if(auto const *flag = std::get_if<bool>(&value); flag != nullptr) {
    return apply_boolean(id, *flag, state);
  }
  if(auto const *word = std::get_if<std::string>(&value); word != nullptr) {
    return apply_choice(id, *word, state);
  }
  return apply_number(parameter, as_number(value).value_or(0), state); // check_change left only numbers
}

// Fills the entries' values: as read back for the taken ones, the one held for a rejected one; what the device rounds
// differently is coerced.
void TinySaDevice::report_read_back_values(WriteState &state) {
  for(WriteResult &result : state.results) {
    if(result.outcome != Outcome::rejected || find_parameter(current_schema.parameters, result.id) != nullptr) {
      result.value = value_of(result.id);
    }
  }
  for(auto const &[index, sent] : state.round_check) {
    if(auto const back = as_number(state.results[index].value); back.has_value() && *back != sent) {
      state.results[index].outcome = Outcome::coerced;
    }
  }
}

// The values the write changed, into the report; true when a shaping value moved.
bool TinySaDevice::collect_changes(Values const &before, WriteReport &report) {
  bool shapes_changed = false;
  for(auto const &[id, old_value] : before) {
    Parameter const *parameter = find_parameter(current_schema.parameters, id);
    if(parameter == nullptr) {
      continue; // the write left its mode
    }
    Value new_value = value_of(id);
    if(!same_value(new_value, old_value)) {
      report.changed.emplace_back(id, std::move(new_value));
      shapes_changed = shapes_changed || parameter->shapes_data;
    }
  }
  return shapes_changed;
}

// The window entries of a write: sent as one window, or all rejected.
Result<void> TinySaDevice::apply_window(Values const &changes, WindowPlan const &window, WriteState &state) {
  if(find_parameter(current_schema.parameters, "sweep.start") == nullptr) { // the mode has no window
    for(std::size_t const index : window.indices) {
      auto const &[id, value] = changes[index];
      state.results[index] = rejected(id, check_change(current_schema.parameters, id, value).value_or("not applied"));
    }
    return {};
  }
  // The derived window stays inside the model range (place_window_entry clamps it), so only the type and the negative
  // span can still reject the write.
  if(!window.valid_types || window.rejected || window.nonfinite) {
    reject_window_entries(changes, window, state.results);
    return {};
  }
  if(auto const sent = send_window(window, state.progress); !sent.has_value()) {
    return sent;
  }
  sweep_start_hz.reset(); // the window commands move the device's one sweep window
  sweep_stop_hz.reset();
  if(measuring()) { // the measurement follows the window's middle
    if(auto const again = ask(measure_command(), state.progress); !again.has_value()) {
      return std::unexpected(again.error());
    }
  }
  // The window lets the device recompute the auto RBW from the span and the sweep time from the span and RBW: both read
  // back once per write, whether or not the batch carried their own entry.
  state.read_back_rbw = true;
  state.read_back_sweep_time = true;
  for(std::size_t const index : window.indices) {
    report_window_entry(changes[index].first, index, window, state);
  }
  return {};
}

Result<WriteReport> TinySaDevice::write(Values const &changes, Progress &progress) {
  if(auto const kept = keep_pending_scan(progress); !kept.has_value()) { // the frame drops only if a shaping value changes
    return std::unexpected(kept.error());
  }
  WriteReport report;
  std::vector<WriteResult> results;
  results.reserve(changes.size());
  for(auto const &[id, value] : changes) {
    results.push_back(rejected(id, "not applied"));
  }
  std::vector<std::pair<std::size_t, double>> round_check; // entries whose device read-back may differ (coerced)
  WriteState state{.results = results, .round_check = round_check, .progress = progress};

  // The values of the mode's parameters now; the report compares them afterwards.
  Values before;
  for(Id const &id : readable_ids(current_schema)) {
    before.emplace_back(id, value_of(id));
  }

  auto const apply = [&](std::size_t index) -> Result<void> {
    state.index = index;
    auto applied = apply_entry(changes[index].first, changes[index].second, state);
    if(!applied.has_value()) {
      return std::unexpected(applied.error());
    }
    results[index] = std::move(*applied);
    return {};
  };

  // The window entries set one candidate, applied in request order, and go to the device ahead of the other entries: a
  // window change makes the device raise a sweeptime below the new span's minimum. A mode entry written before them
  // goes first, since the window belongs to the mode.
  WindowPlan const window = plan_window(changes);
  std::size_t const first_window = window.indices.empty() ? 0 : window.indices.front();
  auto const goes_first = [&](std::size_t index) { return index < first_window && changes[index].first == "mode"; };
  for(auto const index : iota(std::size_t{0}, first_window)) {
    if(goes_first(index)) {
      if(auto const done = apply(index); !done.has_value()) {
        return std::unexpected(done.error());
      }
    }
  }
  if(!window.indices.empty()) {
    if(auto const done = apply_window(changes, window, state); !done.has_value()) {
      return std::unexpected(done.error());
    }
  }
  for(auto const index : iota(std::size_t{0}, changes.size())) {
    if(goes_first(index) || std::ranges::find(window.indices, index) != window.indices.end()) {
      continue;
    }
    if(auto const done = apply(index); !done.has_value()) {
      return std::unexpected(done.error());
    }
  }

  if(auto const error = read_back_entries(state, progress); !error.has_value()) {
    return std::unexpected(error.error());
  }
  report_read_back_values(state);
  bool const shapes_changed = collect_changes(before, report);
  if(shapes_changed) {
    ++settings_sequence;   // the counter moves with every shaping change
    pending_frame.reset(); // a write that shapes data drops the pending frame
  }
  report.schema_changed = state.schema_changed;
  report.results = std::move(results);
  report.settings_sequence = settings_sequence;
  return report;
}

// `capture` prints the screen's pixels after the echo, then the prompt. The pixels are binary and may hold the prompt's
// bytes, so the reply is complete when it has its length.
Result<Bytes> TinySaDevice::capture_screen(Progress &progress) {
  bool const basic = model == Model::basic;
  std::uint32_t const width = basic ? basic_screen_width : ultra_screen_width;
  std::uint32_t const height = basic ? basic_screen_height : ultra_screen_height;
  std::size_t const size = std::size_t{width} * height * 2;
  auto const written = stream->write(std::string{"capture\r"});
  if(!written.has_value()) {
    return std::unexpected(to_device_error(written.error()));
  }
  std::string_view constexpr echo = "capture\r\n";
  auto const deadline = std::chrono::steady_clock::now() + capture_wait;
  std::string reply;
  for(;;) {
    if(auto const stop = progress.stop_requested(); stop == StopReason::close || stop == StopReason::cancel) {
      return std::unexpected(Error{.code = Code::cancelled, .message = "tinysa: the capture was ended", .id = ""});
    }
    if(std::chrono::steady_clock::now() >= deadline) {
      return std::unexpected(device_error("the screen did not come in full"));
    }
    auto const got = stream->read_until(prompt, slice);
    if(!got.has_value()) {
      if(got.error().status == transport::Status::timeout) {
        continue;
      }
      return std::unexpected(to_device_error(got.error()));
    }
    reply += *got;
    auto const start = reply.find(echo);
    if(start == std::string::npos) {
      reply.clear(); // the late reply of an earlier command
      continue;
    }
    if(reply.size() - start - echo.size() >= size + prompt.size()) {
      return png_of_rgb565(std::string_view{reply}.substr(start + echo.size(), size), width, height);
    }
  }
}

Result<Values> TinySaDevice::run(Id const &action, Values const &arguments, Progress &progress) {
  (void)arguments; // no action takes any
  if(std::ranges::find(current_schema.actions, action, &Action::id) == current_schema.actions.end()) {
    return std::unexpected(Error{.code = Code::invalid_argument, .message = "tinysa: unknown action", .id = action});
  }
  if(auto const kept = keep_pending_scan(progress); !kept.has_value()) {
    return std::unexpected(kept.error());
  }
  if(action == "screen.capture") {
    auto png = capture_screen(progress);
    if(!png.has_value()) {
      return std::unexpected(png.error());
    }
    return Values{{"screen.png", Value{std::move(*png)}}};
  }
  if(action == "generator.burst_trigger") {
    if(auto const sent = ask("modulation trigger", progress); !sent.has_value()) {
      return std::unexpected(sent.error());
    }
    return Values{};
  }
  armed = true; // single_sweep: acquire delivers the armed scan
  return Values{};
}

} // namespace rfbench::plugins::tinysa
