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

// A manual's name matches case-insensitively as a prefix of at least three letters, as the GPS quality does.
std::string calibration_state(std::string_view cal_stat, bool user_calibration) {
  auto const prefix = [](std::string_view reply, std::string_view name) {
    if(reply.size() < 3 || reply.size() > name.size()) {
      return false;
    }
    return std::ranges::equal(reply, name.substr(0, reply.size()), [](char given, char manual) {
      return std::tolower(static_cast<unsigned char>(given)) == std::tolower(static_cast<unsigned char>(manual));
    });
  };
  if(prefix(trim(cal_stat), "APPROXIMATED")) {
    return "approximated";
  }
  return user_calibration ? "user" : "factory";
}

// Maximum CW input of the data sheet: +30 dBm from 10 dB attenuation up, +20 dBm below.
constexpr double safe_input_high_dbm = 30;
constexpr double safe_input_low_dbm = 20;
constexpr double safe_input_min_attenuation_db = 10;
} // namespace

// The file name when the label is one of the catalog's, else the label as the device answered it.
// A primary and a secondary factor may have one name.
std::string FshDevice::match_selection(std::string_view label, std::size_t slot) const {
  std::string_view const extension = slot == 0 ? "pritrd" : "sectrd";
  for(auto const &file : transducer_catalog) {
    if(file.name == label && file.extension == extension) {
      return file.name + "." + file.extension;
    }
  }
  return std::string{label};
}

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

// The coordinates and the satellites have no value while no fix is valid.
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

// No value for an id it does not hold.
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

Value FshDevice::value_of_nan(Id const &id) const {
  if(id == "mode") {
    return Value{mode_id(mode)};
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
    // Or the name as the device answered it.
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

Value FshDevice::value_of(Id const &id) const {
  if(mode == Mode::network) {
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
    return Value{mode_id(mode)};
  }
  if(id == "sweep.points") {
    return Value{trace_points};
  }
  return value_of_spectrum(id);
}

std::vector<Id> FshDevice::readable_ids() const {
  Schema const current_schema = schema_of(mode);
  std::vector<Id> ids;
  for(Parameter const &parameter : current_schema.parameters) {
    if(parameter.access != Access::write) {
      ids.push_back(parameter.id);
    }
  }
  return ids;
}

Values FshDevice::snapshot() const {
  Values out;
  for(Id const &id : readable_ids()) {
    out.emplace_back(id, value_of(id));
  }
  return out;
}

// Without the position ones: the sequence rises for a shaping change only.
Values FshDevice::shapes_now() const {
  Schema const current_schema = schema_of(mode);
  Values out;
  for(Parameter const &parameter : current_schema.parameters) {
    if(parameter.shapes_data && parameter.access != Access::write) {
      out.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return out;
}

// With the five `device.position` values; one without a value carries `std::monostate`.
Values FshDevice::provenance_now() const {
  Schema const current_schema = schema_of(mode);
  Values out;
  for(Parameter const &parameter : current_schema.parameters) {
    if(parameter.access != Access::write && (parameter.shapes_data || parameter.tag == "device.position")) {
      out.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return out;
}

} // namespace rfbench::plugins::fsh
