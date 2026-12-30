#include "rsa_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::rsa {

using namespace rfbench::device;

namespace {

bool in_range(double value, double low, double high) {
  return value >= low && value <= high; // false for NaN
}

template <class Enum> Enum enum_of(double number) { return static_cast<Enum>(static_cast<int>(number)); }

constexpr std::array<Setter, 16> setters = {{
    {.id = "ref_level",
     .function = "CONFIG_SetReferenceLevel",
     .send = [](Api const &api, double number) -> int { return api.CONFIG_SetReferenceLevel(number); }},
    {.id = "attenuation.auto",
     .function = "CONFIG_SetAutoAttenuationEnable",
     .send = [](Api const &api, double number) -> int { return api.CONFIG_SetAutoAttenuationEnable(number != 0); }},
    {.id = "attenuation",
     .function = "CONFIG_SetRFAttenuator",
     .send = [](Api const &api, double number) -> int { return api.CONFIG_SetRFAttenuator(-number); },
     .low = 0.0,
     .high = max_attenuation_db},
    {.id = "preamp",
     .function = "CONFIG_SetRFPreampEnable",
     .send = [](Api const &api, double number) -> int { return api.CONFIG_SetRFPreampEnable(number != 0); }},
    {.id = "detector",
     .function = "SPECTRUM_SetTraceType",
     .send = [](Api const &api, double number) -> int {
       return api.SPECTRUM_SetTraceType(v::SpectrumTrace1, true, enum_of<v::SpectrumDetectors>(number));
     },
     .choices = detectors},
    {.id = "trigger.mode",
     .function = "TRIG_SetTriggerMode",
     .send = [](Api const &api, double number) -> int { return api.TRIG_SetTriggerMode(enum_of<v::TriggerMode>(number)); },
     .choices = trigger_modes},
    {.id = "trigger.source",
     .function = "TRIG_SetTriggerSource",
     .send = [](Api const &api, double number) -> int { return api.TRIG_SetTriggerSource(enum_of<v::TriggerSource>(number)); },
     .choices = trigger_sources},
    {.id = "trigger.slope",
     .function = "TRIG_SetTriggerTransition",
     .send = [](Api const &api, double number) -> int { return api.TRIG_SetTriggerTransition(enum_of<v::TriggerTransition>(number)); },
     .choices = trigger_transitions},
    {.id = "trigger.level",
     .function = "TRIG_SetIFPowerTriggerLevel",
     .send = [](Api const &api, double number) -> int { return api.TRIG_SetIFPowerTriggerLevel(number); }},
    {.id = "trigger.position",
     .function = "TRIG_SetTriggerPositionPercent",
     .send = [](Api const &api, double number) -> int { return api.TRIG_SetTriggerPositionPercent(number); },
     .low = 0.0,
     .high = 100.0},
    {.id = "clock.source",
     .function = "CONFIG_SetFrequencyReferenceSource",
     .send = [](Api const &api, double number) -> int { return api.CONFIG_SetFrequencyReferenceSource(enum_of<v::FREQREF_SOURCE>(number)); },
     .choices = clock_sources},
    {.id = "gps.receiver",
     .function = "GNSS_SetEnable",
     .send = [](Api const &api, double number) -> int { return api.GNSS_SetEnable(number != 0); }},
    {.id = "gnss.system",
     .function = "GNSS_SetSatSystem",
     .send = [](Api const &api, double number) -> int { return api.GNSS_SetSatSystem(enum_of<v::GNSS_SATSYS>(number)); },
     .choices = satellite_systems},
    {.id = "gnss.antenna_power",
     .function = "GNSS_SetAntennaPower",
     .send = [](Api const &api, double number) -> int { return api.GNSS_SetAntennaPower(number != 0); }},
    {.id = "gnss.freq_correction",
     .function = "CONFIG_SetModeGnssFreqRefCorrection",
     .send = [](Api const &api, double number) -> int { return api.CONFIG_SetModeGnssFreqRefCorrection(enum_of<v::GFR_MODE>(number)); },
     .choices = correction_modes},
    {.id = "gnss.time_align",
     .function = "CONFIG_SetEnableGnssTimeRefAlign",
     .send = [](Api const &api, double number) -> int { return api.CONFIG_SetEnableGnssTimeRefAlign(number != 0); }},
}};

Setter const *find_setter(std::string_view id) {
  std::span<Setter const> const all{setters};
  auto const found = std::ranges::find(all, id, &Setter::id);
  return found == all.end() ? nullptr : &*found;
}

// The entries that share the CONFIG_SetCenterFreq call.
bool is_center_id(std::string_view id) { return id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "iq.center"; }

// The entries that share the SPECTRUM_SetSettings call with sweep.start, sweep.stop and sweep.span.
bool is_edge_id(std::string_view id) { return id == "sweep.start" || id == "sweep.stop" || id == "sweep.span"; }

// The entries of SPECTRUM_SetSettings alone.
bool is_settings_id(std::string_view id) {
  return id == "sweep.points" || id == "rbw" || id == "window" || id == "vbw" || id == "vbw.enabled" || id == "unit.power";
}

// The sweep entries with their values inside the span and center ranges; a span of 0 is zero span.
std::vector<std::pair<Id, double>> window_entries(Values const &changes, std::span<std::size_t const> entries, double min_span, double max_span,
                                                  Range const &center) {
  std::vector<std::pair<Id, double>> asked;
  for(std::size_t const index : entries) {
    auto const &[id, value] = changes[index];
    double number = as_number(value).value_or(0);
    if(id == "sweep.span") {
      number = number == 0 ? 0 : std::clamp(number, min_span, max_span);
    } else if(id == "sweep.center") {
      number = std::clamp(number, center.min, center.max);
    }
    asked.emplace_back(id, number);
  }
  return asked;
}

// What the others are read with goes first, and the output comes on behind its level.
int write_rank(std::pair<Id, Value> const &entry) {
  auto const &[id, value] = entry;
  bool const *const flag = std::get_if<bool>(&value);
  if(id == "unit.power" || (id == "generator.output" && flag != nullptr && !*flag)) {
    return 0;
  }
  if(id == "generator.level") {
    return 2;
  }
  return id == "generator.output" ? 3 : 1;
}

} // namespace

void share_step(WriteState &state, Step::Op kind, std::size_t entry, double number) {
  auto found = std::ranges::find_if(state.steps, [&](Step const &step) { return step.op == kind && step.number == number; });
  if(found == state.steps.end()) {
    found = state.steps.insert(found, Step{.op = kind, .entries = {}, .number = number});
  }
  found->entries.push_back(entry);
}

void RsaDevice::validate_entries(Values const &changes, WriteState &state) {
  auto order = iota(std::size_t{0}, changes.size()) | std::ranges::to<std::vector>();
  std::ranges::stable_sort(order, {}, [&](std::size_t index) { return write_rank(changes[index]); });
  for(std::size_t const index : order) {
    auto const &[id, value] = changes[index];
    if(id == "mode") {
      continue; // settled before the validation (apply_mode)
    }
    std::string problem = check_change(built_schema.parameters, id, value).value_or("");
    bool const dpx_entry = mode == Mode::dpx && dpx_value_of(id).has_value();
    // A sweep entry of this mode takes part in the window check, and one that fails rejects them all.
    if(!dpx_entry && is_window_id(id) && find_parameter(built_schema.parameters, id) != nullptr) {
      state.sweep_entries.push_back(index);
      if(problem.empty() && id == "sweep.span" && as_number(value).value_or(0) < 0) {
        problem = "the window must end above its start";
      }
      if(!problem.empty()) {
        state.sweep_problem = problem;
      }
    } else if(problem.empty()) {
      problem = check_entry(id, value, index, state);
    }
    if(!problem.empty()) {
      state.rejected[index] = problem;
      continue;
    }
    if(!dpx_entry && is_center_id(id)) {
      share_step(state, Step::Op::center, index);
    }
    if(!dpx_entry && is_edge_id(id)) {
      share_step(state, Step::Op::settings, index);
    }
  }
}

std::string RsaDevice::check_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) {
  if(mode == Mode::dpx && dpx_value_of(id).has_value()) {
    return check_dpx_entry(id, value, index, state);
  }
  if(id.starts_with("iq.")) {
    return check_stream_entry(id, value, index, state);
  }
  if(is_settings_id(id)) {
    return check_settings_entry(id, value, index, state);
  }
  if(id.starts_with("trace[")) {
    return check_trace_entry(id, value, index, state);
  }
  if(id == "generator.level" || id == "generator.output") {
    return check_generator_entry(id, value, index, state);
  }
  if(Setter const *const setter = find_setter(id); setter != nullptr) {
    return check_setter_entry(*setter, value, index, state);
  }
  check_plugin_entry(id, value, index, state);
  return "";
}

// The library has none of these: the plugin keeps them.
void RsaDevice::check_plugin_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) {
  if(id == "continuous") {
    state.steps.push_back({.op = Step::Op::continuous, .entries = {index}, .number = std::get<bool>(value) ? 1.0 : 0.0});
  } else if(id == "display.range") {
    double const range = std::clamp(as_number(value).value_or(0), min_display_range_db, max_display_range_db);
    state.steps.push_back({.op = Step::Op::display_range, .entries = {index}, .number = range});
  } else {
    RFBENCH_ASSERT(id == "sweep_time");
    state.sweep_time_s = std::clamp(as_number(value).value_or(0), min_sweep_time_s, max_sweep_time_s);
    state.steps.push_back({.op = Step::Op::sweep_time, .entries = {index}, .number = state.sweep_time_s});
  }
}

std::string RsaDevice::check_setter_entry(Setter const &setter, Value const &value, std::size_t index, WriteState &state) {
  double number = 0;
  if(auto const *const flag = std::get_if<bool>(&value); flag != nullptr) {
    number = *flag ? 1 : 0;
  } else if(auto const *const text = std::get_if<std::string>(&value); text != nullptr) {
    Named const *const named = find_named(setter.choices, *text);
    if(named == nullptr) {
      return "not one of the choices";
    }
    number = named->value;
  } else {
    number = std::clamp(as_number(value).value_or(0), setter.low, setter.high);
  }
  if(setter.id == "ref_level") {
    // The value is in the unit the working state holds; the API takes dBm.
    if(unit_is_linear(state.settings.verticalUnit) && !(number > 0)) {
      return "the reference level must be above 0 in " + name_of(units, state.settings.verticalUnit);
    }
    number = std::clamp(to_dbm(number, state.settings.verticalUnit), min_ref_level_dbm, max_ref_level_dbm);
  } else if(setter.id == "attenuation.auto") {
    state.auto_attenuation = number != 0;
  } else if(setter.id == "attenuation" && state.auto_attenuation) { // a value written while auto is on turns it off
    state.auto_attenuation = false;
    state.steps.push_back({.op = Step::Op::setter, .entries = {index}, .number = 0, .setter = find_setter("attenuation.auto")});
  }
  state.steps.push_back({.op = Step::Op::setter, .entries = {index}, .number = number, .setter = &setter});
  return "";
}

/** The center joins the shared center call; the sample rate and the bandwidth share one call, the later entry winning. */
std::string RsaDevice::check_stream_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) const {
  double const number = as_number(value).value_or(0);
  if(id == "iq.center") {
    state.center_hz = std::clamp(number, min_center_hz, max_center_hz);
    return "";
  }
  double bandwidth = number;
  if(id == "iq.sample_rate") { // the nearest rate of 56 MS/s / 2^N, on a log scale; the widest bandwidth of that rate
    double best = stream_max_rate_hz;
    for(int step = 1; step < stream_rate_steps; ++step) {
      double const rate = stream_max_rate_hz / static_cast<double>(1U << static_cast<unsigned>(step));
      if(std::abs(std::log(std::max(number, 1.0) / rate)) < std::abs(std::log(std::max(number, 1.0) / best))) {
        best = rate;
      }
    }
    bandwidth = best * stream_bandwidth_ratio;
  }
  state.stream_bandwidth_hz = std::clamp(bandwidth, read_back.stream_min_bandwidth_hz, read_back.stream_max_bandwidth_hz);
  share_step(state, Step::Op::stream_bandwidth, index);
  return "";
}

std::string RsaDevice::check_settings_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) const {
  if(id == "sweep.points") {
    // An even count goes up to the next odd one: the library takes odd counts only (RSA_API.h), and both limits are odd.
    std::int64_t const clamped = std::clamp<std::int64_t>(std::get<std::int64_t>(value), limits.minTraceLength, limits.maxTraceLength);
    state.settings.traceLength = static_cast<int>(clamped + (1 - (clamped % 2)));
  } else if(id == "rbw") {
    state.settings.rbw = std::clamp(as_number(value).value_or(0), limits.minRBW, limits.maxRBW);
  } else if(id == "vbw") {
    state.settings.vbw = std::clamp(as_number(value).value_or(0), limits.minVBW, limits.maxVBW);
  } else if(id == "vbw.enabled") {
    state.settings.enableVBW = std::get<bool>(value);
  } else {
    bool const unit = id == "unit.power";
    Named const *const named = find_named(unit ? std::span<Named const>{units} : std::span<Named const>{windows}, std::get<std::string>(value));
    if(named == nullptr) {
      return "not one of the choices";
    }
    if(unit) {
      state.settings.verticalUnit = static_cast<v::SpectrumVerticalUnits>(named->value);
    } else {
      state.settings.window = static_cast<v::SpectrumWindows>(named->value);
    }
  }
  share_step(state, Step::Op::settings, index);
  return "";
}

// The enabled flag and the detector of a trace share one SPECTRUM_SetTraceType.
std::string RsaDevice::check_trace_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) {
  std::size_t const slot = id.starts_with("trace[2]") ? 1 : 2;
  if(id.ends_with(".enabled")) {
    state.trace_enabled[slot] = std::get<bool>(value);
  } else {
    Named const *const named = find_named(detectors, std::get<std::string>(value));
    if(named == nullptr) {
      return "not one of the choices";
    }
    state.trace_detector[slot] = static_cast<v::SpectrumDetectors>(named->value);
  }
  share_step(state, Step::Op::trace, index, static_cast<double>(slot));
  return "";
}

// A switch on needs a level; a level written while the output is off is only kept.
std::string RsaDevice::check_generator_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) {
  if(id == "generator.level") {
    double const level = as_number(value).value_or(0);
    state.level_dbm = level;
    auto const kind = state.generator_on ? Step::Op::level : Step::Op::keep_level;
    state.steps.push_back({.op = kind, .entries = {index}, .number = level});
    return "";
  }
  if(!std::get<bool>(value)) {
    state.steps.push_back({.op = Step::Op::output_off, .entries = {index}});
    state.generator_on = false;
    return "";
  }
  if(state.generator_on) {
    state.steps.push_back({.op = Step::Op::nothing, .entries = {index}}); // already on
  } else if(!state.level_dbm.has_value()) {
    return "set generator.level first";
  } else {
    state.steps.push_back({.op = Step::Op::output_on, .entries = {index}, .number = state.level_dbm.value()});
  }
  state.generator_on = true;
  return "";
}

// The window the sweep entries leave: a written edge pushes the other one, a center near 0 narrows the span.
void RsaDevice::plan_sweep(Values const &changes, WriteState &state) {
  if(!state.sweep_entries.empty() && state.sweep_problem.empty()) {
    auto const asked =
        window_entries(changes, state.sweep_entries, limits.minSpan, limits.maxSpan, Range{.min = min_center_hz, .max = max_center_hz, .step = 0});
    WindowLimits band{.low_hz = 0, .high_hz = max_center_hz + (limits.maxSpan / 2), .least_span_hz = 0, .step_hz = 0};
    WindowPlan plan = plan_window(asked, state.start_hz, state.stop_hz, band);
    if(plan.stop_hz != plan.start_hz || plan.collapsed) { // edges that meet as written are zero span
      band.least_span_hz = limits.minSpan;
      plan = plan_window(asked, state.start_hz, state.stop_hz, band);
    }
    state.start_hz = plan.start_hz;
    state.stop_hz = plan.stop_hz;
    state.center_hz = (plan.start_hz + plan.stop_hz) / 2;
    state.span_hz = plan.stop_hz - plan.start_hz;
    state.window_coerced = plan.collapsed;
    if(!in_range(state.center_hz, min_center_hz, max_center_hz)) {
      state.sweep_problem = "the center is outside the center frequency range";
    } else if(state.span_hz > limits.maxSpan) {
      state.sweep_problem = "the span is outside the span range";
    }
    // a center that moved the span, or a span that moved the center, needs the other call too
    bool const span_moved = state.span_hz != 0 && std::abs(state.span_hz - state.initial_span_hz) > window_change_hz;
    bool const center_moved = std::abs(state.center_hz - state.initial_center_hz) > window_change_hz;
    for(std::size_t const index : state.sweep_entries) {
      if(!state.sweep_problem.empty()) {
        break;
      }
      if(changes[index].first == "sweep.center" && span_moved) {
        share_step(state, Step::Op::settings, index);
      } else if(changes[index].first == "sweep.span" && center_moved) {
        share_step(state, Step::Op::center, index);
      }
    }
  }
  if(!state.sweep_problem.empty()) {
    for(std::size_t const index : state.sweep_entries) {
      state.rejected[index] = "sweep rejected: " + state.sweep_problem;
    }
    state.center_hz = state.initial_center_hz;
    state.span_hz = state.initial_span_hz;
    // A step without entries is not sent.
    for(Step &step : state.steps) {
      std::erase_if(step.entries, [&](std::size_t index) { return state.rejected[index].has_value(); });
    }
  }
}

} // namespace rfbench::plugins::rsa
