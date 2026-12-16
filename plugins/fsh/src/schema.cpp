// The schema and the values of the fsh plugin (doc/plugins/fsh.md §3, §4): the parameters, the action and the stream
// of build_schema, and the value of every id from the settings and the plugin's own state.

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

// The RBW and VBW steps of fsh.md §4. NOLINT: naming every step of a documented ladder would say less than the values themselves.
// NOLINTNEXTLINE(readability-magic-numbers) the §4 RBW ladder as the manual lists it
constexpr std::array<double, 16> rbw_steps_hz{1, 3, 10, 30, 100, 300, 1e3, 3e3, 10e3, 30e3, 100e3, 200e3, 300e3, 1e6, 3e6, 5e6};
// NOLINTNEXTLINE(readability-magic-numbers) the §4 VBW ladder as the manual lists it
constexpr std::array<double, 14> vbw_steps_hz{1, 3, 10, 30, 100, 300, 1e3, 3e3, 10e3, 30e3, 100e3, 300e3, 1e6, 3e6};

// The limits of the schema's ranges (fsh.md §4).
constexpr double min_center_hz = 9e3;                 // the lowest sweep.center the FSH accepts
constexpr double max_frequency_offset_hz = 100e9;    // the freq.offset range: the widest converter the FSH knows
constexpr double max_level_offset_db = 200;          // the ref_level.offset range
constexpr double max_display_range_db = 150;         // the display.range range
constexpr double max_attenuation_db = 40;            // the highest input attenuation (fsh.md §4)
constexpr double attenuation_step_db = 5;            // the attenuation steps
// The maximum permissible CW input of the data sheet (fsh.md §3): +30 dBm from 10 dB attenuation up, +20 dBm below it.
constexpr double safe_input_high_dbm = 30;
constexpr double safe_input_low_dbm = 20;
constexpr double safe_input_min_attenuation_db = 10;
constexpr double max_sweep_count = 999;              // the trace[1].average_count range
constexpr double ref_level_range_min_dbm = -120;     // the bottom of the ref_level range in dBm (fsh.md §4)
constexpr double ref_level_range_max_dbm = 30;       // the top of the ref_level range in dBm (fsh.md §4)
constexpr double max_latitude_deg = 90;              // the coordinate ranges of the position (fsh.md §4)
constexpr double max_longitude_deg = 180;

// The two input impedances of fsh.md §4: the 75 ohm one assumes the RAZ matching pad and corrects the levels (§3).
constexpr double impedance_direct_ohm = 50;
constexpr double impedance_matching_ohm = 75;

// The network analyzer's window and IF bandwidth ranges of fsh.md §4 (v1's vna_min_hz, vna_max_hz): the bench refuses
// a 50 kHz start with -222 (M36), and the plugin enforces none of it.
constexpr double nan_min_frequency_hz = 1e5;
constexpr double nan_max_frequency_hz = 8e9;
constexpr double nan_min_if_bandwidth_hz = 1;
constexpr double nan_max_if_bandwidth_hz = 3e6;
// The tracking generator's level range of fsh.md §4: whole dB steps between -40 and 0 dBm.
constexpr double nan_min_level_dbm = -40;
constexpr double nan_max_level_dbm = 0;

// The conversions of a level in dBm to the units of fsh.md §3: 0 dBm is 223.6 mV at 50 Ω.
constexpr double dbuv_offset_db = 106.99;
constexpr double dbmv_offset_db = 46.99;
constexpr double volt_offset_db = 13.01;
constexpr double watt_offset_db = 30.0;

// A level in dBm as the selected unit shows it (fsh.md §3): the dB units by their offset at 50 Ω, V and W by the same
// conversion the sim uses, monotonic, so the ref_level range's limits map to limits. DBM and the field units stay dBm.
double from_dbm(double dbm, std::string_view scpi) {
  if (scpi == "DBUV") {
    return dbm + dbuv_offset_db;
  }
  if (scpi == "DBMV") {
    return dbm + dbmv_offset_db;
  }
  if (scpi == "V") {
    return std::pow(10.0, (dbm - volt_offset_db) / 20.0);
  }
  if (scpi == "W") {
    return std::pow(10.0, (dbm - watt_offset_db) / 10.0);
  }
  return dbm;
}

Parameter real_parameter(Id id, std::string label, std::string description, std::string unit, std::string tag, bool shapes) {
  Parameter parameter;
  parameter.id = std::move(id);
  parameter.label = std::move(label);
  parameter.description = std::move(description);
  parameter.type = Type::real;
  parameter.unit = std::move(unit);
  parameter.tag = std::move(tag);
  parameter.shapes_data = shapes;
  return parameter;
}

Parameter flag_parameter(Id id, std::string label, std::string description, std::string tag, bool shapes,
                         std::string auto_of = {}) {
  Parameter parameter = real_parameter(std::move(id), std::move(label), std::move(description), "", std::move(tag), shapes);
  parameter.type = Type::boolean;
  parameter.auto_of = std::move(auto_of);
  return parameter;
}

Parameter choice_parameter(Id id, std::string label, std::string description, std::string tag,
                           std::vector<Choice> choices) {
  Parameter parameter = real_parameter(std::move(id), std::move(label), std::move(description), "", std::move(tag), true);
  parameter.type = Type::choice;
  parameter.choices = std::move(choices);
  return parameter;
}

// One real argument of a marker result action (fsh.md §4): the plugin checks the number at run time (§2c).
Parameter action_parameter(Id id, std::string label, std::string description, std::string unit, Access access) {
  Parameter parameter;
  parameter.id = std::move(id);
  parameter.label = std::move(label);
  parameter.description = std::move(description);
  parameter.type = Type::real;
  parameter.unit = std::move(unit);
  parameter.access = access;
  return parameter;
}

} // namespace

// The units the instrument accepts with the axis in its current unit (fsh.md §3, bench 2026-12-11): the five
// without a field-strength transducer, the dBµV/m family with a dBµV/m axis, dBµA/m alone with a dBµA/m axis.
std::vector<std::string_view> FshDevice::unit_names() const {
  if (settings.unit == "DUAM") {
    return {"DUAM"};
  }
  if (settings.unit == "DUVM" || settings.unit == "V_M" || settings.unit == "W_M2") {
    return {"DUVM", "V_M", "W_M2"};
  }
  return {"DBM", "DBUV", "DBMV", "V", "W"};
}

// The selection a `SEL?` reply names: the file name when the label is one of the catalog's names, else the label as
// the device answered it (fsh.md §3).
std::string FshDevice::match_selection(std::string_view label) const {
  for (auto const &file : transducer_catalog) {
    if (file.name == label) {
      return file.name + "." + file.extension;
    }
  }
  return std::string{label};
}

// The choices of one transducer's `.select`: the catalog files of its list, `pritrd` for [1], `sectrd` for [2]; the
// id is the file name, the label the name without the extension (fsh.md §3, §4).
std::vector<Choice> FshDevice::factor_choices(std::size_t slot) const {
  std::string_view const extension = slot == 0 ? "pritrd" : "sectrd";
  std::vector<Choice> out;
  for (auto const &file : transducer_catalog) {
    if (file.extension == extension) {
      out.push_back(Choice{.id = file.name + "." + file.extension, .label = file.name, .tag_value = ""});
    }
  }
  return out;
}

// Whether the catalog holds this file name for the transducer of the slot (fsh.md §3).
bool FshDevice::holds_factor(std::size_t slot, std::string_view name) const {
  std::string_view const extension = slot == 0 ? "pritrd" : "sectrd";
  return std::ranges::any_of(transducer_catalog, [&](auto const &file) {
    return file.extension == extension && file.name + "." + file.extension == name;
  });
}

// The value of one of the six transducer ids (fsh.md §4).
Value FshDevice::value_of_transducer(Id const &id) const {
  auto const slot = id.starts_with("correction.transducer[1]") ? std::size_t{0} : std::size_t{1};
  if (id.ends_with(".state")) {
    return Value{transducers[slot].state};
  }
  if (id.ends_with(".select")) {
    auto const &select = transducers[slot].select;
    return select.empty() ? Value{} : Value{select};
  }
  auto const &unit = transducers[slot].unit;
  return unit.has_value() ? Value{*unit} : Value{};
}

// The value of one of the seven GPS ids (fsh.md §4.2): the receiver, the correction and the five position values,
// the coordinates and the satellites without a value while no fix is valid.
Value FshDevice::value_of_gps(Id const &id) const {
  if (id == "gps.receiver") {
    return Value{gps_state.receiver};
  }
  if (id == "gps.correction") {
    return Value{gps_state.correction};
  }
  if (id == "position.fix") {
    return Value{gps_position.fix};
  }
  if (id == "position.satellites") {
    return gps_position.satellites.has_value() ? Value{*gps_position.satellites} : Value{};
  }
  if (id == "position.latitude") {
    return gps_position.latitude.has_value() ? Value{*gps_position.latitude} : Value{};
  }
  if (id == "position.longitude") {
    return gps_position.longitude.has_value() ? Value{*gps_position.longitude} : Value{};
  }
  if (id == "position.altitude") {
    return gps_position.altitude.has_value() ? Value{*gps_position.altitude} : Value{};
  }
  return Value{};
}

// The value of one of the four window ids, computed from the settings' center and span (fsh.md §4.2).
Value FshDevice::value_of_window(Id const &id) const {
  if (id == "sweep.start") {
    return Value{settings.center_hz - (settings.span_hz / 2)};
  }
  if (id == "sweep.stop") {
    return Value{settings.center_hz + (settings.span_hz / 2)};
  }
  if (id == "sweep.center") {
    return Value{settings.center_hz};
  }
  return Value{settings.span_hz};
}

// The plugin's own read-only state values (§4): the options text, the power source and the battery.
Value FshDevice::value_of_state(Id const &id) const {
  if (id == "options") {
    return Value{options_text};
  }
  if (id == "power_source") {
    return Value{power_source};
  }
  return battery_percent.has_value() ? Value{*battery_percent} : Value{};
}

// The value of one of the five minor settings of Q7k: the frequency offset and step, the Y scale and the reference
// position, and the trigger level (§4.2).
Value FshDevice::value_of_minor(Id const &id) const {
  if (id == "freq.offset") {
    return Value{settings.freq_offset_hz};
  }
  if (id == "sweep.center_step") {
    return Value{settings.center_step_hz};
  }
  if (id == "display.scale") {
    return Value{std::string{find_name(display_scales, settings.y_scale).value_or("")}};
  }
  if (id == "display.ref_position") {
    return Value{settings.ref_position_pct};
  }
  if (id == "trigger.level") {
    return Value{settings.trigger_level_pct};
  }
  return Value{};
}

// The spectrum analyzer mode's measurement settings (§4.2): the bandwidths, the detector, the trace, the levels, the
// sweep and the trigger; an id it does not hold answers no value.
Value FshDevice::value_of_spectrum(Id const &id) const {
  if (id == "rbw") {
    return Value{settings.rbw_hz};
  }
  if (id == "rbw.auto") {
    return Value{settings.rbw_auto};
  }
  if (id == "vbw") {
    return Value{settings.vbw_hz};
  }
  if (id == "vbw.auto") {
    return Value{settings.vbw_auto};
  }
  if (id == "detector") {
    return Value{std::string{find_name(detectors, settings.detector).value_or("")}};
  }
  if (id == "trace[1].mode") {
    return Value{std::string{find_name(trace_modes, settings.trace_mode).value_or("")}};
  }
  if (id == "trace[1].average_count") {
    return Value{settings.sweep_count};
  }
  if (id == "unit.power") {
    return Value{settings.unit};
  }
  if (id == "ref_level") {
    return Value{settings.ref_level};
  }
  if (id == "ref_level.offset") {
    return Value{settings.ref_level_offset_db};
  }
  if (id == "display.range") {
    return Value{settings.display_range_db};
  }
  if (id == "attenuation") {
    return Value{settings.attenuation_db};
  }
  if (id == "attenuation.auto") {
    return Value{settings.attenuation_auto};
  }
  if (id == "max_input_level") {
    // fsh.md §3: the data sheet's CW rating follows the attenuation the instrument holds
    return Value{settings.attenuation_db >= safe_input_min_attenuation_db ? safe_input_high_dbm : safe_input_low_dbm};
  }
  if (id == "preamp") {
    return Value{settings.preamp};
  }
  if (id == "sweep_time") {
    return Value{settings.sweep_time_s};
  }
  if (id == "sweep_time.auto") {
    return Value{settings.sweep_time_auto};
  }
  if (id == "continuous") {
    return Value{continuous};
  }
  if (id == "trigger.source") {
    return Value{std::string{find_name(trigger_sources, settings.trigger_source).value_or("")}};
  }
  if (id == "trigger.slope") {
    return Value{std::string{find_name(trigger_slopes, settings.trigger_slope).value_or("")}};
  }
  if (id == "input_impedance") {
    return Value{settings.impedance_ohm};
  }
  if (id == "clock.source") {
    return Value{std::string{find_name(reference_sources, settings.reference).value_or("")}};
  }
  return Value{};
}

// The value of one of the network analyzer mode's ids (§4, P7b).
Value FshDevice::value_of_nan(Id const &id) const {
  if (id == "mode") {
    return Value{mode};
  }
  if (id == "sweep.start") {
    return Value{nan_settings.center_hz - (nan_settings.span_hz / 2)};
  }
  if (id == "sweep.stop") {
    return Value{nan_settings.center_hz + (nan_settings.span_hz / 2)};
  }
  if (id == "sweep.points") {
    return Value{trace_points};
  }
  if (id == "if_bandwidth") {
    return Value{nan_settings.if_bandwidth_hz};
  }
  if (id == "s_parameters.select") {
    // The choice the table holds for the SCPI name, or the name as the device answered it (fsh.md §4).
    auto const choice = find_name(nan_selects, nan_settings.s_parameter);
    return Value{choice.has_value() ? std::string{*choice} : nan_settings.s_parameter};
  }
  if (id == "generator.level") {
    return Value{nan_settings.tg_level_dbm};
  }
  if (id == "calibration.active") {
    return Value{calibration_state(cal_status, nan_settings.user_calibration)};
  }
  if (id == "continuous") {
    return Value{continuous};
  }
  return Value{};
}

// The value of one id as the settings and the plugin's own state hold it now (§4.2).
Value FshDevice::value_of(Id const &id) const {
  // The ids the two helpers below take (fsh.md §4.2); a set keeps the dispatch chain under its complexity limit,
  // and the helpers check their own ids again.
  static std::set<std::string_view> const minor_ids{"freq.offset", "sweep.center_step", "display.scale",
                                                    "display.ref_position", "trigger.level"};
  static std::set<std::string_view> const state_ids{"options", "power_source", "battery_percent"};
  if (mode == "network_analyzer") {
    return state_ids.contains(id) ? value_of_state(id) : value_of_nan(id);
  }
  if (id.starts_with("correction.transducer")) {
    return value_of_transducer(id);
  }
  if (id.starts_with("gps.") || id.starts_with("position.")) {
    return value_of_gps(id);
  }
  if (id == "sweep.start" || id == "sweep.stop" || id == "sweep.center" || id == "sweep.span") {
    return value_of_window(id);
  }
  if (id == "mode") {
    return Value{mode};
  }
  if (id == "sweep.points") {
    return Value{trace_points};
  }
  if (minor_ids.contains(id)) {
    return value_of_minor(id);
  }
  if (state_ids.contains(id)) {
    return value_of_state(id);
  }
  return value_of_spectrum(id);
}

// The ids of the mode's schema, in schema order (fsh.md §4): the network analyzer mode carries its own list.
std::span<std::string_view const> FshDevice::readable_ids() const {
  return mode == "network_analyzer" ? std::span<std::string_view const>{nan_readable}
                                    : std::span<std::string_view const>{readable};
}

// Every readable value, in schema order (§4.2).
Values FshDevice::snapshot() const {
  Values out;
  for (auto const id : readable_ids()) {
    out.emplace_back(Id{id}, value_of(Id{id}));
  }
  return out;
}

// The values of the shapes_data parameters the schema offers, without the position ones: the sequence rises for a
// shaping change only (§6.1).
Values FshDevice::shapes_now() const {
  Values out;
  for (Parameter const &parameter : built_schema.parameters) {
    if (parameter.shapes_data && parameter.access != Access::write) {
      out.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return out;
}

// The values the provenance of a frame carries (§6.2): the shapes_data parameters and the five `device.position`
// values, an entry without a value carrying `std::monostate`.
Values FshDevice::provenance_now() const {
  Values out;
  for (Parameter const &parameter : built_schema.parameters) {
    if (parameter.access != Access::write && (parameter.shapes_data || parameter.tag == "device.position")) {
      out.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return out;
}

// The schema of the FSH in the mode the plugin's copy holds (fsh.md §3, §4); the analyzer schema's choices of
// unit.power and ref_level follow the selected unit, so a unit change rebuilds it.
Schema FshDevice::build_schema() const {
  if (mode == "network_analyzer") {
    return build_nan_schema();
  }
  Schema schema;
  schema.device_label = "R&S " + model + " (" + firmware + ")";
  auto &out = schema.parameters;
  // The groups the untagged parameters name, so the web UI places them in their chips (doc/webui.md#screens).
  schema.groups = {Group{.id = "frequency", .label = "Frequency", .parent = ""},
                   Group{.id = "amplitude", .label = "Amplitude", .parent = ""},
                   Group{.id = "setup", .label = "Setup", .parent = ""},
                   Group{.id = "position", .label = "Position", .parent = ""},
                   Group{.id = "markers", .label = "Markers", .parent = ""}};

  auto mode = choice_parameter("mode", "Mode", "the instrument mode; only the analyzer and the network analyzer modes can be entered.",
                               "device.mode",
                               {Choice{.id = "analyzer", .label = "Spectrum analyzer", .tag_value = ""},
                                Choice{.id = "network_analyzer", .label = "Network analyzer", .tag_value = ""},
                                Choice{.id = "other", .label = "Other", .tag_value = ""}});
  out.push_back(std::move(mode));

  auto window = [&](Id id, char const *label, char const *description, char const *tag, double low) {
    auto parameter = real_parameter(std::move(id), label, description, "Hz", tag, true);
    parameter.ranges = {Range{.min = low, .max = max_frequency_hz, .step = 0}};
    out.push_back(std::move(parameter));
  };
  // The FREQ and SPAN menus in their order (fsh.md §3): the center with its step and the converter offset first, then
  // the window's edges, the span and the points.
  window("sweep.center", "Center", "the middle of the window; the span stays.", "spectrum.center", min_center_hz);
  auto center_step = real_parameter("sweep.center_step", "Center step",
                                    "the step the front panel's tuning moves the center by; tuning state, it shapes no "
                                    "data.",
                                    "Hz", "", false);
  center_step.ranges = {Range{.min = 1, .max = max_frequency_hz, .step = 0}};
  center_step.group = "frequency";
  out.push_back(std::move(center_step));
  auto freq_offset = real_parameter("freq.offset", "Frequency offset",
                                    "the frequency offset an external converter shifts the measurement window by; the "
                                    "window values and the frames' x axis follow the read-back center.",
                                    "Hz", "", true);
  freq_offset.ranges = {Range{.min = -max_frequency_offset_hz, .max = max_frequency_offset_hz, .step = 0}};
  freq_offset.group = "frequency";
  out.push_back(std::move(freq_offset));
  window("sweep.start", "Start", "the low edge of the sweep window.", "spectrum.start", 0);
  window("sweep.stop", "Stop", "the high edge of the sweep window.", "spectrum.stop", 0);
  auto span = real_parameter("sweep.span", "Span", "the width of the window; the center stays; 0 is zero span.", "Hz",
                             "spectrum.span", true);
  span.ranges = {Range{.min = 0, .max = 0, .step = 0}, Range{.min = 10, .max = max_frequency_hz, .step = 0}};
  out.push_back(std::move(span));

  Parameter points;
  points.id = "sweep.points";
  points.label = "Points";
  points.description = "the points per trace; the FSH always sweeps 631.";
  points.type = Type::integer;
  points.allowed = {static_cast<double>(trace_points)};
  points.shapes_data = true;
  points.tag = "spectrum.points";
  out.push_back(std::move(points));

  auto rbw = real_parameter("rbw", "RBW", "the resolution bandwidth; the FSH rounds other values.", "Hz", "spectrum.rbw",
                            true);
  for (double const step : rbw_steps_hz) {
    rbw.allowed.push_back(step);
  }
  out.push_back(std::move(rbw));
  out.push_back(flag_parameter("rbw.auto", "RBW auto", "the FSH picks the RBW from the span.", "", true, "rbw"));
  auto vbw = real_parameter("vbw", "VBW", "the video bandwidth; the FSH rounds other values.", "Hz", "spectrum.vbw", true);
  for (double const step : vbw_steps_hz) {
    vbw.allowed.push_back(step);
  }
  out.push_back(std::move(vbw));
  out.push_back(flag_parameter("vbw.auto", "VBW auto", "the FSH couples the VBW to the RBW.", "", true, "vbw"));

  out.push_back(choice_parameter("detector", "Detector", "the detector; the trace mode may couple it.", "spectrum.detector",
                                 {Choice{.id = "auto_peak", .label = "Auto peak", .tag_value = "peak"},
                                  Choice{.id = "peak", .label = "Positive peak", .tag_value = "peak"},
                                  Choice{.id = "neg_peak", .label = "Negative peak", .tag_value = "neg_peak"},
                                  Choice{.id = "sample", .label = "Sample", .tag_value = "sample"},
                                  Choice{.id = "rms", .label = "RMS", .tag_value = "rms"}}));
  out.push_back(choice_parameter("trace[1].mode", "Trace mode", "what the trace does over the sweeps.", "spectrum.trace_mode",
                                 {Choice{.id = "clear_write", .label = "Clear/write", .tag_value = "clear_write"},
                                  Choice{.id = "max_hold", .label = "Max hold", .tag_value = "max_hold"},
                                  Choice{.id = "min_hold", .label = "Min hold", .tag_value = "min_hold"},
                                  Choice{.id = "average", .label = "Average", .tag_value = "average"}}));
  auto count = real_parameter("trace[1].average_count", "Sweep count",
                              "the sweeps one measurement runs for the hold and average modes.", "", "spectrum.average_count",
                              true);
  count.type = Type::integer;
  count.ranges = {Range{.min = 1, .max = max_sweep_count, .step = 1}};
  out.push_back(std::move(count));

  // The AMPT menu in its order (fsh.md §3): the reference level, the display, the unit, the offset, the attenuation
  // with its auto, the preamp and the impedance; the transducers sit under the AMPT key and follow it.
  auto level = real_parameter("ref_level", "Reference level", "the top of the display; with automatic attenuation it sets the attenuation.",
                              std::string{unit_label(settings.unit)}, "spectrum.ref_level", true);
  if (settings.unit != "DUVM" && settings.unit != "V_M" && settings.unit != "W_M2" && settings.unit != "DUAM") {
    // The range follows the unit, like the value (fsh.md §4); the field units have none: their conversion to
    // dBm depends on the factor the device holds (fsh.md §3).
    level.ranges = {Range{.min = from_dbm(ref_level_range_min_dbm, settings.unit),
                          .max = from_dbm(ref_level_range_max_dbm, settings.unit), .step = 0}};
  }
  out.push_back(std::move(level));
  auto display_range = real_parameter("display.range", "Display range", "the level span from the reference level down.", "dB",
                                      "spectrum.display_range", false);
  display_range.ranges = {Range{.min = 1, .max = max_display_range_db, .step = 0}};
  out.push_back(std::move(display_range));
  auto ref_position = real_parameter("display.ref_position", "Reference position",
                                     "the reference position of the trace on the display; display only, the device "
                                     "rounds it to whole numbers.",
                                     "%", "", false);
  ref_position.ranges = {Range{.min = 0, .max = 10, .step = 0}};
  ref_position.group = "amplitude";
  out.push_back(std::move(ref_position));
  auto y_scale = choice_parameter("display.scale", "Y scale",
                                  "the level axis scale; display only — the trace data keeps the level unit.", "",
                                  {Choice{.id = "log", .label = "Log", .tag_value = ""},
                                   Choice{.id = "linear", .label = "Linear", .tag_value = ""}});
  y_scale.shapes_data = false; // the choice helper marks it shaping; the scale shapes no data (§4)
  y_scale.group = "amplitude";
  out.push_back(std::move(y_scale));
  std::vector<Choice> unit_choices;
  for (auto const name : unit_names()) { // the choices follow the axis unit, and with it the transducer state (fsh.md §3)
    unit_choices.push_back(Choice{.id = std::string{name}, .label = std::string{unit_label(name)}, .tag_value = std::string{unit_label(name)}});
  }
  out.push_back(choice_parameter("unit.power", "Unit", "the unit of the level axis; the reference level and the frames follow it.",
                                 "spectrum.level_unit", std::move(unit_choices)));
  auto offset = real_parameter("ref_level.offset", "Level offset",
                               "a gain or loss in front of the input that the levels include.", "dB", "", true);
  offset.ranges = {Range{.min = -max_level_offset_db, .max = max_level_offset_db, .step = 0}};
  offset.group = "amplitude";
  out.push_back(std::move(offset));
  auto attenuation = real_parameter("attenuation", "Attenuation", "the input attenuation.", "dB", "spectrum.attenuation", true);
  attenuation.ranges = {Range{.min = 0, .max = max_attenuation_db, .step = attenuation_step_db}};
  out.push_back(std::move(attenuation));
  out.push_back(flag_parameter("attenuation.auto", "Attenuation auto", "the FSH picks the attenuation from the reference level.",
                               "", true, "attenuation"));
  auto max_input = real_parameter("max_input_level", "Max input level",
                                  "the maximum permissible CW input level of the data sheet; it follows the attenuation.", "dBm",
                                  "device.max_input_level", false);
  max_input.access = Access::read;
  out.push_back(std::move(max_input));
  out.push_back(flag_parameter("preamp", "Preamp", "the preamplifier at the input.", "spectrum.preamp", true));
  auto impedance = real_parameter("input_impedance", "Impedance",
                                  "the nominal input impedance; 75 ohm assumes the RAZ matching pad and corrects the levels.",
                                  "Ω", "", true);
  impedance.allowed = {impedance_direct_ohm, impedance_matching_ohm};
  impedance.group = "amplitude";
  out.push_back(std::move(impedance));

  for (std::size_t const slot : iota(std::size_t{0}, transducer_count)) { // the two transducers of fsh.md §4, in schema order state, select, unit
    auto const number = std::to_string(slot + 1);
    auto const which = std::string{slot == 0 ? "Primary" : "Secondary"};
    out.push_back(flag_parameter("correction.transducer[" + number + "].state", which + " on",
                                 "the " + std::string{slot == 0 ? "primary" : "secondary"} + " transducer factor is applied.",
                                 "correction.transducer", true));
    out.push_back(choice_parameter("correction.transducer[" + number + "].select", which + " factor",
                                   "the factor the FSH applies; the choices are the FSH's catalog (fsh.md §3).",
                                   "correction.transducer", factor_choices(slot)));
    auto unit = real_parameter("correction.transducer[" + number + "].unit", which + " unit",
                               "the unit of the selected factor; nothing while no factor is selected.", "",
                               "correction.transducer", true);
    unit.type = Type::text;
    unit.access = Access::read;
    out.push_back(std::move(unit));
  }

  auto sweep_time = real_parameter("sweep_time", "Sweep time", "the time of one sweep.", "s", "spectrum.sweep_time", true);
  sweep_time.ranges = {Range{.min = 0, .max = 1000, .step = 0}};
  out.push_back(std::move(sweep_time));
  out.push_back(flag_parameter("sweep_time.auto", "Sweep time auto", "the FSH picks the sweep time.", "", true, "sweep_time"));
  out.push_back(flag_parameter("continuous", "Continuous", "measures while watched; off: only when armed.",
                               "spectrum.continuous", false));

  out.push_back(choice_parameter("trigger.source", "Trigger source",
                                 "the trigger that starts a sweep; external and video wait for their signal trigger.",
                                 "spectrum.trigger",
                                 {Choice{.id = "free_run", .label = "Free run", .tag_value = "free_run"},
                                      Choice{.id = "external", .label = "External", .tag_value = "external"},
                                      Choice{.id = "internal", .label = "Internal", .tag_value = "vendor:internal"},
                                      Choice{.id = "video", .label = "Video", .tag_value = "video"}}));
  auto trigger_level = real_parameter("trigger.level", "Trigger level",
                                      "the video trigger threshold as a percentage of the reference level; it acts "
                                      "under the video source in zero span.",
                                      "%", "spectrum.trigger", true);
  trigger_level.ranges = {Range{.min = 0, .max = 100, .step = 0}};
  out.push_back(std::move(trigger_level));
  out.push_back(choice_parameter("trigger.slope", "Trigger slope", "the edge of the trigger signal a sweep starts on.",
                                 "spectrum.trigger", {Choice{.id = "rising", .label = "Rising", .tag_value = "rising"},
                                                      Choice{.id = "falling", .label = "Falling", .tag_value = "falling"}}));

  // The SETUP key's general settings (fsh.md §3): the clock source, the options, the power source and the battery.
  auto clock = choice_parameter("clock.source", "Clock source",
                                "the frequency reference: the internal oscillator or an external 10 MHz signal.", "",
                                {Choice{.id = "internal", .label = "Internal", .tag_value = ""},
                                 Choice{.id = "external", .label = "External", .tag_value = ""}});
  clock.group = "setup";
  out.push_back(std::move(clock));
  Parameter options;
  options.id = "options";
  options.label = "Options";
  options.description = "the options the FSH reports.";
  options.type = Type::text;
  options.access = Access::read;
  options.group = "setup";
  out.push_back(std::move(options));
  auto source = choice_parameter("power_source", "Power source", "where the FSH gets its power.", "",
                                 {Choice{.id = "mains", .label = "Mains", .tag_value = ""},
                                  Choice{.id = "battery", .label = "Battery", .tag_value = ""}});
  source.access = Access::read;
  source.shapes_data = false;
  source.group = "setup";
  out.push_back(std::move(source));
  auto charge = real_parameter("battery_percent", "Battery", "the battery charge; no value without a battery.", "%", "", false);
  charge.access = Access::read;
  charge.ranges = {Range{.min = 0, .max = 100, .step = 0}};
  charge.group = "setup";
  out.push_back(std::move(charge));

  // The GPS: the receiver switch first — the position values need it — and the coordinates right under it.
  auto receiver = flag_parameter("gps.receiver", "GPS receiver", "the GPS receiver is on; the position needs it.", "",
                                 false);
  receiver.group = "position";
  out.push_back(std::move(receiver));
  auto latitude = real_parameter("position.latitude", "Latitude",
                                 "the latitude the GPS reports; no value while no fix is valid.", "°",
                                 "device.position", false);
  latitude.access = Access::read;
  latitude.ranges = {Range{.min = -max_latitude_deg, .max = max_latitude_deg, .step = 0}};
  out.push_back(std::move(latitude));
  auto longitude = real_parameter("position.longitude", "Longitude",
                                  "the longitude the GPS reports; no value while no fix is valid.", "°",
                                  "device.position", false);
  longitude.access = Access::read;
  longitude.ranges = {Range{.min = -max_longitude_deg, .max = max_longitude_deg, .step = 0}};
  out.push_back(std::move(longitude));
  auto altitude = real_parameter("position.altitude", "Altitude",
                                 "the altitude in m above sea level; no value while no fix is valid.", "m",
                                 "device.position", false);
  altitude.access = Access::read;
  out.push_back(std::move(altitude));
  auto fix = choice_parameter("position.fix", "Fix",
                              "the fix state: `none` while no fix is valid, else the signal quality.", "device.position",
                              {Choice{.id = "none", .label = "No fix", .tag_value = "none"},
                               Choice{.id = "insufficient", .label = "Insufficient", .tag_value = "vendor:insufficient"},
                               Choice{.id = "low", .label = "Low", .tag_value = "vendor:low"},
                               Choice{.id = "medium", .label = "Medium", .tag_value = "vendor:medium"},
                               Choice{.id = "high", .label = "High", .tag_value = "vendor:high"},
                               Choice{.id = "excellent", .label = "Excellent", .tag_value = "vendor:excellent"}});
  fix.access = Access::read;
  fix.shapes_data = false; // the choice helper marks it shaping; the position values are no shapes_data
  out.push_back(std::move(fix));
  auto satellites = real_parameter("position.satellites", "Satellites",
                                   "the satellites the receiver tracks; no value while no fix is valid.", "",
                                   "device.position", false);
  satellites.type = Type::integer;
  satellites.access = Access::read;
  out.push_back(std::move(satellites));
  auto correction = real_parameter("gps.correction", "Frequency correction",
                                   "the frequency correction factor the FSH derives from the GPS reference; 1 while the receiver is inactive.",
                                   "", "", false);
  correction.access = Access::read;
  correction.group = "position";
  out.push_back(std::move(correction));

  Action single;
  single.id = "single_sweep";
  single.label = "Single sweep";
  single.description = "arms one measurement; its frame comes from acquire.";
  single.tag = "spectrum.single_sweep";
  schema.actions.push_back(std::move(single));

  // The three marker result actions of device model §5: one synchronised sweep under marker 1, the device back as
  // found after it (fsh.md §2c); no tag — no layer-2 consumer keys on them yet. Their group is the Markers chip.
  Action counter;
  counter.id = "frequency_counter";
  counter.label = "Frequency counter";
  counter.description = "the FSH's frequency counter at the marker position.";
  counter.group = "markers";
  counter.arguments = {action_parameter("frequency", "Frequency", "the position the counter counts at.", "Hz",
                                        Access::read_write)};
  counter.results = {action_parameter("frequency", "Frequency", "the counted frequency; no value when the FSH counts nothing.",
                                      "Hz", Access::read)};
  counter.long_running = true;
  counter.cancellable = true;
  schema.actions.push_back(std::move(counter));

  Action noise;
  noise.id = "noise_marker";
  noise.label = "Noise marker";
  noise.description = "the FSH's noise marker at a frequency: the noise power density per Hz.";
  noise.group = "markers";
  noise.arguments = {action_parameter("frequency", "Frequency", "the position the noise marker reads at.", "Hz",
                                      Access::read_write)};
  noise.results = {action_parameter("noise", "Noise", "the noise power density in the level unit per Hz; no value when the FSH finds none.",
                                    "", Access::read)};
  noise.long_running = true;
  noise.cancellable = true;
  schema.actions.push_back(std::move(noise));

  Action ndb;
  ndb.id = "ndb_down";
  ndb.label = "N dB down";
  ndb.description = "the FSH's N dB down measurement around the marker: the two crossings and their spacing.";
  ndb.group = "markers";
  ndb.arguments = {action_parameter("frequency", "Frequency", "the position the measurement centres on.", "Hz",
                                    Access::read_write),
                   action_parameter("db", "Distance", "the distance below the marker; negative for an N dB up measurement.",
                                    "dB", Access::read_write)};
  ndb.results = {action_parameter("left_frequency", "Left frequency", "the lower crossing; no value when the FSH finds none.",
                                  "Hz", Access::read),
                 action_parameter("right_frequency", "Right frequency", "the upper crossing; no value when the FSH finds none.",
                                  "Hz", Access::read),
                 action_parameter("bandwidth", "Bandwidth", "the spacing of the two crossings; no value when the FSH finds none.",
                                  "Hz", Access::read)};
  ndb.long_running = true;
  ndb.cancellable = true;
  schema.actions.push_back(std::move(ndb));

  device::Stream spectrum;
  spectrum.id = "spectrum";
  spectrum.label = "Spectrum";
  spectrum.kind = StreamKind::trace;
  spectrum.channels = {Id{"trace[1]"}};
  schema.streams.push_back(std::move(spectrum));
  return schema;
}

// The schema of the FSH in the network analyzer mode (fsh.md §4, P7b): the shared rows and the mode's own — the
// window derived from the settings query's fields 1–2, the IF bandwidth, the S-parameter selection, the tracking
// generator's level and the calibration state; no transducer, GPS, trigger or marker rows.
Schema FshDevice::build_nan_schema() const {
  Schema schema;
  schema.device_label = "R&S " + model + " (" + firmware + ")";
  auto &out = schema.parameters;

  auto mode = choice_parameter("mode", "Mode", "the instrument mode; only the analyzer and the network analyzer modes can be entered.",
                               "device.mode",
                               {Choice{.id = "analyzer", .label = "Spectrum analyzer", .tag_value = ""},
                                Choice{.id = "network_analyzer", .label = "Network analyzer", .tag_value = ""},
                                Choice{.id = "other", .label = "Other", .tag_value = ""}});
  out.push_back(std::move(mode));

  auto window = [&](Id id, char const *label, char const *description) {
    std::string tag = id == "sweep.start" ? "spectrum.start" : "spectrum.stop";
    auto parameter = real_parameter(std::move(id), label, description, "Hz", std::move(tag), true);
    parameter.ranges = {Range{.min = nan_min_frequency_hz, .max = std::min(max_frequency_hz, nan_max_frequency_hz), .step = 0}};
    out.push_back(std::move(parameter));
  };
  window("sweep.start", "Start", "the low edge of the sweep window.");
  window("sweep.stop", "Stop", "the high edge of the sweep window.");

  Parameter points;
  points.id = "sweep.points";
  points.label = "Points";
  points.description = "the points per trace; the FSH always sweeps 631.";
  points.type = Type::integer;
  points.allowed = {static_cast<double>(trace_points)};
  points.shapes_data = true;
  points.tag = "spectrum.points";
  out.push_back(std::move(points));

  auto if_bandwidth = real_parameter("if_bandwidth", "IF bandwidth", "the IF bandwidth the sweep runs at; the bench accepts the manual's range and more (M39).",
                                     "Hz", "vna.if_bandwidth", true);
  if_bandwidth.log_scale = true;
  if_bandwidth.ranges = {Range{.min = nan_min_if_bandwidth_hz, .max = nan_max_if_bandwidth_hz, .step = 0}};
  out.push_back(std::move(if_bandwidth));

  out.push_back(choice_parameter("s_parameters.select", "S-parameters",
                                 "the measured S-parameter; the stream's channel and the frame's data follow it.", "vna.parameters",
                                 {Choice{.id = "transmission", .label = "S12", .tag_value = "s12"},
                                  Choice{.id = "reflection", .label = "S22", .tag_value = "s22"}}));

  auto level = real_parameter("generator.level", "Level",
                              "the tracking generator's output level; the stimulus is on while the sweep runs.", "dBm",
                              "generator.level", true);
  level.ranges = {Range{.min = nan_min_level_dbm, .max = nan_max_level_dbm, .step = 1}};
  out.push_back(std::move(level));

  auto calibration = real_parameter("calibration.active", "Calibration",
                                    "the calibration the FSH applies to its S-parameters; the plugin runs none of its own.", "",
                                    "vna.calibration", true);
  calibration.type = Type::text;
  calibration.access = Access::read;
  out.push_back(std::move(calibration));

  out.push_back(flag_parameter("continuous", "Continuous", "measures while watched; off: only when armed.",
                               "spectrum.continuous", false));

  Parameter options;
  options.id = "options";
  options.label = "Options";
  options.description = "the options the FSH reports.";
  options.type = Type::text;
  options.access = Access::read;
  out.push_back(std::move(options));
  auto source = choice_parameter("power_source", "Power source", "where the FSH gets its power.", "",
                                 {Choice{.id = "mains", .label = "Mains", .tag_value = ""},
                                  Choice{.id = "battery", .label = "Battery", .tag_value = ""}});
  source.access = Access::read;
  source.shapes_data = false;
  out.push_back(std::move(source));
  auto charge = real_parameter("battery_percent", "Battery", "the battery charge; no value without a battery.", "%", "", false);
  charge.access = Access::read;
  charge.ranges = {Range{.min = 0, .max = 100, .step = 0}};
  out.push_back(std::move(charge));

  Action single;
  single.id = "single_sweep";
  single.label = "Single sweep";
  single.description = "arms one measurement; its frame comes from acquire.";
  single.tag = "spectrum.single_sweep";
  schema.actions.push_back(std::move(single));

  // The stream's one channel is the selection's, lowercase as device model §5 spells the S-parameter ids.
  device::Stream s_parameters;
  s_parameters.id = "s_parameters";
  s_parameters.label = "S-parameters";
  s_parameters.kind = StreamKind::trace;
  s_parameters.channels = {Id{nan_channel_id(nan_settings.s_parameter)}};
  schema.streams.push_back(std::move(s_parameters));
  return schema;
}

} // namespace rfbench::plugins::fsh