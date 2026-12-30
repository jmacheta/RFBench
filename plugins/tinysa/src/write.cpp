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

// The value is filled in as the report is made.
WriteResult accepted(Id const &id, bool coerced) {
  return WriteResult{.id = id, .outcome = coerced ? Outcome::coerced : Outcome::applied, .value = Value{}, .message = ""};
}

bool taken(Result<WriteResult> const &result) { return result.has_value() && result->outcome != Outcome::rejected; }

// Coerced to the nearest limit.
double fit(Parameter const &parameter, double wanted) {
  return parameter.ranges.empty() ? wanted : std::clamp(wanted, parameter.ranges.front().min, parameter.ranges.front().max);
}

} // namespace

// Rejected when the device answered `?` or its usage line; an error when the call itself could not go on.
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

Result<void> TinySaDevice::read_back_entries(WriteState &state, Progress &progress) {
  constexpr std::array<std::pair<unsigned, Result<void> (TinySaDevice::*)(Progress &)>, 6> refreshers{{
      {read_rbw, &TinySaDevice::refresh_rbw},
      {read_attenuation, &TinySaDevice::refresh_attenuation},
      {read_sweep_time, &TinySaDevice::refresh_sweep_time},
      {read_trace, &TinySaDevice::refresh_trace},
      {read_ext_gain, &TinySaDevice::refresh_ext_gain},
      {read_calc, &TinySaDevice::refresh_calc},
  }};
  for(auto const &[owed, refresh] : refreshers) {
    if((state.read_back & owed) == 0) {
      continue;
    }
    if(auto const done = (this->*refresh)(progress); !done.has_value()) {
      return done;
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
    state.read_back |= read_rbw | read_sweep_time; // the device sets the sweep time from the span and the RBW
    state.round_check.emplace_back(state.index, chosen);
  }
  return result;
}

// Each mode has a schema of its own.
Result<WriteResult> TinySaDevice::write_mode(std::string const &wanted, WriteState &state) {
  auto result = send_entry("mode", wanted == "analyzer" ? "mode low input" : "mode low output", false, state);
  if(!taken(result)) {
    return result;
  }
  mode = wanted; // the device prints no mode
  current_schema = build_schema();
  forget_reset_settings();
  state.read_back |= read_rbw | read_attenuation | read_sweep_time;
  measurement.reset();
  if(!in_generator_mode()) {
    if(auto const window = confirm_window(state.progress); !window.has_value()) {
      mode.reset(); // the next acquisition sends the mode and reads the window again
      return std::unexpected(window.error());
    }
  }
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
  return result;
}

// The usage line lists the words the firmware takes; a firmware with ctcss prints its state.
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

// The device keeps the on time a microsecond inside the period and moves it without saying, so the plugin does the same.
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

// The generator's sweep is the device's sweep window in that mode, and the device moves the other edge as it needs: it is
// read back. The analyzer's copy stays, as every scan carries its own.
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
  // The device may have taken a switch-on whose reply was lost: it is not left emitting. An off that is not confirmed leaves
  // the output reading on.
  if(!result.has_value() && wanted && !generator_output) {
    generator_output = !ask("output off", state.progress).has_value();
  }
  return result;
}

// The device prints no state of it. A switch-on without a reply is followed by an off; an off that is not confirmed leaves
// the output reading on.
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
    state.read_back |= read_rbw | read_attenuation | read_sweep_time;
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
    state.read_back |= read_rbw | read_attenuation | read_sweep_time | read_trace;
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
  state.read_back |= read_rbw | read_sweep_time;
  return result;
}

// Already checked to be finite.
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
  if(id == "display.range") {
    auto result = send_entry(id, "trace scale " + format_plain(chosen / display_divisions), chosen != wanted, state);
    if(taken(result)) {
      state.read_back |= read_trace;
      state.round_check.emplace_back(state.index, chosen); // the device rounds the scale up to its ladder
    }
    return result;
  }
  if(id == "measurement.channel_width") {
    return write_channel_width(parameter, wanted, state);
  }
  if(id.starts_with("generator.sweep.") && id != "generator.sweep.time") { // the time is the device's one sweep time
    return write_generator_sweep(parameter, wanted, state);
  }
  if(id == "generator.modulation.period" || id == "generator.modulation.on_time") {
    return write_burst_time(parameter, wanted, state);
  }
  return write_setting(parameter, wanted, state);
}

Result<WriteResult> TinySaDevice::write_setting(Parameter const &parameter, double wanted, WriteState &state) {
  Id const &id = parameter.id;
  Setting const *const setting = find_setting(id);
  if(setting == nullptr || setting->command.empty()) {
    return rejected(id, "read-only");
  }
  double const chosen = fit(parameter, wanted);
  double const sent = setting->whole ? std::round(chosen) : chosen;
  auto result = send_entry(id, std::string{setting->command} + format_plain(sent, setting->decimals), sent != wanted, state);
  if(!taken(result)) {
    return result;
  }
  keep(setting->copy, Value{sent});
  state.read_back |= setting->read_back;
  if(setting->read_back != 0) {
    state.round_check.emplace_back(state.index, sent); // the device may round it
  }
  if(id == "attenuation") {
    attenuation_auto = false;
  }
  if(id == "generator.frequency") {
    sweep_start_hz.reset(); // one frequency ends the sweep
    sweep_stop_hz.reset();
  }
  return result;
}

// Already checked against the schema's choices.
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
  Setting const *const setting = find_setting(id);
  if(setting == nullptr || setting->command.empty()) {
    return rejected(id, "read-only");
  }
  // The device takes the word silently, so the plugin's copy answers.
  auto result = send_entry(id, std::string{setting->command} + wanted, false, state);
  if(!taken(result)) {
    return result;
  }
  keep(setting->copy, Value{wanted});
  state.read_back |= setting->read_back;
  if(id == "generator.modulation") {
    current_schema = build_schema(); // the burst's trigger action comes and goes with burst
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
  if(id == "generator.modulation.ctcss") {
    auto result = send_entry(id, wanted ? "modulation ctcss on" : "modulation ctcss off", false, state);
    if(taken(result)) {
      if(auto const error = refresh_ctcss(state.progress); !error.has_value()) {
        return std::unexpected(error.error());
      }
    }
    return result;
  }
  if(id == "rbw.auto") {
    auto result = send_and_keep(id, wanted ? "rbw auto" : "rbw " + format_khz(rbw_hz), false, rbw_auto, wanted, state);
    if(taken(result)) {
      state.read_back |= read_rbw | read_sweep_time; // the device sets the sweep time from the span and the RBW it picked
    }
    return result;
  }
  if(id == "attenuation.auto") {
    auto result = send_and_keep(id, wanted ? "attenuate auto" : "attenuate " + format_plain(std::round(attenuation_db)), false, attenuation_auto,
                                wanted, state);
    if(taken(result)) {
      state.read_back |= read_attenuation;
    }
    return result;
  }
  Setting const *const setting = find_setting(id);
  if(setting == nullptr || setting->command.empty()) {
    return rejected(id, "read-only");
  }
  auto result = send_entry(id, std::string{setting->command} + (wanted ? "on" : "off"), false, state);
  if(taken(result)) {
    keep(setting->copy, Value{wanted});
  }
  return result;
}

// An error ends the whole write.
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

// What the device rounds differently is coerced.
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

void TinySaDevice::collect_changes(Values const &before, WriteReport &report) {
  for(auto const &[id, old_value] : before) {
    if(find_parameter(current_schema.parameters, id) == nullptr) {
      continue; // the write left its mode
    }
    Value new_value = value_of(id);
    if(!same_value(new_value, old_value)) {
      report.changed.emplace_back(id, std::move(new_value));
    }
  }
}

// Sent as one window, or all rejected.
Result<void> TinySaDevice::apply_window(Values const &changes, WindowPlan const &window, WriteState &state) {
  if(find_parameter(current_schema.parameters, "sweep.start") == nullptr) { // the mode has no window
    for(std::size_t const index : window.indices) {
      auto const &[id, value] = changes[index];
      state.results[index] = rejected(id, check_change(current_schema.parameters, id, value).value_or("not applied"));
    }
    return {};
  }
  // place_window_entry keeps the window inside the model range, so only these can still reject it.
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
  // The device recomputes the auto RBW and the sweep time from the span.
  state.read_back |= read_rbw | read_sweep_time;
  for(std::size_t const index : window.indices) {
    report_window_entry(changes[index].first, index, window, state);
  }
  return {};
}

Result<WriteReport> TinySaDevice::write(Values const &changes, Progress &progress) {
  auto report = write_values(changes, progress);
  note_changes(true); // the entries before a failed one hold
  if(report.has_value()) {
    report->settings_sequence = settings_sequence;
  }
  return report;
}

Result<WriteReport> TinySaDevice::write_values(Values const &changes, Progress &progress) {
  if(auto const kept = keep_pending_scan(progress); !kept.has_value()) { // the frame drops only if a shaping value changes
    return std::unexpected(kept.error());
  }
  WriteReport report;
  std::vector<WriteResult> results;
  results.reserve(changes.size());
  for(auto const &[id, value] : changes) {
    results.push_back(rejected(id, "not applied"));
  }
  std::vector<std::pair<std::size_t, double>> round_check; // entries whose device read-back may differ
  WriteState state{.results = results, .round_check = round_check, .progress = progress};

  // The report compares them afterwards.
  Schema const schema_before = current_schema;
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

  // Ahead of the other entries: a window change makes the device raise a sweeptime below the new span's minimum. A mode entry
  // written before them goes first, since the window belongs to the mode.
  WindowPlan window = plan_window(changes);
  std::size_t const first_window = window.indices.empty() ? 0 : window.indices.front();
  auto const goes_first = [&](std::size_t index) { return index < first_window && changes[index].first == "mode"; };
  for(auto const index : iota(std::size_t{0}, first_window)) {
    if(goes_first(index)) {
      if(auto const done = apply(index); !done.has_value()) {
        return std::unexpected(done.error());
      }
      window = plan_window(changes); // a mode may bring a window of its own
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
  collect_changes(before, report);
  report.schema_changed = current_schema != schema_before;
  report.results = std::move(results);
  return report;
}

// The pixels are binary and may hold the prompt's bytes, so the reply is complete when it has its length.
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
