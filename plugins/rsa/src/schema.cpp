// The schema and the values of the rsa plugin (doc/plugins/rsa.md §4): the parameters, the action and the stream the
// device shows, and the value of one id from the last read-back.

#include "rsa_internal.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <vector>

namespace rfbench::plugins::rsa {

using namespace rfbench::device;

Value RsaDevice::value_of(Id const &id) const { // NOLINT(readability-function-cognitive-complexity): a flat id-to-value table, the branches are the schema's parameters; splitting it would only scatter the table
  v::Spectrum_Settings const &settings = read_back.settings;
  if (id == "mode") {
    return Value{std::string{"analyzer"}};
  }
  if (id == "sweep.center") {
    return Value{read_back.center_hz};
  }
  if (id == "sweep.start") {
    return Value{settings.actualStartFreq};
  }
  if (id == "sweep.stop") {
    return Value{settings.actualStopFreq};
  }
  if (id == "sweep.span") {
    return Value{settings.actualStopFreq - settings.actualStartFreq};
  }
  if (id == "sweep.points") {
    return Value{static_cast<std::int64_t>(settings.traceLength)};
  }
  if (id == "rbw") {
    return Value{settings.actualRBW};
  }
  if (id == "vbw") {
    return Value{settings.vbw}; // not actualVBW: it reads 0 with the VBW on (rsa.md §3)
  }
  if (id == "vbw.enabled") {
    return Value{settings.enableVBW};
  }
  if (id == "unit.power") {
    return Value{name_of(units, settings.verticalUnit)};
  }
  if (id == "window") {
    return Value{name_of(windows, settings.window)};
  }
  if (id == "ref_level") {
    return Value{from_dbm(read_back.reference_dbm, settings.verticalUnit)};
  }
  if (id == "display.range") {
    return Value{display_range_db};
  }
  if (id == "attenuation.auto") {
    return Value{read_back.auto_attenuation};
  }
  if (id == "attenuation") {
    return Value{read_back.attenuation_db};
  }
  if (id == "preamp") {
    return Value{read_back.preamp};
  }
  if (id == "detector") {
    return Value{name_of(detectors, read_back.trace_detector[0])};
  }
  for (std::size_t const slot : {1U, 2U}) {
    std::string const prefix = "trace[" + std::to_string(slot + 1) + "].";
    if (id == prefix + "enabled") {
      return Value{read_back.trace_enabled[slot]};
    }
    if (id == prefix + "detector") {
      return Value{name_of(detectors, read_back.trace_detector[slot])};
    }
  }
  if (id == "trigger.mode") {
    return Value{name_of(trigger_modes, read_back.trigger_mode)};
  }
  if (id == "trigger.source") {
    return Value{name_of(trigger_sources, read_back.trigger_source)};
  }
  if (id == "trigger.slope") {
    return Value{name_of(trigger_transitions, read_back.trigger_transition)};
  }
  if (id == "trigger.level") {
    return Value{read_back.trigger_level_dbm};
  }
  if (id == "trigger.position") {
    return Value{read_back.trigger_position_percent};
  }
  if (id == "generator.output") {
    return Value{read_back.generator_on};
  }
  if (id == "generator.level") {
    // The library cannot report the level while the output is off; the plugin's copy stands in (§4).
    if (generator_level_copy.has_value()) {
      return Value{generator_level_copy.value()};
    }
    return Value{};
  }
  if (id == "generator.frequency") {
    return Value{read_back.center_hz}; // the generator follows the center; the API has no generator frequency (§4)
  }
  if (id == "continuous") {
    return Value{continuous};
  }
  if (id == "info.model") {
    return Value{std::string{text_of(info.nomenclature)}};
  }
  if (id == "info.serial") {
    return Value{std::string{text_of(info.serialNum)}};
  }
  if (id == "info.firmware") {
    return Value{std::string{text_of(info.fwVersion)}};
  }
  if (id == "info.fpga") {
    return Value{std::string{text_of(info.fpgaVersion)}};
  }
  if (id == "info.hardware") {
    return Value{std::string{text_of(info.hwVersion)}};
  }
  if (id == "info.api_version") {
    return Value{std::string{text_of(info.apiVersion)}};
  }
  if (id == "status.over_temperature") {
    return Value{read_back.over_temperature};
  }
  if (id == "status.warmed_up") {
    return Value{read_back.warmed_up};
  }
  if (id == "status.alignment_needed") {
    return Value{read_back.alignment_needed};
  }
  if (id == "gnss.antenna_power") {
    return Value{read_back.gnss_power};
  }
  return Value{};
}

Values RsaDevice::snapshot() const {
  Values out;
  for (Parameter const &parameter : built_schema.parameters) {
    out.emplace_back(parameter.id, value_of(parameter.id));
  }
  return out;
}

Values RsaDevice::provenance_now() const {
  Values out;
  for (Parameter const &parameter : built_schema.parameters) {
    if (parameter.shapes_data) {
      out.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return out;
}

Schema RsaDevice::build_schema() const {
  Schema schema;
  schema.device_label = "Tektronix " + std::string{text_of(info.nomenclature)} + " " + serial + " (firmware " +
                        std::string{text_of(info.fwVersion)} + ")";
  double const max_span = limits.maxSpan;
  double const edge_low = std::max(0.0, min_center_hz - (max_span / 2));
  double const edge_high = max_center_hz + (max_span / 2);

  auto make = [](Id id, std::string label, std::string description, Type type, Access access, std::string unit, bool shapes,
                 std::string tag) {
    Parameter parameter;
    parameter.id = std::move(id);
    parameter.label = std::move(label);
    parameter.description = std::move(description);
    parameter.type = type;
    parameter.access = access;
    parameter.unit = std::move(unit);
    parameter.shapes_data = shapes;
    parameter.tag = std::move(tag);
    return parameter;
  };
  auto &list = schema.parameters;

  auto mode = make("mode", "Mode", "the analyzer measures spectrum; IQ and DPX are not offered yet.", Type::choice, Access::read, "", true,
                   "device.mode");
  mode.choices = {Choice{.id = "analyzer", .label = "Spectrum analyzer", .tag_value = ""}};
  list.push_back(std::move(mode));

  auto center = make("sweep.center", "Center", "the middle of the sweep window.", Type::real, Access::read_write, "Hz", true, "spectrum.center");
  center.ranges = {Range{.min = min_center_hz, .max = max_center_hz, .step = 0}};
  list.push_back(std::move(center));
  auto start = make("sweep.start", "Start", "the low edge of the sweep window; a write sets center and span.", Type::real,
                    Access::read_write, "Hz", true, "spectrum.start");
  start.ranges = {Range{.min = edge_low, .max = edge_high, .step = 0}};
  list.push_back(std::move(start));
  auto stop = make("sweep.stop", "Stop", "the high edge of the sweep window; a write sets center and span.", Type::real,
                   Access::read_write, "Hz", true, "spectrum.stop");
  stop.ranges = {Range{.min = edge_low, .max = edge_high, .step = 0}};
  list.push_back(std::move(stop));
  auto span = make("sweep.span", "Span", "the width of the sweep window.", Type::real, Access::read_write, "Hz", true, "spectrum.span");
  span.ranges = {Range{.min = limits.minSpan, .max = limits.maxSpan, .step = 0}};
  list.push_back(std::move(span));
  auto points = make("sweep.points", "Points", "points per trace; the library accepts odd counts only.", Type::integer, Access::read_write,
                     "", true, "spectrum.points");
  points.ranges = {Range{.min = static_cast<double>(limits.minTraceLength), .max = static_cast<double>(limits.maxTraceLength), .step = 0}};
  list.push_back(std::move(points));
  auto rbw = make("rbw", "RBW", "the resolution bandwidth of the window set below; the library rounds it.", Type::real, Access::read_write,
                  "Hz", true, "spectrum.rbw");
  rbw.ranges = {Range{.min = limits.minRBW, .max = limits.maxRBW, .step = 0}};
  rbw.log_scale = true;
  list.push_back(std::move(rbw));
  auto window = make("window", "Window", "the FFT window; the RBW is that of this window.", Type::choice, Access::read_write, "", true, "");
  for (Named const &named : windows) {
    window.choices.push_back(Choice{.id = named.id, .label = named.label, .tag_value = ""});
  }
  list.push_back(std::move(window));
  auto vbw = make("vbw", "VBW", "the video bandwidth; it applies while vbw.enabled is on (the library has no automatic VBW).", Type::real,
                  Access::read_write, "Hz", true, "spectrum.vbw");
  vbw.ranges = {Range{.min = limits.minVBW, .max = limits.maxVBW, .step = 0}};
  vbw.log_scale = true;
  list.push_back(std::move(vbw));
  list.push_back(make("vbw.enabled", "VBW enabled", "applies the video bandwidth to the trace.", Type::boolean, Access::read_write, "", true, ""));
  auto unit = make("unit.power", "Unit", "the unit of the level axis; the reference level and the frames follow it.", Type::choice,
                   Access::read_write, "", true, "spectrum.level_unit");
  for (Named const &named : units) {
    unit.choices.push_back(Choice{.id = named.id, .label = named.label, .tag_value = named.tag_value});
  }
  list.push_back(std::move(unit));
  auto const level_unit = read_back.settings.verticalUnit;
  auto reference = make("ref_level", "Reference level", "the top of the input range; alone it barely moves the noise floor.", Type::real,
                        Access::read_write, name_of(units, level_unit), true, "spectrum.ref_level");
  reference.ranges = {Range{.min = from_dbm(min_ref_level_dbm, level_unit), .max = from_dbm(max_ref_level_dbm, level_unit), .step = 0}};
  list.push_back(std::move(reference));
  auto display_range = make("display.range", "Display range", "the level span from the reference level down.", Type::real,
                            Access::read_write, "dB", false, "spectrum.display_range");
  display_range.ranges = {Range{.min = min_display_range_db, .max = max_display_range_db, .step = 0}};
  list.push_back(std::move(display_range));
  list.push_back(make("attenuation.auto", "Auto attenuation", "the library picks the input attenuator from the reference level.",
                      Type::boolean, Access::read_write, "", true, ""));
  list.back().auto_of = "attenuation";
  auto attenuation = make("attenuation", "Attenuation", "the input attenuator in whole dB; it changes the noise floor by 1 to 2 dB.", Type::real,
                          Access::read_write, "dB", true, "spectrum.attenuation");
  attenuation.ranges = {Range{.min = 0, .max = max_attenuation_db, .step = 1}};
  list.push_back(std::move(attenuation));
  list.push_back(make("preamp", "Preamp", "the RF preamplifier; it lowers the noise floor by about 20 dB (not below a reference level of -50 dBm).",
                      Type::boolean, Access::read_write, "", true, "spectrum.preamp"));
  auto detector = make("detector", "Detector", "what trace 1 holds per point.", Type::choice, Access::read_write, "", true,
                       "spectrum.detector");
  for (Named const &named : detectors) {
    detector.choices.push_back(Choice{.id = named.id, .label = named.label, .tag_value = named.id});
  }
  list.push_back(std::move(detector));
  for (int const trace : {2, 3}) {
    std::string const prefix = "trace[" + std::to_string(trace) + "].";
    list.push_back(make(prefix + "enabled", "Trace " + std::to_string(trace), "adds this trace to the spectrum stream.", Type::boolean,
                        Access::read_write, "", true, ""));
    auto trace_detector = make(prefix + "detector", "Trace " + std::to_string(trace) + " detector",
                               "what trace " + std::to_string(trace) + " holds per point.", Type::choice, Access::read_write, "", true, "");
    for (Named const &named : detectors) {
      trace_detector.choices.push_back(Choice{.id = named.id, .label = named.label, .tag_value = named.id});
    }
    list.push_back(std::move(trace_detector));
  }
  // The trigger of Q7h (rsa.md §4), the shared ids of device model §5 Trigger; unverified on the bench.
  auto trigger_mode = make("trigger.mode", "Trigger mode", "free-running acquisition or one that waits for its trigger.", Type::choice,
                           Access::read_write, "", true, "spectrum.trigger");
  auto trigger_source = make("trigger.source", "Trigger source", "what the trigger waits for: the external input, the IF power level or a scheduled time.",
                             Type::choice, Access::read_write, "", true, "spectrum.trigger");
  auto trigger_slope = make("trigger.slope", "Trigger slope", "the edge the external trigger trips on.", Type::choice, Access::read_write,
                            "", true, "spectrum.trigger");
  auto add_choices = [](Parameter &parameter, auto const &table) {
    for (Named const &named : table) {
      parameter.choices.push_back(Choice{.id = named.id, .label = named.label, .tag_value = named.tag_value});
    }
  };
  add_choices(trigger_mode, trigger_modes);
  add_choices(trigger_source, trigger_sources);
  add_choices(trigger_slope, trigger_transitions);
  list.push_back(std::move(trigger_mode));
  list.push_back(std::move(trigger_source));
  list.push_back(std::move(trigger_slope));
  auto trigger_level = make("trigger.level", "Trigger level", "the IF power the video trigger trips at; the library reports no range.",
                            Type::real, Access::read_write, "dBm", true, "spectrum.trigger");
  list.push_back(std::move(trigger_level));
  auto trigger_position = make("trigger.position", "Trigger position", "where in the acquired record the trigger point sits, in percent.",
                               Type::real, Access::read_write, "%", true, "spectrum.trigger");
  trigger_position.ranges = {Range{.min = 0, .max = 100, .step = 0}}; // the plugin's range (rsa.md §4)
  list.push_back(std::move(trigger_position));
  if (generator_installed) {
    list.push_back(make("generator.output", "Output", "the tracking generator output.", Type::boolean, Access::read_write, "",
                        true, "generator.output"));
    list.push_back(make("generator.level", "Level", "the output level; the library clamps levels below -43 dBm.",
                        Type::real, Access::read_write, "dBm", true, "generator.level"));
    list.push_back(make("generator.frequency", "Frequency", "the generator carrier; it follows the center frequency.", Type::real, Access::read,
                        "Hz", true, "generator.frequency"));
  }
  list.push_back(make("continuous", "Continuous", "false: the analyzer acquires only after a single sweep is armed.", Type::boolean,
                      Access::read_write, "", false, "spectrum.continuous"));
  for (auto const &[id, label] : std::array<std::pair<char const *, char const *>, 6>{{{"info.model", "Model"},
                                                                                       {"info.serial", "Serial number"},
                                                                                       {"info.firmware", "Firmware"},
                                                                                       {"info.fpga", "FPGA"},
                                                                                       {"info.hardware", "Hardware"},
                                                                                       {"info.api_version", "API version"}}}) {
    list.push_back(make(id, label, std::string{"the "} + label + " the analyzer reports at open.", Type::text, Access::read, "", false, ""));
  }
  list.push_back(make("status.over_temperature", "Over temperature", "the analyzer reports it is too hot; the library gives no degrees.",
                      Type::boolean, Access::read, "", false, ""));
  list.push_back(make("status.warmed_up", "Warmed up", "the analyzer has reached its operating temperature.", Type::boolean, Access::read, "", false, ""));
  list.push_back(make("status.alignment_needed", "Alignment needed", "the library asks for an alignment (always true after the preset).",
                      Type::boolean, Access::read, "", false, ""));
  if (gnss_installed) {
    list.push_back(make("gnss.antenna_power", "GNSS antenna power", "the bias voltage at the GNSS antenna input; it is never switched on.",
                        Type::boolean, Access::read, "", false, ""));
  }

  Action single;
  single.id = "single_sweep";
  single.label = "Single sweep";
  single.description = "arms one acquisition; with continuous on it does nothing.";
  single.cancellable = true;
  single.tag = "spectrum.single_sweep";
  schema.actions.push_back(std::move(single));

  Stream spectrum;
  spectrum.id = "spectrum";
  spectrum.label = "Spectrum";
  spectrum.kind = StreamKind::trace;
  spectrum.channels = {"trace[1]"};
  if (read_back.trace_enabled[1]) {
    spectrum.channels.emplace_back("trace[2]");
  }
  if (read_back.trace_enabled[2]) {
    spectrum.channels.emplace_back("trace[3]");
  }
  schema.streams.push_back(std::move(spectrum));
  return schema;
}

} // namespace rfbench::plugins::rsa
