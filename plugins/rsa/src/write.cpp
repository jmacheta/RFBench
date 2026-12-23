// The write of the rsa plugin: the validation entry by entry against the working values, the vendor calls in request
// order, and the read-back that decides every entry's outcome.

#include "rsa_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace rfbench::plugins::rsa {

using namespace rfbench::device;

namespace {

// The number a Value holds as a real, nothing when it is no number.
std::optional<double> real_of(Value const &value) {
  if(auto const *number = std::get_if<double>(&value); number != nullptr) {
    return *number;
  }
  if(auto const *integer = std::get_if<std::int64_t>(&value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

bool in_range(double value, double low, double high) {
  return value >= low && value <= high; // false for NaN
}

// Frequencies agree within 1e-9 relative, other reals within 1e-6 relative, absolute 1e-9.
constexpr double frequency_tolerance = 1e-9;
constexpr double real_tolerance = 1e-6;
// The library rounds an RBW or VBW by a few ppm (bench 2026-12-14: 3 kHz reads 2999.98 Hz); that is the value asked for.
constexpr double bandwidth_tolerance = 1e-4;
constexpr double absolute_tolerance = 1e-9;

// linear_level: the reference level is in W, V or A, where the absolute tolerance would swallow every value.
bool same_as_requested(Id const &id, Value const &requested, Value const &actual, bool linear_level) {
  auto const requested_real = real_of(requested);
  auto const actual_real = real_of(actual);
  if(!requested_real.has_value() || !actual_real.has_value()) {
    return values_equal(requested, actual);
  }
  bool const frequency = id.starts_with("sweep.") || id == "iq.center";
  bool const bandwidth = id == "rbw" || id == "vbw";
  double relative = real_tolerance;
  if(bandwidth) {
    relative = bandwidth_tolerance;
  } else if(frequency) {
    relative = frequency_tolerance;
  }
  return std::abs(requested_real.value() - actual_real.value()) <=
         (relative * std::max(std::abs(requested_real.value()), std::abs(actual_real.value()))) +
             (linear_level && id == "ref_level" ? 0.0 : absolute_tolerance);
}

// The ids whose entries move the sweep window.
bool is_sweep_id(std::string_view id) { return id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span"; }

// The ids no write changes.
bool is_read_only_id(std::string_view id) {
  return id.starts_with("info.") || id.starts_with("status.") || id.starts_with("position.") || id == "clock.reference_rate" ||
         id == "generator.frequency";
}

// The ids of the DPX mode's configuration; the ones it shares with the analyzer (span, points, RBW) are DPX's own there.
bool is_dpx_id(std::string_view id) {
  return id == "sweep.span" || id == "sweep.points" || id == "rbw" || id.starts_with("dpx.") || id.starts_with("trace[");
}

// The entries that share the CONFIG_SetCenterFreq call.
bool is_center_id(std::string_view id) { return id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "iq.center"; }

// The entries that share the SPECTRUM_SetSettings call with sweep.start, sweep.stop and sweep.span.
bool is_edge_id(std::string_view id) { return id == "sweep.start" || id == "sweep.stop" || id == "sweep.span"; }

// Which entries of a SPECTRUM_SetSettings call a rejecting status names.
bool settings_entry_hit(std::string_view entry, int status) {
  if(status == v::errorParameterTraceLength) {
    return entry == "sweep.points";
  }
  if(status == v::errorSpanIsLessThanRBW) {
    return entry == "sweep.span" || entry == "rbw";
  }
  if(status == v::errorFrequencyOutOfRange) {
    return entry == "sweep.span" || entry == "sweep.start" || entry == "sweep.stop";
  }
  return true;
}

// Adds the entry to the shared call of its kind, creating the call at its first entry.
void add_to_shared_call(WriteState &state, bool &exists, std::size_t &index, WriteCallKind kind, std::size_t entry) {
  if(!exists) {
    state.calls.push_back(WriteCall{.kind = kind, .number = 0, .flag = false, .entries = {}});
    index = state.calls.size() - 1;
    exists = true;
  }
  state.calls[index].entries.push_back(entry);
}

// An accepted entry of the analyzer joins the calls it shares with others; a DPX entry has its own call.
void join_shared_calls(Id const &id, std::size_t index, bool dpx_entry, WriteState &state) {
  if(dpx_entry) {
    return;
  }
  if(is_center_id(id)) {
    add_to_shared_call(state, state.center_call, state.center_call_index, WriteCallKind::center, index);
  }
  if(is_edge_id(id)) {
    add_to_shared_call(state, state.settings_call, state.settings_call_index, WriteCallKind::settings, index);
  }
}

} // namespace

void RsaDevice::validate_entries(Values const &changes, WriteState &state) const {
  for(auto const [position, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(position);
    Id const &id = entry.first;
    Value const &value = entry.second;
    bool const known = std::ranges::any_of(built_schema.parameters, [&](Parameter const &parameter) { return parameter.id == id; });
    if(!known) {
      state.rejected[index] = "unknown parameter";
      continue;
    }
    if(id == "mode") {
      continue; // settled before the validation (apply_mode)
    }
    if(is_read_only_id(id)) {
      state.rejected[index] = "read-only";
      continue;
    }
    std::string problem;
    bool const dpx_entry = mode == Mode::dpx && is_dpx_id(id);
    if(dpx_entry) {
      problem = check_dpx_entry(id, value, index, state);
    } else if(is_sweep_id(id)) {
      state.sweep_entries.push_back(index);
      problem = check_sweep_entry(id, value, state);
      if(!problem.empty()) {
        state.sweep_problem = problem;
      }
    } else if(id == "sweep_time") {
      problem = check_sweep_time_entry(value, index, state);
    } else if(id.starts_with("iq.")) {
      problem = check_stream_entry(id, value, index, state);
    } else if(id == "sweep.points" || id == "rbw" || id == "window" || id == "vbw" || id == "vbw.enabled" || id == "unit.power") {
      problem = check_settings_entry(id, value, index, state);
    } else if(id == "ref_level" || id == "display.range" || id == "attenuation.auto" || id == "attenuation" || id == "preamp" || id == "detector" ||
              id == "continuous") {
      problem = check_control_entry(id, value, index, state);
    } else if(id.starts_with("trace[")) {
      problem = check_trace_entry(id, value, index, state);
    } else if(id.starts_with("trigger.")) {
      problem = check_trigger_entry(id, value, index, state);
    } else if(id == "generator.level" || id == "generator.output") {
      problem = check_generator_entry(id, value, index, state);
    } else if(id == "clock.source" || id == "gps.receiver" || id == "gnss.system" || id == "gnss.antenna_power" || id == "gnss.freq_correction" ||
              id == "gnss.time_align") {
      problem = check_reference_entry(id, value, index, state);
    }
    if(!problem.empty()) {
      state.rejected[index] = problem;
      continue;
    }
    join_shared_calls(id, index, dpx_entry, state);
  }
}

// The window math for one sweep entry: clamped to its range, the written edge wins over the other one, and the working
// values move with the entries.
std::string RsaDevice::check_sweep_entry(Id const &id, Value const &value, WriteState &state) const {
  auto const number = real_of(value);
  if(!number.has_value() || !std::isfinite(number.value())) {
    return "a number is expected";
  }
  if(id == "sweep.span" && number.value() < 0) { // a negative span has no edge to keep
    return "the window must end above its start";
  }
  double low = std::max(0.0, min_center_hz - (limits.maxSpan / 2));
  double high = max_center_hz + (limits.maxSpan / 2);
  if(id == "sweep.center") {
    low = min_center_hz;
    high = max_center_hz;
  } else if(id == "sweep.span") {
    low = 0; // zero span; a span between 0 and minSpan is coerced up to minSpan below
    high = limits.maxSpan;
  }
  double wanted = std::clamp(number.value(), low, high); // coerced to the nearest limit
  if(id == "sweep.span" && wanted > 0 && wanted < limits.minSpan) {
    wanted = limits.minSpan;
  }
  if(id == "sweep.start") {
    state.start_hz = wanted;
    if(state.start_hz > state.stop_hz) { // the written edge wins; the other moves toward it, minSpan the smallest span
      state.span_hz = limits.minSpan;
      state.stop_hz = state.start_hz + state.span_hz;
      state.window_coerced = true;
    } else {
      state.span_hz = state.stop_hz - state.start_hz;
      state.window_coerced = false; // a later edge entry that lands as written ends the collapse
    }
    state.center_hz = (state.start_hz + state.stop_hz) / 2;
  } else if(id == "sweep.stop") {
    state.stop_hz = wanted;
    if(state.stop_hz < state.start_hz) {
      state.span_hz = limits.minSpan;
      state.start_hz = state.stop_hz - state.span_hz;
      state.window_coerced = true;
    } else {
      state.span_hz = state.stop_hz - state.start_hz;
      state.window_coerced = false; // a later edge entry that lands as written ends the collapse
    }
    state.center_hz = (state.start_hz + state.stop_hz) / 2;
  } else if(id == "sweep.center") {
    state.center_hz = wanted;
    state.start_hz = state.center_hz - (state.span_hz / 2);
    state.stop_hz = state.center_hz + (state.span_hz / 2);
  } else {
    state.span_hz = wanted;
    state.start_hz = state.center_hz - (state.span_hz / 2);
    state.stop_hz = state.center_hz + (state.span_hz / 2);
  }
  return "";
}

/**
 * Validates one `iq.*` entry: the center joins the shared center call, the sample rate and the bandwidth set one
 * working bandwidth, the later entry winning, and share one IQSTREAM_SetAcqBandwidth call.
 *
 * @param id the entry's parameter id
 * @param value the requested value
 * @param index the entry's position in the write
 * @param state the working values and the calls of the write
 *
 * @return an empty string when the entry is taken, else the reason it is rejected
 */
std::string RsaDevice::check_stream_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) const {
  auto const number = real_of(value);
  if(!number.has_value() || !std::isfinite(number.value())) {
    return "a number is expected";
  }
  if(id == "iq.center") {
    state.center_hz = std::clamp(number.value(), min_center_hz, max_center_hz);
    return "";
  }
  double bandwidth = number.value();
  if(id == "iq.sample_rate") { // the nearest rate of 56 MS/s / 2^N, on a log scale; the widest bandwidth of that rate
    double best = stream_max_rate_hz;
    for(int step = 1; step < stream_rate_steps; ++step) {
      double const rate = stream_max_rate_hz / static_cast<double>(1U << static_cast<unsigned>(step));
      if(std::abs(std::log(std::max(number.value(), 1.0) / rate)) < std::abs(std::log(std::max(number.value(), 1.0) / best))) {
        best = rate;
      }
    }
    bandwidth = best * stream_bandwidth_ratio;
  }
  state.stream_bandwidth_hz = std::clamp(bandwidth, read_back.stream_min_bandwidth_hz, read_back.stream_max_bandwidth_hz);
  add_to_shared_call(state, state.stream_call, state.stream_call_index, WriteCallKind::iq_stream, index);
  return "";
}

// The zero-span sweep time: coerced into its range, kept by the plugin (the library has none).
std::string RsaDevice::check_sweep_time_entry(Value const &value, std::size_t index, WriteState &state) {
  auto const number = real_of(value);
  if(!number.has_value() || !std::isfinite(number.value())) {
    return "a number is expected";
  }
  state.sweep_time_s = std::clamp(number.value(), min_sweep_time_s, max_sweep_time_s);
  state.calls.push_back(WriteCall{.kind = WriteCallKind::no_call, .number = state.sweep_time_s, .flag = false, .entries = {index}});
  return "";
}

std::string RsaDevice::check_settings_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) const {
  if(id == "sweep.points") {
    auto const *const integer = std::get_if<std::int64_t>(&value);
    if(integer == nullptr) {
      return "a whole number is expected";
    }
    // Coerced to the nearest limit, and an even count up to the next odd one (the library takes odd counts only,
    // RSA_API.h; both limits are odd).
    std::int64_t const clamped = std::clamp<std::int64_t>(*integer, limits.minTraceLength, limits.maxTraceLength);
    state.points = clamped + (1 - (clamped % 2));
    add_to_shared_call(state, state.settings_call, state.settings_call_index, WriteCallKind::settings, index);
    return "";
  }
  if(id == "rbw" || id == "vbw") {
    auto const number = real_of(value);
    if(!number.has_value() || !std::isfinite(number.value())) {
      return "a number is expected";
    }
    if(id == "rbw") {
      state.rbw_hz = std::clamp(number.value(), limits.minRBW, limits.maxRBW);
    } else {
      state.vbw_hz = std::clamp(number.value(), limits.minVBW, limits.maxVBW);
    }
    add_to_shared_call(state, state.settings_call, state.settings_call_index, WriteCallKind::settings, index);
    return "";
  }
  if(id == "vbw.enabled") {
    auto const *const flag = std::get_if<bool>(&value);
    if(flag == nullptr) {
      return "a boolean is expected";
    }
    state.vbw_enabled = *flag;
    add_to_shared_call(state, state.settings_call, state.settings_call_index, WriteCallKind::settings, index);
    return "";
  }
  if(id == "unit.power") {
    auto const *const unit = std::get_if<std::string>(&value);
    Named const *named = unit != nullptr ? find_named(units, *unit) : nullptr;
    if(named == nullptr) {
      return "not one of the unit choices";
    }
    state.unit = static_cast<v::SpectrumVerticalUnits>(named->value);
    add_to_shared_call(state, state.settings_call, state.settings_call_index, WriteCallKind::settings, index);
    return "";
  }
  auto const *const text = std::get_if<std::string>(&value);
  Named const *named = text != nullptr ? find_named(windows, *text) : nullptr;
  if(named == nullptr) {
    return "not one of the window choices";
  }
  state.window = static_cast<v::SpectrumWindows>(named->value);
  add_to_shared_call(state, state.settings_call, state.settings_call_index, WriteCallKind::settings, index);
  return "";
}

std::string RsaDevice::check_control_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) {
  if(id == "ref_level" || id == "display.range" || id == "attenuation") {
    auto const number = real_of(value);
    if(!number.has_value() || !std::isfinite(number.value())) {
      return "a number is expected";
    }
    if(id == "ref_level") {
      // The value is in the unit the working state holds; the API takes dBm.
      if(unit_is_linear(state.unit) && !(number.value() > 0)) {
        return "the reference level must be above 0 in " + name_of(units, state.unit);
      }
      state.calls.push_back(WriteCall{.kind = WriteCallKind::reference,
                                      .number = std::clamp(to_dbm(number.value(), state.unit), min_ref_level_dbm, max_ref_level_dbm),
                                      .flag = false,
                                      .entries = {index}});
      return "";
    }
    if(id == "display.range") {
      // Coerced to the nearest limit; the plugin keeps the value, the library has none.
      state.calls.push_back(WriteCall{.kind = WriteCallKind::no_call,
                                      .number = std::clamp(number.value(), min_display_range_db, max_display_range_db),
                                      .flag = false,
                                      .entries = {index}});
      return "";
    }
    if(state.auto_attenuation) { // a value written while auto is on turns it off
      state.auto_attenuation = false;
      state.calls.push_back(WriteCall{.kind = WriteCallKind::auto_attenuation, .flag = false, .entries = {index}});
    }
    state.calls.push_back(WriteCall{
        .kind = WriteCallKind::attenuation, .number = std::clamp(number.value(), 0.0, max_attenuation_db), .flag = false, .entries = {index}});
    return "";
  }
  if(id == "detector") {
    auto const *const text = std::get_if<std::string>(&value);
    Named const *named = text != nullptr ? find_named(detectors, *text) : nullptr;
    if(named == nullptr) {
      return "not one of the detector choices";
    }
    state.calls.push_back(WriteCall{.kind = WriteCallKind::detector, .number = static_cast<double>(named->value), .entries = {index}});
    return "";
  }
  auto const *const flag = std::get_if<bool>(&value);
  if(flag == nullptr) {
    return "a boolean is expected";
  }
  if(id == "attenuation.auto") {
    state.auto_attenuation = *flag;
    state.calls.push_back(WriteCall{.kind = WriteCallKind::auto_attenuation, .flag = *flag, .entries = {index}});
    return "";
  }
  if(id == "preamp") {
    state.calls.push_back(WriteCall{.kind = WriteCallKind::preamp, .flag = *flag, .entries = {index}});
    return "";
  }
  state.calls.push_back(WriteCall{.kind = WriteCallKind::no_call, .flag = *flag, .entries = {index}}); // continuous
  return "";
}

// The trace rules: the enabled flag and the detector of trace 2 or 3 share one SPECTRUM_SetTraceType.
std::string RsaDevice::check_trace_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) {
  std::size_t const slot = id.starts_with("trace[2]") ? 1 : 2;
  if(id.ends_with(".enabled")) {
    auto const *const flag = std::get_if<bool>(&value);
    if(flag == nullptr) {
      return "a boolean is expected";
    }
    state.trace_enabled[slot] = *flag;
  } else {
    auto const *const text = std::get_if<std::string>(&value);
    Named const *named = text != nullptr ? find_named(detectors, *text) : nullptr;
    if(named == nullptr) {
      return "not one of the detector choices";
    }
    state.trace_detector[slot] = static_cast<v::SpectrumDetectors>(named->value);
  }
  std::size_t call_index = state.trace_call[slot].value_or(state.calls.size());
  if(call_index == state.calls.size()) {
    state.calls.push_back(WriteCall{.kind = WriteCallKind::trace_type, .number = static_cast<double>(slot), .flag = false, .entries = {}});
    state.trace_call[slot] = call_index;
  }
  state.calls[call_index].entries.push_back(index);
  return "";
}

// The trigger rules: the choices send their vendor enum, the level goes as the device takes it (the library reports no
// range) and the position is coerced to the plugin's 0-100 before the call.
std::string RsaDevice::check_trigger_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) {
  if(id == "trigger.level" || id == "trigger.position") {
    auto const number = real_of(value);
    if(!number.has_value() || !std::isfinite(number.value())) {
      return "a number is expected";
    }
    auto const position = id == "trigger.position";
    // The position's range 0-100 is the plugin's: coerced to the nearest limit before the call; the level carries no
    // range and goes as the device takes it.
    double const sent = position ? std::clamp(number.value(), 0.0, 100.0) : number.value();
    state.calls.push_back(WriteCall{
        .kind = position ? WriteCallKind::trigger_position : WriteCallKind::trigger_level, .number = sent, .flag = false, .entries = {index}});
    return "";
  }
  auto const *const text = std::get_if<std::string>(&value);
  if(text == nullptr) {
    return "not one of the trigger choices";
  }
  Named const *named = nullptr;
  WriteCallKind kind = WriteCallKind::no_call; // set with the table entry below
  if(id == "trigger.mode") {
    named = find_named(trigger_modes, *text);
    kind = WriteCallKind::trigger_mode;
  } else if(id == "trigger.source") {
    named = find_named(trigger_sources, *text);
    kind = WriteCallKind::trigger_source;
  } else {
    named = find_named(trigger_transitions, *text);
    kind = WriteCallKind::trigger_transition;
  }
  if(named == nullptr) {
    return "not one of the trigger choices";
  }
  state.calls.push_back(WriteCall{.kind = kind, .number = static_cast<double>(named->value), .flag = false, .entries = {index}});
  return "";
}

// The reference and GNSS rules: a choice sends its vendor enum, a boolean its flag; the plugin adds no limit of its
// own, the read-back decides applied or coerced and the library's status rejects.
std::string RsaDevice::check_reference_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) {
  if(id == "gps.receiver" || id == "gnss.antenna_power" || id == "gnss.time_align") {
    auto const *const flag = std::get_if<bool>(&value);
    if(flag == nullptr) {
      return "a boolean is expected";
    }
    WriteCallKind kind = WriteCallKind::gnss_time_align;
    if(id == "gps.receiver") {
      kind = WriteCallKind::gnss_enable;
    } else if(id == "gnss.antenna_power") {
      kind = WriteCallKind::gnss_antenna;
    }
    state.calls.push_back(WriteCall{.kind = kind, .number = 0, .flag = *flag, .entries = {index}});
    return "";
  }
  auto const *const text = std::get_if<std::string>(&value);
  Named const *named = nullptr;
  WriteCallKind kind = WriteCallKind::clock_source;
  if(text != nullptr && id == "clock.source") {
    named = find_named(clock_sources, *text);
  } else if(text != nullptr && id == "gnss.system") {
    named = find_named(satellite_systems, *text);
    kind = WriteCallKind::gnss_system;
  } else if(text != nullptr) {
    named = find_named(correction_modes, *text);
    kind = WriteCallKind::gnss_freq_correction;
  }
  if(named == nullptr) {
    return "not one of the choices";
  }
  state.calls.push_back(WriteCall{.kind = kind, .number = static_cast<double>(named->value), .flag = false, .entries = {index}});
  return "";
}

// The generator rules: the level is sent as the device takes it, a switch on needs a level, and a level written while
// the output is off is only kept.
std::string RsaDevice::check_generator_entry(Id const &id, Value const &value, std::size_t index, WriteState &state) {
  if(id == "generator.level") {
    auto const number = real_of(value);
    if(!number.has_value() || !std::isfinite(number.value())) {
      return "a number is expected";
    }
    state.level_dbm = number;
    if(state.generator_on) {
      state.calls.push_back(WriteCall{.kind = WriteCallKind::generator_level, .number = number.value(), .flag = false, .entries = {index}});
    } else {
      state.calls.push_back(WriteCall{.kind = WriteCallKind::keep_level, .number = number.value(), .flag = false, .entries = {index}});
    }
    return "";
  }
  auto const *const flag = std::get_if<bool>(&value);
  if(flag == nullptr) {
    return "a boolean is expected";
  }
  if(!*flag) {
    state.calls.push_back(WriteCall{.kind = WriteCallKind::generator_off, .entries = {index}});
    state.generator_on = false;
    return "";
  }
  if(!state.generator_on && !state.level_dbm.has_value()) {
    return "set generator.level first";
  }
  if(state.generator_on) {
    state.calls.push_back(WriteCall{.kind = WriteCallKind::no_call, .flag = false, .entries = {index}}); // already on: nothing to send
  } else {
    state.calls.push_back(WriteCall{.kind = WriteCallKind::generator_on, .number = state.level_dbm.value(), .flag = true, .entries = {index}});
  }
  state.generator_on = true;
  return "";
}

// The sweep window check: a derived window outside the ranges rejects every sweep entry and sends no sweep call; the
// working center and span go back to what the write started with.
void RsaDevice::reject_sweep_entries(WriteState &state) const {
  if(!state.sweep_entries.empty() && state.sweep_problem.empty()) {
    bool const zero = state.span_hz == 0 && state.start_hz == state.stop_hz; // zero span: the window is the center
    if(!(state.start_hz < state.stop_hz) && !zero) {
      state.sweep_problem = "start must be below stop";
    } else if(!in_range(state.center_hz, min_center_hz, max_center_hz)) {
      state.sweep_problem = "the center is outside the center frequency range";
    } else if(!zero && !in_range(state.span_hz, limits.minSpan, limits.maxSpan)) {
      state.sweep_problem = "the span is outside the span range";
    }
  }
  if(!state.sweep_problem.empty()) {
    for(std::size_t const index : state.sweep_entries) {
      state.rejected[index] = "sweep rejected: " + state.sweep_problem;
    }
    state.center_hz = state.initial_center_hz;
    state.span_hz = state.initial_span_hz;
    // No sweep call: drop the rejected entries from their calls; a call without entries is not sent.
    for(WriteCall &call : state.calls) {
      std::erase_if(call.entries, [&](std::size_t index) { return state.rejected[index].has_value(); });
    }
  }
}

/**
 * Configures the IQ block of the zero span: the spectrum measurement is disabled first (the library aborts the process
 * on an IQ block with it enabled, also when the plugin never enabled it), the bandwidth is the RBW clamped to the
 * library's range, and the record holds the sweep time at the rate that bandwidth gives, up to the longest record.
 *
 * @param state the working values of the write
 * @param function receives the name of the vendor function that failed
 *
 * @return the first failing status, or noError
 */
int RsaDevice::configure_iq(WriteState const &state, char const *&function) {
  if(spectrum_enabled || !spectrum_set) {
    function = "SPECTRUM_SetEnable";
    if(int const status = api.SPECTRUM_SetEnable(false); status != v::noError) {
      return status;
    }
    spectrum_enabled = false;
    spectrum_set = true;
  }
  function = "IQBLK_SetIQBandwidth";
  read_back.iq_bandwidth_hz = std::clamp(state.rbw_hz, read_back.iq_min_bandwidth_hz, read_back.iq_max_bandwidth_hz);
  if(int const status = api.IQBLK_SetIQBandwidth(read_back.iq_bandwidth_hz); status != v::noError) {
    return status;
  }
  function = "IQBLK_GetIQSampleRate";
  if(int const status = api.IQBLK_GetIQSampleRate(&read_back.iq_rate_hz); status != v::noError) {
    return status;
  }
  function = "IQBLK_GetMaxIQRecordLength";
  int longest = 0;
  if(int const status = api.IQBLK_GetMaxIQRecordLength(&longest); status != v::noError) {
    return status;
  }
  auto const wanted = static_cast<std::int64_t>(std::llround(state.sweep_time_s * read_back.iq_rate_hz));
  read_back.iq_length = static_cast<int>(std::clamp<std::int64_t>(wanted, min_iq_length, longest));
  function = "IQBLK_SetIQRecordLength";
  return api.IQBLK_SetIQRecordLength(read_back.iq_length);
}

namespace {

/**
 * Sends SPECTRUM_SetSettings from the working values; a zero span keeps the spectrum setting valid at the narrowest span
 * the RBW allows.
 *
 * @param api the vendor functions
 * @param settings the settings the library holds, changed by the working values
 * @param state the working values of the write
 * @param min_span the library's smallest span in Hz
 * @param sweep_given whether the write carried a sweep entry
 *
 * @return the status of SPECTRUM_SetSettings
 */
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

// The output goes on, then its level is set; a failed level switches the output off again and names its function.
int switch_generator_on(Api const &api, double level_dbm, char const *&function) {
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

} // namespace

// The device stops before the first call that needs it, then every call goes out in request order; a status of the
// disconnected, unsupported, transfer or timeout set ends the write with its Error.
Result<void> RsaDevice::send_calls(Values const &changes, WriteState &state) {
  bool const sweep_given = !state.sweep_entries.empty() && state.sweep_problem.empty();
  for(WriteCall &call : state.calls) {
    int status = v::noError;
    char const *function = "";
    switch(call.kind) {
    case WriteCallKind::center:
      function = "CONFIG_SetCenterFreq";
      status = api.CONFIG_SetCenterFreq(state.center_hz);
      break;
    case WriteCallKind::settings:
      function = "SPECTRUM_SetSettings";
      status = send_settings(api, read_back.settings, state, limits.minSpan, sweep_given);
      break;
    case WriteCallKind::reference:
      function = "CONFIG_SetReferenceLevel";
      status = api.CONFIG_SetReferenceLevel(call.number);
      break;
    case WriteCallKind::auto_attenuation:
      function = "CONFIG_SetAutoAttenuationEnable";
      status = api.CONFIG_SetAutoAttenuationEnable(call.flag);
      break;
    case WriteCallKind::attenuation:
      function = "CONFIG_SetRFAttenuator";
      status = api.CONFIG_SetRFAttenuator(-call.number);
      break;
    case WriteCallKind::preamp:
      function = "CONFIG_SetRFPreampEnable";
      status = api.CONFIG_SetRFPreampEnable(call.flag);
      break;
    case WriteCallKind::detector:
      function = "SPECTRUM_SetTraceType";
      status = api.SPECTRUM_SetTraceType(v::SpectrumTrace1, true, static_cast<v::SpectrumDetectors>(static_cast<int>(call.number)));
      break;
    case WriteCallKind::trace_type: {
      function = "SPECTRUM_SetTraceType";
      auto const slot = static_cast<std::size_t>(call.number);
      status = api.SPECTRUM_SetTraceType(static_cast<v::SpectrumTraces>(slot), state.trace_enabled[slot], state.trace_detector[slot]);
      break;
    }
    case WriteCallKind::trigger_mode:
      function = "TRIG_SetTriggerMode";
      status = api.TRIG_SetTriggerMode(static_cast<v::TriggerMode>(static_cast<int>(call.number)));
      break;
    case WriteCallKind::trigger_source:
      function = "TRIG_SetTriggerSource";
      status = api.TRIG_SetTriggerSource(static_cast<v::TriggerSource>(static_cast<int>(call.number)));
      break;
    case WriteCallKind::trigger_transition:
      function = "TRIG_SetTriggerTransition";
      status = api.TRIG_SetTriggerTransition(static_cast<v::TriggerTransition>(static_cast<int>(call.number)));
      break;
    case WriteCallKind::trigger_level:
      function = "TRIG_SetIFPowerTriggerLevel";
      status = api.TRIG_SetIFPowerTriggerLevel(call.number);
      break;
    case WriteCallKind::trigger_position:
      function = "TRIG_SetTriggerPositionPercent";
      status = api.TRIG_SetTriggerPositionPercent(call.number);
      break;
    case WriteCallKind::generator_on:
      function = "TRKGEN_SetEnable";
      status = switch_generator_on(api, call.number, function);
      break;
    case WriteCallKind::generator_off:
      function = "TRKGEN_SetEnable";
      status = api.TRKGEN_SetEnable(false);
      break;
    case WriteCallKind::generator_level:
      function = "TRKGEN_SetOutputLevel";
      status = api.TRKGEN_SetOutputLevel(call.number);
      break;
    case WriteCallKind::keep_level:
      generator_level_copy = call.number;
      break;
    case WriteCallKind::clock_source:
      function = "CONFIG_SetFrequencyReferenceSource";
      status = api.CONFIG_SetFrequencyReferenceSource(static_cast<v::FREQREF_SOURCE>(static_cast<int>(call.number)));
      break;
    case WriteCallKind::gnss_enable:
      function = "GNSS_SetEnable";
      status = api.GNSS_SetEnable(call.flag);
      break;
    case WriteCallKind::gnss_system:
      function = "GNSS_SetSatSystem";
      status = api.GNSS_SetSatSystem(static_cast<v::GNSS_SATSYS>(static_cast<int>(call.number)));
      break;
    case WriteCallKind::gnss_antenna:
      function = "GNSS_SetAntennaPower";
      status = api.GNSS_SetAntennaPower(call.flag);
      break;
    case WriteCallKind::gnss_freq_correction:
      function = "CONFIG_SetModeGnssFreqRefCorrection";
      status = api.CONFIG_SetModeGnssFreqRefCorrection(static_cast<v::GFR_MODE>(static_cast<int>(call.number)));
      break;
    case WriteCallKind::gnss_time_align:
      function = "CONFIG_SetEnableGnssTimeRefAlign";
      status = api.CONFIG_SetEnableGnssTimeRefAlign(call.flag);
      break;
    case WriteCallKind::iq_config:
      status = configure_iq(state, function);
      break;
    case WriteCallKind::dpx:
      status = configure_dpx(state.dpx, function);
      break;
    case WriteCallKind::iq_stream:
      function = "IQSTREAM_SetAcqBandwidth";
      status = api.IQSTREAM_SetAcqBandwidth(state.stream_bandwidth_hz);
      break;
    case WriteCallKind::no_call: {
      // The call is dispatched by its entry's id: a generator.output entry while the output is on changes nothing.
      std::string_view const entry = changes[call.entries.front()].first;
      if(entry == "continuous") {
        continuous = call.flag;
      } else if(entry == "display.range") {
        display_range_db = call.number; // the plugin-side display range
      } else if(entry == "sweep_time") {
        sweep_time_s = call.number;
      }
      break;
    }
    }
    if(status == v::noError) {
      if(call.kind == WriteCallKind::generator_level) {
        generator_level_copy = call.number; // the copy follows every successful level write
      }
      continue;
    }
    if(ends_write(classify(status))) {
      Id const id = call.entries.size() == 1 ? changes[call.entries.front()].first : Id{};
      return std::unexpected{status_error(api, function, status, id)};
    }
    reject_call_entries(call, status, status_text(api, function, status), changes, state);
    if(call.kind == WriteCallKind::generator_on) {
      state.generator_failed = true;
    }
  }
  return {};
}

// A rejecting status makes the entries of its call rejected with the vendor text; a SetSettings status names only the
// spectrum entries it is about.
void RsaDevice::reject_call_entries(WriteCall const &call, int status, std::string const &message, Values const &changes, WriteState &state) {
  if(call.kind == WriteCallKind::settings) {
    for(std::size_t const index : call.entries) {
      if(settings_entry_hit(changes[index].first, status)) {
        state.rejected[index] = message;
      }
    }
    return;
  }
  for(std::size_t const index : call.entries) {
    state.rejected[index] = message;
  }
}

// A failed switch on rejects the generator entries of the write and the kept level goes back to what it was.
void RsaDevice::fail_generator_entries(WriteState &state, Values const &changes, std::optional<double> const &level_before) {
  for(auto const [position, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(position);
    if((entry.first == "generator.level" || entry.first == "generator.output") && !state.rejected[index].has_value()) {
      state.rejected[index] = "the tracking generator could not be switched on";
    }
  }
  generator_level_copy = level_before;
}

// Every accepted entry is applied when the read-back equals the request, else coerced; changed holds every value that
// differs from before the write, and the settings sequence rises once when one that shapes the data did.
WriteReport RsaDevice::build_report(Values const &changes, WriteState const &state, Values const &before) {
  WriteReport report;
  for(auto const [position, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(position);
    Id const &id = entry.first;
    Value const &requested = entry.second;
    WriteResult result;
    result.id = id;
    result.value = value_of(id);
    auto const &rejection = state.rejected[index];
    bool const coerced_window = state.window_coerced && std::ranges::find(state.sweep_entries, index) != state.sweep_entries.end();
    if(rejection.has_value()) {
      result.outcome = Outcome::rejected;
      result.message = rejection.value();
    } else if(coerced_window || !same_as_requested(id, requested, result.value, unit_is_linear(read_back.settings.verticalUnit))) {
      // The entries of a coerced window write report the window the library holds, whatever the read-back equality
      // would say.
      result.outcome = Outcome::coerced;
    } else {
      result.outcome = Outcome::applied;
    }
    report.results.push_back(std::move(result));
  }
  Values const after = snapshot();
  bool shaped = false;
  for(auto const [position, value] : enumerate(after)) {
    auto const index = static_cast<std::size_t>(position);
    // A mode change gives the schema other parameters: the value before is found by id.
    auto const old = index < before.size() && before[index].first == value.first ? before.begin() + position
                                                                                 : std::ranges::find(before, value.first, &Values::value_type::first);
    if(old != before.end() && values_equal(old->second, value.second)) {
      continue;
    }
    report.changed.push_back(value);
    Parameter const &parameter = built_schema.parameters[index];
    shaped = shaped || parameter.shapes_data;
  }
  if(shaped) {
    ++settings_sequence;
    held_frame.reset(); // a frame of the settings before is no longer wanted
  }
  report.settings_sequence = settings_sequence;
  return report;
}

namespace {

// The IQ block is configured last when the write ends in zero span and touched the sweep, the RBW or the sweep time.
void add_iq_config_call(Values const &changes, WriteState &state) {
  if(!state.zero_span) {
    return;
  }
  for(auto const [position, entry] : enumerate(changes)) {
    auto const index = static_cast<std::size_t>(position);
    if((is_sweep_id(entry.first) || entry.first == "rbw" || entry.first == "sweep_time") && !state.rejected[index].has_value()) {
      state.calls.push_back(WriteCall{.kind = WriteCallKind::iq_config, .number = 0, .flag = false, .entries = {index}});
      return;
    }
  }
}

// True when the library took none of the sweep entries or of the IQ configuration.
bool span_mode_rejected(WriteState const &state) {
  auto const rejected = [&](std::size_t index) { return state.rejected[index].has_value(); };
  return std::ranges::any_of(state.sweep_entries, rejected) || std::ranges::any_of(state.calls, [&](WriteCall const &call) {
           return call.kind == WriteCallKind::iq_config && std::ranges::any_of(call.entries, rejected);
         });
}

} // namespace

/**
 * Settles the mode entry before the validation, so the other entries are validated against the schema of the mode it asks
 * for. A change stops the device and rebuilds the schema; the DPX mode is configured on the way in, which reads its RBW
 * range and leaves the mode as it was when the library refuses.
 *
 * @param changes the requested entries, in request order
 * @param state receives the rejection of an invalid mode entry
 *
 * @return whether the mode changed, or the Error of the vendor call that stops or configures the device
 */
Result<bool> RsaDevice::apply_mode(Values const &changes, WriteState &state) {
  bool mode_changed = false;
  for(auto const [position, entry] : enumerate(changes)) {
    if(entry.first != "mode") {
      continue;
    }
    auto const *const text = std::get_if<std::string>(&entry.second);
    if(text == nullptr || (*text != "analyzer" && *text != "iq" && *text != "dpx")) {
      state.rejected[static_cast<std::size_t>(position)] = "not one of analyzer, iq, dpx";
      continue;
    }
    Mode wanted = Mode::analyzer;
    if(*text != "analyzer") {
      wanted = *text == "iq" ? Mode::iq : Mode::dpx;
    }
    if(wanted == mode) {
      continue;
    }
    if(auto const stopped = stop_run(); !stopped.has_value()) {
      return std::unexpected{stopped.error()};
    }
    held_frame.reset(); // a frame of the other mode is no longer wanted
    if(wanted == Mode::dpx) {
      char const *function = "";
      if(int const status = configure_dpx(dpx, function); status != v::noError) {
        return std::unexpected{status_error(api, function, status, "mode")};
      }
    }
    mode = wanted;
    mode_changed = true;
    built_schema = build_schema();
    if(auto const refreshed = refresh(stream_group); !refreshed.has_value()) {
      return std::unexpected{refreshed.error()};
    }
  }
  return mode_changed;
}

Result<WriteReport> RsaDevice::write(Values const &changes, [[maybe_unused]] Progress &progress) {
  Values const before = snapshot();
  auto const traces_before = enabled_traces();
  auto const unit_before = read_back.settings.verticalUnit;
  std::optional<double> const level_before = generator_level_copy;
  // Validate in order against the working values.
  WriteState state;
  state.rejected.assign(changes.size(), std::nullopt);
  auto const mode_switched = apply_mode(changes, state);
  if(!mode_switched.has_value()) {
    return std::unexpected{mode_switched.error()};
  }
  bool const mode_changed = *mode_switched;
  state.stream_bandwidth_hz = read_back.stream_bandwidth_hz;
  v::Spectrum_Settings const &settings = read_back.settings;
  state.start_hz = settings.actualStartFreq;
  state.stop_hz = settings.actualStopFreq;
  state.center_hz = read_back.center_hz;
  state.span_hz = settings.actualStopFreq - settings.actualStartFreq;
  state.rbw_hz = settings.actualRBW;
  state.points = settings.traceLength;
  state.window = settings.window;
  state.vbw_enabled = settings.enableVBW;
  state.vbw_hz = settings.vbw;
  state.unit = settings.verticalUnit;
  state.trace_enabled = read_back.trace_enabled;
  state.trace_detector = read_back.trace_detector;
  state.auto_attenuation = read_back.auto_attenuation;
  state.generator_on = read_back.generator_on;
  state.level_dbm = generator_level_copy;
  state.sweep_time_s = sweep_time_s;
  state.zero_span = zero_span;
  if(zero_span) { // the window of a zero span is the center
    state.start_hz = state.stop_hz = state.center_hz;
    state.span_hz = 0;
  }
  state.initial_center_hz = state.center_hz;
  state.initial_span_hz = state.span_hz;
  state.dpx = dpx;
  // A change of the DPX's RBW range or of its streams is a schema change.
  auto const dpx_shape = [this] { return std::tuple{dpx_min_rbw_hz, dpx_max_rbw_hz, dpx.spectrogram}; };
  auto const dpx_shape_before = dpx_shape();
  validate_entries(changes, state);
  reject_sweep_entries(state);
  if(!state.sweep_entries.empty() && state.sweep_problem.empty()) {
    state.zero_span = state.span_hz == 0;
  }
  if(mode == Mode::analyzer) {
    add_iq_config_call(changes, state);
  }

  // The calls with entries left are sent.
  std::erase_if(state.calls, [](WriteCall const &call) { return call.entries.empty(); });
  // SPECTRUM_SetSettings goes after CONFIG_SetCenterFreq, whatever the entry order: a wide span is valid only at the new center.
  auto const center_at = std::ranges::find(state.calls, WriteCallKind::center, &WriteCall::kind);
  auto const settings_at = std::ranges::find(state.calls, WriteCallKind::settings, &WriteCall::kind);
  if(center_at != state.calls.end() && settings_at < center_at) {
    std::rotate(settings_at, settings_at + 1, center_at + 1);
  }
  bool const needs_call = std::ranges::any_of(state.calls, [](WriteCall const &call) { return has_call(call.kind); });

  // The device stops before the calls that need it.
  if(needs_call) {
    if(auto const stopped = stop_run(); !stopped.has_value()) {
      return std::unexpected{stopped.error()};
    }
  }

  // The calls go out; a failed generator switch rejects the generator entries.
  if(auto const sent = send_calls(changes, state); !sent.has_value()) {
    return std::unexpected{sent.error()};
  }
  if(state.generator_failed) {
    fail_generator_entries(state, changes, level_before);
  }
  // The span mode follows the write unless the library took none of its sweep entries or its IQ configuration.
  bool const sweep_rejected = span_mode_rejected(state);
  if(!sweep_rejected) {
    zero_span = state.zero_span;
  }

  // Read back the groups the write touched; a write that made no call reads nothing, so a pending acquisition sees no
  // Get.
  if(needs_call) {
    GroupFlags groups = mode == Mode::iq ? (write_groups | stream_group) : write_groups;
    for(auto const &entry : changes) {
      if((groups_of(entry.first) & family_groups) != 0) {
        groups |= family_groups; // a clock, GNSS or GPS entry reads the whole family back
      }
    }
    if(auto const refreshed = refresh(groups); !refreshed.has_value()) {
      return std::unexpected{refreshed.error()};
    }
  }
  // A change of the enabled traces or of the unit is a schema change: the stream's channels and the unit strings
  // follow; the parameters keep their order.
  bool const schema_changed = mode_changed || enabled_traces() != traces_before || read_back.settings.verticalUnit != unit_before ||
                              (mode == Mode::dpx && dpx_shape() != dpx_shape_before);
  if(schema_changed) {
    built_schema = build_schema();
  }
  WriteReport report = build_report(changes, state, before);
  report.schema_changed = schema_changed;
  return report;
}

} // namespace rfbench::plugins::rsa
