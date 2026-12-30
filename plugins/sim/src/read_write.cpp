#include "sim_internal.hpp"

#include "rfbench/device/helpers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace rfbench::plugins::sim {

using namespace rfbench::device;

namespace {

// The span divided by this, coerced to the ladder.
constexpr double auto_rbw_divisor = 500.0;

// A write of them changes the schema.
bool changes_schema(std::string_view id) { return id == "mode" || id == "trace[2].enabled" || id == "unit.power"; }

// What the device makes of an accepted value: on the ladder or in the range, a real as a double.
Value nearest_allowed(Value const &wanted, Parameter const &parameter) {
  auto const number = as_number(wanted);
  if(!number.has_value()) {
    return wanted;
  }
  if(!parameter.allowed.empty()) {
    return Value{nearest_on_log_scale(*number, parameter.allowed)};
  }
  return clamped(parameter.type == Type::real ? Value{*number} : wanted, parameter);
}

// write fills in the value the device holds.
WriteResult rejected(Id const &id, std::string message) {
  return WriteResult{.id = id, .outcome = Outcome::rejected, .value = Value{}, .message = std::move(message)};
}

// All window entries of a write report the window they made together.
WriteResult window_result(Id const &id, double wanted, WindowPlan const &window) {
  constexpr double rounding_hz = 1e-3; // of a center or a span made from two edges
  if(window.rejected) {
    return rejected(id, "the window must end above its start");
  }
  double held = window.stop - window.start;
  if(id == "sweep.start") {
    held = window.start;
  } else if(id == "sweep.stop") {
    held = window.stop;
  } else if(id == "sweep.center") {
    held = (window.start + window.stop) / 2;
  }
  if(window.coerced) {
    return WriteResult{.id = id, .outcome = Outcome::coerced, .value = Value{held}, .message = "the window collapsed onto the written edge"};
  }
  Outcome const outcome = std::abs(held - wanted) < rounding_hz ? Outcome::applied : Outcome::coerced;
  return WriteResult{.id = id, .outcome = outcome, .value = Value{held}, .message = ""};
}

} // namespace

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
  for(Parameter const &parameter : schema_for(mode).parameters) {
    if(parameter.access != Access::write) {
      values.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return pick(std::move(values), ids);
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
  Schema schema = schema_for(mode);
  Values before;
  auto const remember = [&] {
    for(Parameter const &parameter : schema.parameters) {
      if(find_value(before, parameter.id) == nullptr) {
        before.emplace_back(parameter.id, value_of(parameter.id));
      }
    }
  };
  remember();
  Mode const mode_before = mode;
  WindowPlan const window = plan_window(changes, settings.start_hz, settings.stop_hz);

  for(auto const &[id, value] : changes) {
    WriteResult result = apply_change(schema, id, value, window);
    if(result.outcome == Outcome::rejected) {
      result.value = value_of(id);
    } else if(changes_schema(id)) {
      schema = schema_for(mode);
      remember();
    }
    report.results.push_back(std::move(result));
  }

  if(std::ranges::any_of(report.results, [](WriteResult const &result) { return is_window_id(result.id) && result.outcome != Outcome::rejected; })) {
    settings.start_hz = window.start; // the entries of one write land as one window
    settings.stop_hz = window.stop;
  }
  recompute_derived();
  Values now;
  for(auto const &[id, old_value] : before) {
    now.emplace_back(id, value_of(id));
  }
  report.changed = changed_since(before, std::move(now));
  report.schema_changed = std::ranges::any_of(report.changed, [](auto const &entry) { return changes_schema(entry.first); });
  bool const shapes_changed = std::ranges::any_of(report.changed, [&](auto const &entry) {
    Parameter const *const parameter = find_parameter(schema.parameters, entry.first);
    return parameter == nullptr || parameter->shapes_data;
  });
  if(mode != mode_before) {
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
  report.settings_sequence = settings_sequence;
  return report;
}

WriteResult SimDevice::apply_change(Schema const &schema, Id const &id, Value const &value, WindowPlan const &window) {
  if(auto const reason = check_change(schema.parameters, id, value); reason.has_value()) {
    return rejected(id, *reason);
  }
  auto const number = as_number(value);
  if(is_window_id(id)) {
    return window_result(id, number.value_or(0), window);
  }
  if(id == "gain" || id == "gain.lna" || id == "gain.pga") {
    return write_cable_gain(id, number.value_or(0));
  }
  if(id == "mode") {
    mode = mode_from(std::get<std::string>(value));
    return WriteResult{.id = id, .outcome = Outcome::applied, .value = value, .message = ""};
  }
  Value const taken = nearest_allowed(value, *find_parameter(schema.parameters, id));
  if(id == "unit.power") {
    // The reference-level number converts with the unit, as the FSH does, so the axis stays on the trace.
    settings.ref_level = from_dbm(to_dbm(settings.unit, settings.ref_level), std::get<std::string>(taken));
  }
  settings.rbw_auto = settings.rbw_auto && id != "rbw";
  settings.vbw_auto = settings.vbw_auto && id != "vbw";
  settings.sweep_time_auto = settings.sweep_time_auto && id != "sweep_time";
  std::visit(
      [&](auto const member) {
        if constexpr(!std::is_same_v<decltype(member), std::monostate const>) {
          *member = std::get<std::remove_pointer_t<std::remove_const_t<decltype(member)>>>(taken);
        }
      },
      setting(id));
  return WriteResult{.id = id, .outcome = as_number(taken) == number ? Outcome::applied : Outcome::coerced, .value = taken, .message = ""};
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

SimDevice::Setting SimDevice::setting(std::string_view id) {
  auto const known = std::to_array<std::pair<std::string_view, Setting>>({
      {"sweep.start", &settings.start_hz},
      {"sweep.stop", &settings.stop_hz},
      {"sweep.points", &settings.points},
      {"rbw", &settings.rbw_hz},
      {"rbw.auto", &settings.rbw_auto},
      {"vbw", &settings.vbw_hz},
      {"vbw.auto", &settings.vbw_auto},
      {"detector", &settings.detector},
      {"trace[1].mode", &settings.trace_mode},
      {"sweep_time", &settings.sweep_time_s},
      {"sweep_time.auto", &settings.sweep_time_auto},
      {"unit.power", &settings.unit},
      {"ref_level", &settings.ref_level},
      {"display.range", &display_range_db},
      {"trace[2].enabled", &settings.trace2},
      {"continuous", &continuous},
      {"tone.frequency", &settings.tone_hz},
      {"tone.level", &settings.tone_dbm},
      {"tone.harmonics", &settings.extras.harmonics_dbc},
      {"spur.frequency", &settings.extras.spur_hz},
      {"spur.level", &settings.extras.spur_dbm},
      {"tone.pulse.duty", &settings.extras.duty_percent},
      {"tone.pulse.period", &settings.extras.period_s},
      {"tone.modulation", &modulation.kind},
      {"tone.am.depth", &modulation.am_depth},
      {"tone.am.rate", &modulation.am_rate_hz},
      {"tone.fm.deviation", &modulation.fm_deviation_hz},
      {"tone.fm.rate", &modulation.fm_rate_hz},
      {"tone.pm.deviation", &modulation.pm_deviation_rad},
      {"tone.pm.rate", &modulation.pm_rate_hz},
      {"tone.psk.symbol_rate", &modulation.psk_rate_hz},
      {"generator.frequency", &generator_hz},
      {"generator.level", &generator_dbm},
      {"generator.output", &generator_output},
      {"iq.center", &iq_center_hz},
      {"iq.sample_rate", &iq_sample_rate_hz},
      {"iq.overflow_every", &iq_overflow_every},
      {"antenna", &antenna},
      {"gain.lna", &lna_db},
      {"gain.pga", &pga_db},
  });
  for(auto const &[name, member] : known) {
    if(id == name) {
      return member;
    }
  }
  return {};
}

Value SimDevice::value_of(Id const &id) {
  auto const calculated = [&] {
    if(id == "mode") {
      return Value{mode_name(mode)};
    }
    if(id == "sweep.center") {
      return Value{settings.center_hz()};
    }
    if(id == "sweep.span") {
      return Value{settings.span_hz()};
    }
    if(id == "noise_floor") {
      return Value{noise_floor_dbm(settings.rbw_hz)};
    }
    if(id == "max_input_level") {
      return Value{max_input_level_dbm};
    }
    if(id == "enbw_ratio") {
      return Value{enbw_ratio};
    }
    return id == "gain" ? Value{lna_db + pga_db} : Value{};
  };
  return std::visit(
      [&](auto const member) {
        if constexpr(std::is_same_v<decltype(member), std::monostate const>) {
          return calculated();
        } else {
          return Value{*member};
        }
      },
      setting(id));
}

Values SimDevice::provenance() {
  Values out;
  for(Parameter const &parameter : schema_for(mode).parameters) {
    if(parameter.shapes_data) {
      out.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return out;
}

void SimDevice::recompute_derived() {
  double const span = settings.span_hz();
  if(settings.rbw_auto) {
    settings.rbw_hz = nearest_on_log_scale(span / auto_rbw_divisor, rbw_ladder());
  }
  if(settings.vbw_auto) {
    settings.vbw_hz = settings.rbw_hz;
  }
  if(settings.sweep_time_auto) {
    double const auto_sweep_time_s = span <= 0 ? min_sweep_s : 2.0 * span / (settings.rbw_hz * settings.rbw_hz);
    settings.sweep_time_s = std::clamp(auto_sweep_time_s, min_sweep_time_s, max_sweep_time_s);
  }
}

} // namespace rfbench::plugins::sim
