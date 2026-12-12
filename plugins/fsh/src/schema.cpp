// The schema and the values of the fsh plugin (doc/plugins/fsh.md §3, §4): the parameters, the action and the stream
// of build_schema, and the value of every id from the settings and the plugin's own state.

#include "fsh_internal.hpp"

#include <array>
#include <cmath>
#include <cstddef>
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
constexpr double max_level_offset_db = 200;          // the ref_level.offset range
constexpr double max_display_range_db = 150;         // the display.range range
constexpr double max_attenuation_db = 40;            // the highest input attenuation (fsh.md §4)
constexpr double attenuation_step_db = 5;            // the attenuation steps
constexpr double max_sweep_count = 999;              // the trace[1].average_count range
constexpr double ref_level_range_min_dbm = -120;     // the bottom of the ref_level range in dBm (fsh.md §4)
constexpr double ref_level_range_max_dbm = 30;       // the top of the ref_level range in dBm (fsh.md §4)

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

// The value of one id as the settings and the plugin's own state hold it now (§4.2).
Value FshDevice::value_of(Id const &id) const {
  if (id == "correction.transducer[1].state" || id == "correction.transducer[2].state" ||
      id == "correction.transducer[1].select" || id == "correction.transducer[2].select" ||
      id == "correction.transducer[1].unit" || id == "correction.transducer[2].unit") {
    return value_of_transducer(id);
  }
  if (id == "mode") {
    return Value{mode};
  }
  if (id == "sweep.start") {
    return Value{settings.center_hz - (settings.span_hz / 2)};
  }
  if (id == "sweep.stop") {
    return Value{settings.center_hz + (settings.span_hz / 2)};
  }
  if (id == "sweep.center") {
    return Value{settings.center_hz};
  }
  if (id == "sweep.span") {
    return Value{settings.span_hz};
  }
  if (id == "sweep.points") {
    return Value{trace_points};
  }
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
  if (id == "options") {
    return Value{options_text};
  }
  if (id == "power_source") {
    return Value{power_source};
  }
  if (id == "battery_percent") {
    return battery_percent.has_value() ? Value{*battery_percent} : Value{};
  }
  return Value{};
}

// Every readable value, in schema order (§4.2).
Values FshDevice::snapshot() const {
  Values out;
  for (auto const id : readable) {
    out.emplace_back(Id{id}, value_of(Id{id}));
  }
  return out;
}

// The values of the shapes_data parameters the schema offers (§6.2); the provenance of a frame carries them.
Values FshDevice::provenance_now() const {
  Values out;
  for (Parameter const &parameter : built_schema.parameters) {
    if (parameter.shapes_data && parameter.access != Access::write) {
      out.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return out;
}

// The schema of the FSH in the analyzer mode (fsh.md §3, §4); the choices of unit.power and ref_level follow the
// selected unit, so a unit change rebuilds it.
Schema FshDevice::build_schema() const {
  Schema schema;
  schema.device_label = "R&S " + model + " (" + firmware + ")";
  auto &out = schema.parameters;

  auto mode = choice_parameter("mode", "Mode", "the instrument mode; only the analyzer mode can be entered.", "device.mode",
                               {Choice{.id = "analyzer", .label = "Spectrum analyzer", .tag_value = ""},
                                Choice{.id = "network_analyzer", .label = "Network analyzer", .tag_value = ""},
                                Choice{.id = "other", .label = "Other", .tag_value = ""}});
  out.push_back(std::move(mode));

  auto window = [&](Id id, char const *label, char const *description, char const *tag, double low) {
    auto parameter = real_parameter(std::move(id), label, description, "Hz", tag, true);
    parameter.ranges = {Range{.min = low, .max = max_frequency_hz, .step = 0}};
    out.push_back(std::move(parameter));
  };
  window("sweep.start", "Start", "the low edge of the sweep window.", "spectrum.start", 0);
  window("sweep.stop", "Stop", "the high edge of the sweep window.", "spectrum.stop", 0);
  window("sweep.center", "Center", "the middle of the window; the span stays.", "spectrum.center", min_center_hz);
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

  std::vector<Choice> unit_choices;
  for (auto const name : unit_names()) { // the choices follow the axis unit, and with it the transducer state (fsh.md §3)
    unit_choices.push_back(Choice{.id = std::string{name}, .label = std::string{unit_label(name)}, .tag_value = std::string{unit_label(name)}});
  }
  out.push_back(choice_parameter("unit.power", "Unit", "the unit of the level axis; the reference level and the frames follow it.",
                                 "spectrum.level_unit", std::move(unit_choices)));
  auto level = real_parameter("ref_level", "Reference level", "the top of the display; with automatic attenuation it sets the attenuation.",
                              std::string{unit_label(settings.unit)}, "spectrum.ref_level", true);
  if (settings.unit != "DUVM" && settings.unit != "V_M" && settings.unit != "W_M2" && settings.unit != "DUAM") {
    // The range follows the unit, like the value (fsh.md §4); the field units have none: their conversion to
    // dBm depends on the factor the device holds (fsh.md §3).
    level.ranges = {Range{.min = from_dbm(ref_level_range_min_dbm, settings.unit),
                          .max = from_dbm(ref_level_range_max_dbm, settings.unit), .step = 0}};
  }
  out.push_back(std::move(level));
  auto offset = real_parameter("ref_level.offset", "Level offset",
                               "a gain or loss in front of the input that the levels include.", "dB", "", true);
  offset.ranges = {Range{.min = -max_level_offset_db, .max = max_level_offset_db, .step = 0}};
  out.push_back(std::move(offset));
  auto display_range = real_parameter("display.range", "Display range", "the level span from the reference level down.", "dB",
                                      "spectrum.display_range", false);
  display_range.ranges = {Range{.min = 1, .max = max_display_range_db, .step = 0}};
  out.push_back(std::move(display_range));
  auto attenuation = real_parameter("attenuation", "Attenuation", "the input attenuation.", "dB", "spectrum.attenuation", true);
  attenuation.ranges = {Range{.min = 0, .max = max_attenuation_db, .step = attenuation_step_db}};
  out.push_back(std::move(attenuation));
  out.push_back(flag_parameter("attenuation.auto", "Attenuation auto", "the FSH picks the attenuation from the reference level.",
                               "", true, "attenuation"));
  out.push_back(flag_parameter("preamp", "Preamp", "the preamplifier at the input.", "spectrum.preamp", true));
  auto sweep_time = real_parameter("sweep_time", "Sweep time", "the time of one sweep.", "s", "spectrum.sweep_time", true);
  sweep_time.ranges = {Range{.min = 0, .max = 1000, .step = 0}};
  out.push_back(std::move(sweep_time));
  out.push_back(flag_parameter("sweep_time.auto", "Sweep time auto", "the FSH picks the sweep time.", "", true, "sweep_time"));
  out.push_back(flag_parameter("continuous", "Continuous", "measures while watched; off: only when armed.",
                               "spectrum.continuous", false));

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

  device::Stream spectrum;
  spectrum.id = "spectrum";
  spectrum.label = "Spectrum";
  spectrum.kind = StreamKind::trace;
  spectrum.channels = {Id{"trace[1]"}};
  schema.streams.push_back(std::move(spectrum));
  return schema;
}

} // namespace rfbench::plugins::fsh