// The values of the fsh plugin: the value of every id from the settings and the plugin's own state.

#include "fsh_internal.hpp"

#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rfbench::plugins::fsh {

using namespace rfbench::device;

namespace {

// The maximum permissible CW input of the data sheet: +30 dBm from 10 dB attenuation up, +20 dBm below it.
constexpr double safe_input_high_dbm = 30;
constexpr double safe_input_low_dbm = 20;
constexpr double safe_input_min_attenuation_db = 10;
} // namespace

// The selection a `SEL?` reply names: the file name when the label is one of the catalog's names, else the label as the
// device answered it.
std::string FshDevice::match_selection(std::string_view label) const {
  for(auto const &file : transducer_catalog) {
    if(file.name == label) {
      return file.name + "." + file.extension;
    }
  }
  return std::string{label};
}

// The value of one of the six transducer ids.
Value FshDevice::value_of_transducer(Id const &id) const {
  auto const slot = id.starts_with("correction.transducer[1]") ? std::size_t{0} : std::size_t{1};
  if(id.ends_with(".state")) {
    return Value{transducers[slot].state};
  }
  if(id.ends_with(".select")) {
    auto const &select = transducers[slot].select;
    return select.empty() ? Value{} : Value{select};
  }
  auto const &unit = transducers[slot].unit;
  return unit.has_value() ? Value{*unit} : Value{};
}

// The value of one of the seven GPS ids: the receiver, the correction and the five position values, the coordinates and
// the satellites without a value while no fix is valid.
Value FshDevice::value_of_gps(Id const &id) const {
  if(id == "gps.receiver") {
    return Value{gps_state.receiver};
  }
  if(id == "gps.correction") {
    return Value{gps_state.correction};
  }
  if(id == "position.fix") {
    return Value{gps_position.fix};
  }
  if(id == "position.satellites") {
    return gps_position.satellites.has_value() ? Value{*gps_position.satellites} : Value{};
  }
  if(id == "position.latitude") {
    return gps_position.latitude.has_value() ? Value{*gps_position.latitude} : Value{};
  }
  if(id == "position.longitude") {
    return gps_position.longitude.has_value() ? Value{*gps_position.longitude} : Value{};
  }
  if(id == "position.altitude") {
    return gps_position.altitude.has_value() ? Value{*gps_position.altitude} : Value{};
  }
  return Value{};
}

// The value of one of the four window ids, computed from the settings' center and span.
Value FshDevice::value_of_window(Id const &id) const {
  if(id == "sweep.start") {
    return Value{settings.center_hz - (settings.span_hz / 2)};
  }
  if(id == "sweep.stop") {
    return Value{settings.center_hz + (settings.span_hz / 2)};
  }
  if(id == "sweep.center") {
    return Value{settings.center_hz};
  }
  return Value{settings.span_hz};
}

// The plugin's own read-only state values: the options text, the power source and the battery.
Value FshDevice::value_of_state(Id const &id) const {
  if(id == "options") {
    return Value{options_text};
  }
  if(id == "power_source") {
    return Value{power_source};
  }
  if(id == "battery_percent" && battery_percent.has_value()) {
    return Value{*battery_percent};
  }
  return Value{};
}

// The value of one of the five minor settings: the frequency offset and step, the Y scale and the reference position,
// and the trigger level.
Value FshDevice::value_of_minor(Id const &id) const {
  if(id == "freq.offset") {
    return Value{settings.freq_offset_hz};
  }
  if(id == "sweep.center_step") {
    return Value{settings.center_step_hz};
  }
  if(id == "display.scale") {
    return Value{std::string{find_name(display_scales, settings.y_scale).value_or("")}};
  }
  if(id == "display.ref_position") {
    return Value{settings.ref_position_pct};
  }
  if(id == "trigger.level") {
    return Value{settings.trigger_level_pct};
  }
  return value_of_state(id);
}

// The spectrum analyzer mode's measurement settings: the bandwidths, the detector, the trace, the levels, the sweep and
// the trigger; an id it does not hold answers no value.
Value FshDevice::value_of_spectrum(Id const &id) const {
  if(id == "rbw") {
    return Value{settings.rbw_hz};
  }
  if(id == "rbw.auto") {
    return Value{settings.rbw_auto};
  }
  if(id == "vbw") {
    return Value{settings.vbw_hz};
  }
  if(id == "vbw.auto") {
    return Value{settings.vbw_auto};
  }
  if(id == "detector") {
    return Value{std::string{find_name(detectors, settings.detector).value_or("")}};
  }
  if(id == "trace[1].mode") {
    return Value{std::string{find_name(trace_modes, settings.trace_mode).value_or("")}};
  }
  if(id == "trace[1].average_count") {
    return Value{settings.sweep_count};
  }
  if(id == "unit.power") {
    return Value{settings.unit};
  }
  if(id == "ref_level") {
    return Value{settings.ref_level};
  }
  if(id == "ref_level.offset") {
    return Value{settings.ref_level_offset_db};
  }
  if(id == "display.range") {
    return Value{settings.display_range_db};
  }
  if(id == "attenuation") {
    return Value{settings.attenuation_db};
  }
  if(id == "attenuation.auto") {
    return Value{settings.attenuation_auto};
  }
  if(id == "max_input_level") {
    // The data sheet's CW rating follows the attenuation the instrument holds
    return Value{settings.attenuation_db >= safe_input_min_attenuation_db ? safe_input_high_dbm : safe_input_low_dbm};
  }
  if(id == "preamp") {
    return Value{settings.preamp};
  }
  if(id == "sweep_time") {
    return Value{settings.sweep_time_s};
  }
  if(id == "sweep_time.auto") {
    return Value{settings.sweep_time_auto};
  }
  if(id == "continuous") {
    return Value{continuous};
  }
  if(id == "trigger.source") {
    return Value{std::string{find_name(trigger_sources, settings.trigger_source).value_or("")}};
  }
  if(id == "trigger.slope") {
    return Value{std::string{find_name(trigger_slopes, settings.trigger_slope).value_or("")}};
  }
  if(id == "input_impedance") {
    return Value{settings.impedance_ohm};
  }
  if(id == "clock.source") {
    return Value{std::string{find_name(reference_sources, settings.reference).value_or("")}};
  }
  return value_of_minor(id);
}

// The value of one of the network analyzer mode's ids.
Value FshDevice::value_of_nan(Id const &id) const {
  if(id == "mode") {
    return Value{mode};
  }
  if(id == "sweep.start") {
    return Value{nan_settings.center_hz - (nan_settings.span_hz / 2)};
  }
  if(id == "sweep.stop") {
    return Value{nan_settings.center_hz + (nan_settings.span_hz / 2)};
  }
  if(id == "sweep.points") {
    return Value{trace_points};
  }
  if(id == "if_bandwidth") {
    return Value{nan_settings.if_bandwidth_hz};
  }
  if(id == "s_parameters.select") {
    // The choice the table holds for the SCPI name, or the name as the device answered it.
    auto const choice = find_name(nan_selects, nan_settings.s_parameter);
    return Value{choice.has_value() ? std::string{*choice} : nan_settings.s_parameter};
  }
  if(id == "generator.level") {
    return Value{nan_settings.tg_level_dbm};
  }
  if(id == "calibration.active") {
    return Value{calibration_state(cal_status, nan_settings.user_calibration)};
  }
  if(id == "continuous") {
    return Value{continuous};
  }
  return value_of_state(id);
}

// The value of one id as the settings and the plugin's own state hold it now.
Value FshDevice::value_of(Id const &id) const {
  if(mode == "network_analyzer") {
    return value_of_nan(id);
  }
  if(id.starts_with("correction.transducer")) {
    return value_of_transducer(id);
  }
  if(id.starts_with("gps.") || id.starts_with("position.")) {
    return value_of_gps(id);
  }
  if(is_window_id(id)) {
    return value_of_window(id);
  }
  if(id == "mode") {
    return Value{mode};
  }
  if(id == "sweep.points") {
    return Value{trace_points};
  }
  return value_of_spectrum(id);
}

// The ids of the schema's parameters the device reads, in schema order.
std::vector<Id> FshDevice::readable_ids() const {
  std::vector<Id> ids;
  for(Parameter const &parameter : built_schema.parameters) {
    if(parameter.access != Access::write) {
      ids.push_back(parameter.id);
    }
  }
  return ids;
}

// Every readable value, in schema order.
Values FshDevice::snapshot() const {
  Values out;
  for(Id const &id : readable_ids()) {
    out.emplace_back(id, value_of(id));
  }
  return out;
}

// The values of the shapes_data parameters the schema offers, without the position ones: the sequence rises for a
// shaping change only.
Values FshDevice::shapes_now() const {
  Values out;
  for(Parameter const &parameter : built_schema.parameters) {
    if(parameter.shapes_data && parameter.access != Access::write) {
      out.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return out;
}

// The values the provenance of a frame carries: the shapes_data parameters and the five `device.position` values, an
// entry without a value carrying `std::monostate`.
Values FshDevice::provenance_now() const {
  Values out;
  for(Parameter const &parameter : built_schema.parameters) {
    if(parameter.access != Access::write && (parameter.shapes_data || parameter.tag == "device.position")) {
      out.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return out;
}

} // namespace rfbench::plugins::fsh
