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

namespace rfbench::plugins::rsa {

using namespace rfbench::device;

// A boolean goes as 0 or 1, a choice as the vendor's value, a real clamped to the plugin's range.
struct Setter {
  std::string_view id;
  char const *function;
  int (*send)(Api const &api, double number);
  std::span<Named const> choices = {}; // NOLINT(readability-redundant-member-init): a designated initializer that omits it warns
  double low = -std::numeric_limits<double>::infinity();
  double high = std::numeric_limits<double>::infinity();
};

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

/** A zero span keeps the spectrum setting valid at the narrowest span the RBW allows. */
int send_settings(Api const &api, v::Spectrum_Settings settings, WriteState const &state, double min_span, bool sweep_given) {
  if(state.zero_span) {
    settings.span = std::max(min_span, state.rbw_hz);
  } else if(sweep_given) {
    settings.span = state.span_hz;
  }
  settings.rbw = state.rbw_hz;
  settings.traceLength = static_cast<int>(state.points);
  settings.window = state.window;
  settings.enableVBW = state.vbw_enabled;
  settings.vbw = state.vbw_hz;
  settings.verticalUnit = state.unit;
  return api.SPECTRUM_SetSettings(settings);
}

// A failed level switches the output off again.
int switch_generator_on(Api const &api, double level_dbm, char const *&function) {
  function = "TRKGEN_SetEnable";
  int status = api.TRKGEN_SetEnable(true);
  if(status == v::noError) {
    function = "TRKGEN_SetOutputLevel";
    status = api.TRKGEN_SetOutputLevel(level_dbm);
    if(status != v::noError) {
      api.TRKGEN_SetEnable(false); // the cleanup call is always made
    }
  }
  return status;
}

// No vendor call, taken in request order with the others.
void add_local_call(WriteState &state, std::size_t index, std::function<void()> apply) {
  state.calls.push_back(WriteCall{.kind = CallKind::local,
                                  .send =
                                      [apply = std::move(apply)](char const *& /*function*/) {
                                        apply();
                                        return static_cast<int>(v::noError);
                                      },
                                  .entries = {index}});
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

void add_to_shared_call(WriteState &state, std::optional<std::size_t> &call, CallKind kind, std::size_t entry, Send send) {
  if(!call.has_value()) {
    call = state.calls.size();
    state.calls.push_back(WriteCall{.kind = kind, .send = std::move(send), .entries = {}});
  }
  state.calls[*call].entries.push_back(entry);
}

void RsaDevice::add_center_call(WriteState &state, std::size_t index) const {
  add_to_shared_call(state, state.center_call, CallKind::center, index, [this, &state](char const *&function) {
    function = "CONFIG_SetCenterFreq";
    return api.CONFIG_SetCenterFreq(state.center_hz);
  });
}

void RsaDevice::add_settings_call(WriteState &state, std::size_t index) const {
  add_to_shared_call(state, state.settings_call, CallKind::settings, index, [this, &state](char const *&function) {
    function = "SPECTRUM_SetSettings";
    bool const sweep_given = !state.sweep_entries.empty() && state.sweep_problem.empty();
    return send_settings(api, read_back.settings, state, limits.minSpan, sweep_given);
  });
}

void RsaDevice::add_setter_call(WriteState &state, std::string_view id, double number, std::size_t index) const {
  Setter const *const setter = find_setter(id);
  if(setter == nullptr) {
    return;
  }
  state.calls.push_back(WriteCall{.kind = CallKind::plain,
                                  .send =
                                      [this, setter, number](char const *&function) {
                                        function = setter->function;
                                        return setter->send(api, number);
                                      },
                                  .entries = {index}});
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
      add_center_call(state, index);
    }
    if(!dpx_entry && is_edge_id(id)) {
      add_settings_call(state, index);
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
    add_local_call(state, index, [this, flag = std::get<bool>(value)] { continuous = flag; });
  } else if(id == "display.range") {
    double const range = std::clamp(as_number(value).value_or(0), min_display_range_db, max_display_range_db);
    add_local_call(state, index, [this, range] { display_range_db = range; });
  } else if(id == "sweep_time") {
    state.sweep_time_s = std::clamp(as_number(value).value_or(0), min_sweep_time_s, max_sweep_time_s);
    add_local_call(state, index, [this, time = state.sweep_time_s] { sweep_time_s = time; });
  }
}

std::string RsaDevice::check_setter_entry(Setter const &setter, Value const &value, std::size_t index, WriteState &state) const {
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
    if(unit_is_linear(state.unit) && !(number > 0)) {
      return "the reference level must be above 0 in " + name_of(units, state.unit);
    }
    number = std::clamp(to_dbm(number, state.unit), min_ref_level_dbm, max_ref_level_dbm);
  } else if(setter.id == "attenuation.auto") {
    state.auto_attenuation = number != 0;
  } else if(setter.id == "attenuation" && state.auto_attenuation) { // a value written while auto is on turns it off
    state.auto_attenuation = false;
    add_setter_call(state, "attenuation.auto", 0, index);
  }
  add_setter_call(state, setter.id, number, index);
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
  add_to_shared_call(state, state.stream_call, CallKind::plain, index, [this, &state](char const *&function) {
    function = "IQSTREAM_SetAcqBandwidth";
    return api.IQSTREAM_SetAcqBandwidth(state.stream_bandwidth_hz);
  });
  return "";
}

std::string RsaDevice::check_settings_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) const {
  if(id == "sweep.points") {
    // An even count goes up to the next odd one: the library takes odd counts only (RSA_API.h), and both limits are odd.
    std::int64_t const clamped = std::clamp<std::int64_t>(std::get<std::int64_t>(value), limits.minTraceLength, limits.maxTraceLength);
    state.points = clamped + (1 - (clamped % 2));
  } else if(id == "rbw") {
    state.rbw_hz = std::clamp(as_number(value).value_or(0), limits.minRBW, limits.maxRBW);
  } else if(id == "vbw") {
    state.vbw_hz = std::clamp(as_number(value).value_or(0), limits.minVBW, limits.maxVBW);
  } else if(id == "vbw.enabled") {
    state.vbw_enabled = std::get<bool>(value);
  } else {
    bool const unit = id == "unit.power";
    Named const *const named = find_named(unit ? std::span<Named const>{units} : std::span<Named const>{windows}, std::get<std::string>(value));
    if(named == nullptr) {
      return "not one of the choices";
    }
    if(unit) {
      state.unit = static_cast<v::SpectrumVerticalUnits>(named->value);
    } else {
      state.window = static_cast<v::SpectrumWindows>(named->value);
    }
  }
  add_settings_call(state, index);
  return "";
}

// The enabled flag and the detector of a trace share one SPECTRUM_SetTraceType.
std::string RsaDevice::check_trace_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) const {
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
  add_to_shared_call(state, state.trace_call[slot], CallKind::plain, index, [this, &state, slot](char const *&function) {
    function = "SPECTRUM_SetTraceType";
    return api.SPECTRUM_SetTraceType(static_cast<v::SpectrumTraces>(slot), state.trace_enabled[slot], state.trace_detector[slot]);
  });
  return "";
}

// A switch on needs a level; a level written while the output is off is only kept.
std::string RsaDevice::check_generator_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) {
  if(id == "generator.level") {
    double const level = as_number(value).value_or(0);
    state.level_dbm = level;
    if(!state.generator_on) {
      add_local_call(state, index, [this, level] { generator_level_copy = level; });
      return "";
    }
    state.calls.push_back(WriteCall{.kind = CallKind::plain,
                                    .send =
                                        [this, level](char const *&function) {
                                          function = "TRKGEN_SetOutputLevel";
                                          int const status = api.TRKGEN_SetOutputLevel(level);
                                          if(status == v::noError) {
                                            generator_level_copy = level; // the copy follows every successful level write
                                          }
                                          return status;
                                        },
                                    .entries = {index}});
    return "";
  }
  if(!std::get<bool>(value)) {
    state.calls.push_back(WriteCall{.kind = CallKind::plain,
                                    .send =
                                        [this](char const *&function) {
                                          function = "TRKGEN_SetEnable";
                                          return api.TRKGEN_SetEnable(false);
                                        },
                                    .entries = {index}});
    state.generator_on = false;
    return "";
  }
  if(state.generator_on) {
    add_local_call(state, index, [] {}); // already on: nothing to send
  } else if(!state.level_dbm.has_value()) {
    return "set generator.level first";
  } else {
    state.calls.push_back(
        WriteCall{.kind = CallKind::generator_on,
                  .send = [this, level = state.level_dbm.value()](char const *&function) { return switch_generator_on(api, level, function); },
                  .entries = {index}});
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
        add_settings_call(state, index);
      } else if(changes[index].first == "sweep.span" && center_moved) {
        add_center_call(state, index);
      }
    }
  }
  if(!state.sweep_problem.empty()) {
    for(std::size_t const index : state.sweep_entries) {
      state.rejected[index] = "sweep rejected: " + state.sweep_problem;
    }
    state.center_hz = state.initial_center_hz;
    state.span_hz = state.initial_span_hz;
    // A call without entries is not sent.
    for(WriteCall &call : state.calls) {
      std::erase_if(call.entries, [&](std::size_t index) { return state.rejected[index].has_value(); });
    }
  }
}

} // namespace rfbench::plugins::rsa
