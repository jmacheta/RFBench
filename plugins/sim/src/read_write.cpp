#include "sim_internal.hpp"

#include "rfbench/device/helpers.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace rfbench::plugins::sim {

using namespace rfbench::device;

namespace {

// The span divided by this, coerced to the ladder.
constexpr double auto_rbw_divisor = 500.0;

// Null for another id.
double *modulation_setting(ToneModulation &modulation, Id const &id) {
  for(auto const &[name, value] : std::initializer_list<std::pair<std::string_view, double *>>{{"tone.am.depth", &modulation.am_depth},
                                                                                               {"tone.am.rate", &modulation.am_rate_hz},
                                                                                               {"tone.fm.deviation", &modulation.fm_deviation_hz},
                                                                                               {"tone.fm.rate", &modulation.fm_rate_hz},
                                                                                               {"tone.pm.deviation", &modulation.pm_deviation_rad},
                                                                                               {"tone.pm.rate", &modulation.pm_rate_hz},
                                                                                               {"tone.psk.symbol_rate", &modulation.psk_rate_hz}}) {
    if(id == name) {
      return value;
    }
  }
  return nullptr;
}

// write fills in the value the device holds.
WriteResult rejected(Id const &id, std::string message) {
  return WriteResult{.id = id, .outcome = Outcome::rejected, .value = Value{}, .message = std::move(message)};
}

} // namespace

double *SimDevice::extra_setting(Id const &id) {
  for(auto const &[name, value] : std::initializer_list<std::pair<std::string_view, double *>>{{"tone.harmonics", &extras.harmonics_dbc},
                                                                                               {"spur.frequency", &extras.spur_hz},
                                                                                               {"spur.level", &extras.spur_dbm},
                                                                                               {"tone.pulse.duty", &extras.duty_percent},
                                                                                               {"tone.pulse.period", &extras.period_s}}) {
    if(id == name) {
      return value;
    }
  }
  return nullptr;
}

Result<Values> SimDevice::read(std::span<Id const> ids, Progress &progress) {
  if(!first_read_done) {
    first_read_done = true;
    if(options.fail_open) {
      return std::unexpected(Error{.code = Code::io_error, .message = "sim: the first read failed", .id = ""});
    }
  }
  if(auto const error = wait_for_pending_sweep(progress); error.has_value()) {
    return std::unexpected(*error);
  }
  recompute_derived();
  Values values{};
  if(ids.empty()) {
    for(Parameter const &parameter : schema_for(mode).parameters) {
      if(parameter.access != Access::write) {
        values.emplace_back(parameter.id, value_of(parameter.id));
      }
    }
    return values;
  }
  for(Id const &id : ids) {
    if(find_parameter(schema_for(mode).parameters, id) == nullptr) {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: not a parameter of this mode", .id = id});
    }
    values.emplace_back(id, value_of(id));
  }
  return values;
}

Result<WriteReport> SimDevice::write(Values const &changes, Progress &progress) {
  WriteReport report{};
  if(++writes == options.reject_write) {
    for(auto const &[id, value] : changes) {
      report.results.push_back(rejected(id, "sim: rejected on request"));
      report.results.back().value = value_of(id);
    }
    report.settings_sequence = settings_sequence;
    return report;
  }
  std::vector<std::pair<Id, Value>> touched{}; // each id at most once, with the value it had before this write
  auto touch = [&](Id const &id) {
    if(find_parameter(schema_for(mode).parameters, id) != nullptr &&
       std::ranges::none_of(touched, [&](auto const &entry) { return entry.first == id; })) {
      touched.emplace_back(id, value_of(id));
    }
  };
  for(Id const &id : {Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"rbw.auto"}, Id{"vbw"}, Id{"vbw.auto"},
                      Id{"sweep_time"}, Id{"sweep_time.auto"}, Id{"ref_level"}, Id{"noise_floor"}}) {
    touch(id); // the side effects of a change land on these: the autos follow the span and RBW, the noise floor
               // the RBW, a unit write converts ref_level
  }

  WindowPlan const window = plan_window(changes, start_hz, stop_hz);

  for(auto const &[id, value] : changes) {
    touch(id);
    WriteResult result = apply_change(id, value, window);
    if(result.outcome == Outcome::rejected) {
      result.value = value_of(id);
    }
    report.results.push_back(std::move(result));
  }

  if(std::ranges::any_of(report.results, [](WriteResult const &result) { return is_window_id(result.id) && result.outcome != Outcome::rejected; })) {
    start_hz = window.start; // the entries of one write land as one window
    stop_hz = window.stop;
  }
  recompute_derived();
  bool shapes_changed = false;
  bool schema_changed = false;
  bool mode_changed = false;
  Schema const now = schema_for(mode);
  for(auto const &[id, old_value] : touched) {
    Value new_value = value_of(id);
    if(!same_value(new_value, old_value)) {
      auto const *const parameter = find_parameter(now.parameters, id);
      shapes_changed = shapes_changed || parameter == nullptr || parameter->shapes_data;
      schema_changed = schema_changed || id == "mode" || id == "trace[2].enabled" || id == "unit.power";
      mode_changed = mode_changed || id == "mode";
      report.changed.emplace_back(id, std::move(new_value));
    }
  }
  if(mode_changed) {
    armed_once = false; // an arm belongs to the mode that armed it
  }
  // A shaping change aborts a pending sweep; any other write waits it out and keeps its frame for the next acquire.
  if(shapes_changed) {
    if(pending.running) {
      pending.running = false;
      clear_busy(progress);
    }
  } else if(auto const error = wait_for_pending_sweep(progress); error.has_value()) {
    return std::unexpected(*error);
  }

  if(shapes_changed) {
    ++settings_sequence;
    power_history.clear();
    max_hold_dbm.clear();
    held_sequence = 0;
    iq_blocks = 0;
    iq_time_s = 0; // the iq stream restarts and x starts again at 0
  }
  drives_cable = drives_cable || mode == Mode::generator;
  if(drives_cable) {
    set_cable_signal({.on = mode == Mode::generator && generator_output, .hz = generator_hz, .dbm = generator_dbm});
  }
  report.schema_changed = schema_changed;
  report.settings_sequence = settings_sequence;
  return report;
}

bool SimDevice::known_in_any_mode(Id const &id) const {
  return std::ranges::any_of(std::array{Mode::analyzer, Mode::generator, Mode::iq, Mode::dpx},
                             [&](Mode candidate) { return find_parameter(schema_for(candidate).parameters, id) != nullptr; });
}

WriteResult SimDevice::apply_change(Id const &id, Value const &value, WindowPlan const &window) {
  Schema const schema = schema_for(mode);
  Parameter const *const parameter = find_parameter(schema.parameters, id);
  if(parameter == nullptr && known_in_any_mode(id)) {
    return rejected(id, "not a parameter in this mode");
  }
  if(auto reason = check_change(schema.parameters, id, value); reason.has_value()) {
    return rejected(id, *reason);
  }
  if(id == "mode") {
    return write_mode(id, value);
  }
  switch(parameter->type) {
  case Type::real:
    return write_real(id, value, window);
  case Type::integer:
    return write_integer(id, std::get<std::int64_t>(value));
  case Type::boolean:
    return write_boolean(id, std::get<bool>(value));
  case Type::choice:
    return write_choice(id, std::get<std::string>(value));
  default:
    return rejected(id, "not writable");
  }
}

WriteResult SimDevice::write_mode(Id const &id, Value const &value) {
  mode = mode_from(std::get<std::string>(value));
  return WriteResult{.id = id, .outcome = Outcome::applied, .value = value, .message = ""};
}

WriteResult SimDevice::write_real(Id const &id, Value const &value, WindowPlan const &window) {
  if(is_window_id(id) && window.rejected) {
    // The negative span rejects every window entry of the write.
    return rejected(id, "the window must end above its start");
  }
  double const wanted = as_number(value).value_or(0.0); // the entry check let only numbers through
  if(id == "rbw") {
    double const coerced = nearest_on_log_scale(wanted, rbw_ladder());
    rbw_hz = coerced;
    rbw_auto = false;
    return WriteResult{.id = id, .outcome = wanted == coerced ? Outcome::applied : Outcome::coerced, .value = Value{coerced}, .message = ""};
  }
  if(id == "vbw") {
    double const coerced = nearest_on_log_scale(wanted, rbw_ladder());
    vbw_hz = coerced;
    vbw_auto = false;
    return WriteResult{.id = id, .outcome = wanted == coerced ? Outcome::applied : Outcome::coerced, .value = Value{coerced}, .message = ""};
  }
  double *setting = modulation_setting(modulation, id);
  if(setting == nullptr) {
    setting = extra_setting(id);
  }
  if(setting != nullptr) {
    Schema const now = schema_for(mode);
    Range const range = find_parameter(now.parameters, id)->ranges.front();
    double const clamped = std::clamp(wanted, range.min, range.max);
    *setting = clamped;
    return WriteResult{.id = id, .outcome = clamped == wanted ? Outcome::applied : Outcome::coerced, .value = Value{clamped}, .message = ""};
  }
  if(id == "iq.sample_rate") {
    double const coerced = nearest_on_log_scale(wanted, iq_sample_rates);
    iq_sample_rate_hz = coerced;
    return WriteResult{.id = id, .outcome = wanted == coerced ? Outcome::applied : Outcome::coerced, .value = Value{coerced}, .message = ""};
  }
  if(id == "gain" || id == "gain.lna" || id == "gain.pga") {
    return write_cable_gain(id, wanted);
  }
  if(id == "tone.frequency" || id == "generator.frequency" || id == "iq.center") {
    return write_frequency(id, value, wanted);
  }
  if(is_window_id(id)) {
    return write_window(id, wanted, window);
  }
  if(id == "ref_level") {
    ref_level = std::clamp(wanted, from_dbm(min_ref_level_dbm, unit), from_dbm(max_ref_level_dbm, unit));
    return WriteResult{.id = id, .outcome = ref_level == wanted ? Outcome::applied : Outcome::coerced, .value = Value{ref_level}, .message = ""};
  }
  if(id == "display.range") {
    double const clamped = std::clamp(wanted, min_display_range_db, max_display_range_db);
    display_range_db = clamped;
    return clamped == wanted ? WriteResult{.id = id, .outcome = Outcome::applied, .value = Value{clamped}, .message = ""}
                             : WriteResult{.id = id, .outcome = Outcome::coerced, .value = Value{clamped}, .message = "outside 10-200, clamped"};
  }
  if(id == "sweep_time") {
    double const clamped = std::clamp(wanted, min_sweep_time_s, max_sweep_time_s);
    sweep_time_s = clamped;
    sweep_time_auto = false;
    return clamped == wanted ? WriteResult{.id = id, .outcome = Outcome::applied, .value = Value{clamped}, .message = ""}
                             : WriteResult{.id = id, .outcome = Outcome::coerced, .value = Value{clamped}, .message = "outside 0.01-600 s, clamped"};
  }
  if(id == "tone.level" || id == "generator.level") {
    if(id == "tone.level") {
      tone_dbm = wanted;
    } else {
      generator_dbm = wanted;
    }
    return WriteResult{.id = id, .outcome = Outcome::applied, .value = value, .message = ""};
  }
  return rejected(id, "not writable");
}

WriteResult SimDevice::write_frequency(Id const &id, Value const &value, double wanted) {
  if(wanted < 0 || wanted > max_frequency_hz) {
    double const clamped = std::clamp(wanted, 0.0, max_frequency_hz);
    if(id == "tone.frequency") {
      tone_hz = clamped;
    } else if(id == "generator.frequency") {
      generator_hz = clamped;
    } else {
      iq_center_hz = clamped;
    }
    return WriteResult{.id = id, .outcome = Outcome::coerced, .value = Value{clamped}, .message = "outside 0-6 GHz, clamped"};
  }
  if(id == "tone.frequency") {
    tone_hz = wanted;
  } else if(id == "generator.frequency") {
    generator_hz = wanted;
  } else {
    iq_center_hz = wanted;
  }
  return WriteResult{.id = id, .outcome = Outcome::applied, .value = value, .message = ""};
}

WriteResult SimDevice::write_window(Id const &id, double wanted, WindowPlan const &window) {
  if(window.coerced) {
    // The window entries of a coerced write report the window the device holds, not their own value.
    double ends_with = 0;
    if(id == "sweep.start") {
      ends_with = window.start;
    } else if(id == "sweep.stop") {
      ends_with = window.stop;
    } else if(id == "sweep.center") {
      ends_with = (window.start + window.stop) / 2;
    } else {
      ends_with = window.stop - window.start;
    }
    return WriteResult{.id = id, .outcome = Outcome::coerced, .value = Value{ends_with}, .message = "the window collapsed onto the written edge"};
  }
  if(id == "sweep.start") {
    double const edge = std::clamp(wanted, 0.0, max_frequency_hz);
    start_hz = edge;
    return edge == wanted ? WriteResult{.id = id, .outcome = Outcome::applied, .value = Value{edge}, .message = ""}
                          : WriteResult{.id = id, .outcome = Outcome::coerced, .value = Value{edge}, .message = "the window was clamped to 0-6 GHz"};
  }
  if(id == "sweep.stop") {
    double const edge = std::clamp(wanted, 0.0, max_frequency_hz);
    stop_hz = edge;
    return edge == wanted ? WriteResult{.id = id, .outcome = Outcome::applied, .value = Value{edge}, .message = ""}
                          : WriteResult{.id = id, .outcome = Outcome::coerced, .value = Value{edge}, .message = "the window was clamped to 0-6 GHz"};
  }
  if(id == "sweep.center") {
    double const span = stop_hz - start_hz;
    auto const raw_start = wanted - (span / 2); // the derived window stays inside 0-6 GHz (the schema range)
    auto const raw_stop = wanted + (span / 2);
    std::tie(start_hz, stop_hz) = window_around(wanted, span, 0.0, max_frequency_hz);
    bool const moved = start_hz != raw_start || stop_hz != raw_stop;
    return WriteResult{.id = id,
                       .outcome = moved ? Outcome::coerced : Outcome::applied,
                       .value = Value{(start_hz + stop_hz) / 2},
                       .message = moved ? "the window was clamped to 0-6 GHz" : ""};
  }
  double const center = (start_hz + stop_hz) / 2;
  auto const raw_start = center - (wanted / 2);
  auto const raw_stop = center + (wanted / 2);
  start_hz = std::clamp(raw_start, 0.0, max_frequency_hz);
  stop_hz = std::clamp(raw_stop, 0.0, max_frequency_hz);
  bool const moved = start_hz != raw_start || stop_hz != raw_stop;
  return WriteResult{.id = id,
                     .outcome = moved ? Outcome::coerced : Outcome::applied,
                     .value = Value{stop_hz - start_hz},
                     .message = moved ? "the window was clamped to 0-6 GHz" : ""};
}

WriteResult SimDevice::write_integer(Id const &id, std::int64_t wanted) {
  if(id == "sweep.points") {
    std::int64_t const clamped = std::clamp<std::int64_t>(wanted, min_sweep_points, max_sweep_points);
    points = clamped;
    return clamped == wanted ? WriteResult{.id = id, .outcome = Outcome::applied, .value = Value{clamped}, .message = ""}
                             : WriteResult{.id = id, .outcome = Outcome::coerced, .value = Value{clamped}, .message = "outside 11-10001, clamped"};
  }
  if(id == "iq.overflow_every") {
    std::int64_t const clamped = std::clamp<std::int64_t>(wanted, 0, 1000);
    iq_overflow_every = clamped;
    return clamped == wanted ? WriteResult{.id = id, .outcome = Outcome::applied, .value = Value{clamped}, .message = ""}
                             : WriteResult{.id = id, .outcome = Outcome::coerced, .value = Value{clamped}, .message = "outside 0-1000, clamped"};
  }
  return rejected(id, "not writable");
}

WriteResult SimDevice::write_boolean(Id const &id, bool wanted) {
  if(id == "rbw.auto") {
    rbw_auto = wanted;
  } else if(id == "vbw.auto") {
    vbw_auto = wanted;
  } else if(id == "sweep_time.auto") {
    sweep_time_auto = wanted;
  } else if(id == "trace[2].enabled") {
    trace2 = wanted;
  } else if(id == "continuous") {
    continuous = wanted;
  } else if(id == "generator.output") {
    generator_output = wanted;
  } else {
    // a boolean the write does not handle is never reported applied
    return rejected(id, "not writable");
  }
  return WriteResult{.id = id, .outcome = Outcome::applied, .value = Value{wanted}, .message = ""};
}

WriteResult SimDevice::write_choice(Id const &id, std::string const &wanted) {
  if(id == "detector") {
    detector = wanted;
  } else if(id == "trace[1].mode") {
    trace_mode = wanted;
  } else if(id == "tone.modulation") {
    modulation.kind = wanted;
  } else if(id == "antenna") {
    antenna = wanted;
  } else {
    // The reference-level number converts with the unit, as the FSH does, so the axis stays on the trace.
    ref_level = from_dbm(to_dbm(unit, ref_level), wanted);
    unit = wanted;
  }
  return WriteResult{.id = id, .outcome = Outcome::applied, .value = Value{wanted}, .message = ""};
}

Result<Values> SimDevice::run(Id const &action, Values const &arguments, Progress &progress) {
  (void)arguments; // no sim action takes arguments
  if(auto const error = wait_for_pending_sweep(progress); error.has_value()) {
    return std::unexpected(*error);
  }
  if(action == "single_sweep") {
    if(mode != Mode::analyzer) { // an analyzer action; it is absent from the other modes' schemas
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: single_sweep belongs to the analyzer", .id = action});
    }
    armed_once = true;
    return Values{};
  }
  if(action == "self_test") {
    double const total_s = 5.0 / options.speed;
    auto const test_start = clock.now();
    for(auto tenth : iota(1, 11)) {
      auto const tick = test_start + seconds_duration(total_s * static_cast<double>(tenth) / 10.0);
      if(StopReason const stop = wait_until(tick, progress); stop != StopReason::none) {
        return std::unexpected(Error{.code = Code::cancelled, .message = "sim: the self test was cancelled", .id = action});
      }
      progress.report(static_cast<double>(tenth) / 10.0, "self test");
    }
    return Values{{Id{"result"}, Value{std::string{"pass"}}}};
  }
  return std::unexpected(Error{.code = Code::invalid_argument, .message = "sim: unknown action", .id = action});
}

Value SimDevice::value_of(Id const &id) const {
  if(id == "mode") {
    return Value{mode_name(mode)};
  }
  if(id == "sweep.start") {
    return Value{start_hz};
  }
  if(id == "sweep.stop") {
    return Value{stop_hz};
  }
  if(id == "sweep.center") {
    return Value{(start_hz + stop_hz) / 2};
  }
  if(id == "sweep.span") {
    return Value{stop_hz - start_hz};
  }
  if(id == "sweep.points") {
    return Value{points};
  }
  if(id == "rbw") {
    return Value{rbw_hz};
  }
  if(id == "rbw.auto") {
    return Value{rbw_auto};
  }
  if(id == "vbw") {
    return Value{vbw_hz};
  }
  if(id == "vbw.auto") {
    return Value{vbw_auto};
  }
  for(auto const &[name, value] : std::initializer_list<std::pair<std::string_view, double>>{{"tone.harmonics", extras.harmonics_dbc},
                                                                                             {"spur.frequency", extras.spur_hz},
                                                                                             {"spur.level", extras.spur_dbm},
                                                                                             {"tone.pulse.duty", extras.duty_percent},
                                                                                             {"tone.pulse.period", extras.period_s}}) {
    if(id == name) {
      return Value{value};
    }
  }
  if(id == "detector") {
    return Value{detector};
  }
  if(id == "trace[1].mode") {
    return Value{trace_mode};
  }
  if(id == "sweep_time") {
    return Value{sweep_time_s};
  }
  if(id == "sweep_time.auto") {
    return Value{sweep_time_auto};
  }
  if(id == "unit.power") {
    return Value{unit};
  }
  if(id == "ref_level") {
    return Value{ref_level};
  }
  if(id == "display.range") {
    return Value{display_range_db};
  }
  if(id == "trace[2].enabled") {
    return Value{trace2};
  }
  if(id == "continuous") {
    return Value{continuous};
  }
  if(id == "tone.frequency") {
    return Value{tone_hz};
  }
  if(id == "tone.level") {
    return Value{tone_dbm};
  }
  if(id == "tone.modulation") {
    return Value{modulation.kind};
  }
  ToneModulation settings = modulation;
  if(double const *const setting = modulation_setting(settings, id); setting != nullptr) {
    return Value{*setting};
  }
  if(id == "noise_floor") {
    return Value{noise_floor_dbm(rbw_hz)};
  }
  if(id == "max_input_level") {
    return Value{max_input_level_dbm};
  }
  if(id == "enbw_ratio") {
    return Value{enbw_ratio};
  }
  if(id == "generator.frequency") {
    return Value{generator_hz};
  }
  if(id == "generator.level") {
    return Value{generator_dbm};
  }
  if(id == "generator.output") {
    return Value{generator_output};
  }
  if(id == "iq.center") {
    return Value{iq_center_hz};
  }
  if(id == "iq.sample_rate") {
    return Value{iq_sample_rate_hz};
  }
  if(id == "iq.overflow_every") {
    return Value{iq_overflow_every};
  }
  return cable_value(id).value_or(Value{});
}

void SimDevice::recompute_derived() {
  double const span = stop_hz - start_hz;
  if(rbw_auto) {
    rbw_hz = nearest_on_log_scale(span / auto_rbw_divisor, rbw_ladder());
  }
  if(vbw_auto) {
    vbw_hz = rbw_hz;
  }
  if(sweep_time_auto) {
    double const auto_sweep_time_s = span <= 0 ? min_sweep_s : 2.0 * span / (rbw_hz * rbw_hz);
    sweep_time_s = std::clamp(auto_sweep_time_s, min_sweep_time_s, max_sweep_time_s);
  }
}

} // namespace rfbench::plugins::sim
