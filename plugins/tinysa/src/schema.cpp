// The schema and the value table of the tinySA plugin: the parameters, the action and the stream the device reports,
// and the value of each id.

#include "tinysa_internal.hpp"

#include <span>
#include <string>
#include <utility>
#include <vector>

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

namespace {

// The Gaussian ENBW ratio the device filter is assumed to have; its shape is not documented.
constexpr double enbw_ratio = 1.065;
// The top of the firmware's gain ladder the lna2 and agc choices follow; it silently takes more.
constexpr int max_gain_step = 7;

} // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity): a flat id-to-value table, the branches are the schema's parameters; splitting it would only scatter the table
Value TinySaDevice::value_of(Id const &id) const {
  if(id == "mode") {
    return mode.has_value() ? Value{*mode} : Value{}; // no value until the plugin knows it: the device prints no mode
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
    return rbw_auto.has_value() ? Value{*rbw_auto} : Value{}; // no value until a write: the device does not report it
  }
  if(id == "attenuation") {
    return Value{attenuation_db};
  }
  if(id == "attenuation.auto") {
    return attenuation_auto.has_value() ? Value{*attenuation_auto} : Value{}; // no value until a write
  }
  if(id == "sweep_time") {
    return Value{sweep_time_s};
  }
  if(id == "measurement") {
    return measurement.has_value() ? Value{*measurement} : Value{}; // no value until a write
  }
  if(id == "measurement.channel_width") {
    return Value{channel_width_hz};
  }
  if(id.starts_with("measurement.")) {
    if(!measuring() || !channel_power_dbm.has_value()) {
      return Value{};
    }
    auto const [lower, main, upper] = *channel_power_dbm;
    if(id == "measurement.lower_power") {
      return Value{lower};
    }
    return Value{id == "measurement.channel_power" ? main : upper};
  }
  if(id == "ref_level") {
    return Value{ref_level_dbm};
  }
  if(id == "display.range") {
    return Value{scale_db_per_div * display_divisions};
  }
  if(id == "preamp") {
    return lna.has_value() ? Value{*lna} : Value{}; // no value until a write: the device does not report it
  }
  if(id == "spur_removal") {
    return spur_removal.has_value() ? Value{*spur_removal} : Value{}; // no value until a write
  }
  if(id == "ext_gain") {
    return ext_gain_db.has_value() ? Value{*ext_gain_db} : Value{}; // no value until the first read of the id or a write
  }
  if(id == "lna2") {
    return lna2.has_value() ? Value{*lna2} : Value{}; // no value until a write: the device does not report its state
  }
  if(id == "agc") {
    return agc.has_value() ? Value{*agc} : Value{}; // no value until a write
  }
  if(id == "avoid") {
    return avoid.has_value() ? Value{*avoid} : Value{}; // no value until a write
  }
  if(id == "ultra") {
    return ultra.has_value() ? Value{*ultra} : Value{}; // no value until a write
  }
  if(id == "trace[1].mode") {
    return calc_mode.has_value() ? Value{*calc_mode} : Value{}; // no value until the first read of the id or a write
  }
  if(id == "trigger.mode") {
    return trigger_mode.has_value() ? Value{*trigger_mode} : Value{}; // no value until a write: the device does not report it
  }
  if(id == "trigger.level") {
    return trigger_level_dbm.has_value() ? Value{*trigger_level_dbm} : Value{}; // no value until a write
  }
  if(id == "enbw_ratio") {
    return Value{enbw_ratio};
  }
  if(id == "max_input_level") {
    return Value{info().max_input_dbm};
  }
  if(id == "battery") {
    return Value{battery_v};
  }
  if(id == "status") {
    return Value{status};
  }
  if(id == "continuous") {
    return Value{continuous};
  }
  if(id.starts_with("generator.") || id == "calibration.output") {
    return value_of_generator(id);
  }
  return Value{};
}

// The value of a generator or calibration output id: the device reports no state, so the plugin answers what it wrote.
Value TinySaDevice::value_of_generator(Id const &id) const {
  if(id == "generator.frequency") {
    return generator_frequency_hz.has_value() ? Value{*generator_frequency_hz} : Value{};
  }
  if(id == "generator.level") {
    return generator_level_dbm.has_value() ? Value{*generator_level_dbm} : Value{};
  }
  if(id == "generator.output") {
    return Value{generator_output};
  }
  auto const known = [](auto const &copy) { return copy.has_value() ? Value{*copy} : Value{}; };
  if(id == "calibration.output") {
    return known(calibration_output);
  }
  if(id == "generator.modulation") {
    return known(modulation);
  }
  if(id == "generator.modulation.frequency") {
    return known(modulation_hz);
  }
  if(id == "generator.modulation.depth") {
    return known(modulation_depth);
  }
  if(id == "generator.modulation.deviation") {
    return known(modulation_deviation_hz);
  }
  if(id == "generator.level_change") {
    return known(level_change_db);
  }
  if(id == "generator.sweep.start") {
    return known(sweep_start_hz);
  }
  if(id == "generator.sweep.stop") {
    return known(sweep_stop_hz);
  }
  if(id == "generator.sweep.span" && sweep_start_hz.has_value() && sweep_stop_hz.has_value()) {
    return Value{*sweep_stop_hz - *sweep_start_hz};
  }
  if(id == "generator.sweep.time") {
    return Value{sweep_time_s}; // the one sweep time of the device, which it prints
  }
  return Value{};
}

Values TinySaDevice::provenance_now() const {
  Values out;
  for(Parameter const &parameter : current_schema.parameters) {
    if(parameter.shapes_data && parameter.access != Access::write) {
      out.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return out;
}

Schema TinySaDevice::build_schema() const {
  ModelInfo const model = info();
  Schema schema;
  schema.device_label = device_label;
  // The groups the untagged parameters name, so the web UI places them in their chips.
  schema.groups = {Group{.id = "sweep", .label = "Sweep", .parent = ""}, Group{.id = "amplitude", .label = "Amplitude", .parent = ""},
                   Group{.id = "setup", .label = "Setup", .parent = ""}, Group{.id = "generator", .label = "Generator", .parent = ""}};

  auto real = [&](Id id, std::string label, std::string description, std::string unit, std::string tag, bool shapes) {
    Parameter parameter;
    parameter.id = std::move(id);
    parameter.label = std::move(label);
    parameter.description = std::move(description);
    parameter.type = Type::real;
    parameter.unit = std::move(unit);
    parameter.tag = std::move(tag);
    parameter.shapes_data = shapes;
    return parameter;
  };

  Parameter mode; // the two modes exclude each other; a change changes the schema
  mode.id = "mode";
  mode.label = "Mode";
  mode.description = "the analyzer measures on the low input; the generator outputs on the low output.";
  mode.type = Type::choice;
  mode.shapes_data = true;
  mode.tag = "device.mode";
  mode.choices = {Choice{.id = "analyzer", .label = "Spectrum analyzer", .tag_value = ""},
                  Choice{.id = "generator", .label = "Signal generator", .tag_value = ""}};
  schema.parameters.push_back(std::move(mode));

  auto generator_frequency = real("generator.frequency", "Frequency", "the generator's output frequency.", "Hz", "generator.frequency", true);
  generator_frequency.ranges = {Range{.min = generator_min_hz, .max = model.generator_f_max_hz, .step = 0}};
  auto generator_level = real("generator.level", "Level", "the generator's output level.", "dBm", "generator.level", true);
  generator_level.ranges = {Range{.min = model.generator_level_min_dbm, .max = model.generator_level_max_dbm, .step = 0}};
  Parameter generator_output;
  generator_output.id = "generator.output";
  generator_output.label = "Output";
  generator_output.description = "the generator's RF output; the device prints no state, so the plugin answers what it wrote.";
  generator_output.type = Type::boolean;
  generator_output.shapes_data = true;
  generator_output.tag = "generator.output";
  schema.parameters.insert(schema.parameters.end(), {std::move(generator_frequency), std::move(generator_level), std::move(generator_output)});

  // The generator's further settings and the calibration output; they have no tag, so their group places them.
  auto generator_real = [&](Id id, std::string label, std::string description, std::string unit, Range range) {
    auto parameter = real(std::move(id), std::move(label), std::move(description), std::move(unit), "", true);
    parameter.ranges = {range};
    parameter.group = "generator";
    schema.parameters.push_back(std::move(parameter));
  };
  auto generator_choice = [&](Id id, std::string label, std::string description, std::string unit, std::span<std::string_view const> words) {
    Parameter parameter;
    parameter.id = std::move(id);
    parameter.label = std::move(label);
    parameter.description = std::move(description);
    parameter.type = Type::choice;
    parameter.unit = std::move(unit);
    parameter.shapes_data = true;
    parameter.group = "generator";
    for(std::string_view const word : words) {
      parameter.choices.push_back(Choice{.id = std::string{word}, .label = std::string{word}, .tag_value = ""});
    }
    schema.parameters.push_back(std::move(parameter));
  };
  bool const basic = this->model == Model::basic;
  generator_choice("generator.modulation", "Modulation", "the generator's modulation.", "",
                   basic ? std::span<std::string_view const>{basic_modulations} : std::span<std::string_view const>{ultra_modulations});
  generator_real("generator.modulation.frequency", "Modulation frequency", "the frequency of the modulating tone.", "Hz",
                 Range{.min = min_modulation_hz, .max = max_modulation_hz, .step = 1});
  schema.parameters.back().applies_when = AppliesWhen{
      .id = "generator.modulation", .values = basic ? std::vector<std::string>{"am", "nfm", "wfm"} : std::vector<std::string>{"am", "fm"}};
  if(!basic) {
    generator_real("generator.modulation.depth", "AM depth", "the depth of the amplitude modulation.", "%",
                   Range{.min = 0, .max = max_depth_percent, .step = 1});
    schema.parameters.back().applies_when = AppliesWhen{.id = "generator.modulation", .values = {"am"}};
    // ponytail: the 100 kHz bound is the plugin's own, to be replaced by the device's once measured
    generator_real("generator.modulation.deviation", "FM deviation", "the deviation of the frequency modulation.", "Hz",
                   Range{.min = min_deviation_hz, .max = max_deviation_hz, .step = 1});
    schema.parameters.back().applies_when = AppliesWhen{.id = "generator.modulation", .values = {"fm"}};
  }
  Range const output_range{.min = generator_min_hz, .max = model.generator_f_max_hz, .step = 0};
  generator_real("generator.sweep.start", "Sweep start", "the low edge of the generator's frequency sweep.", "Hz", output_range);
  generator_real("generator.sweep.stop", "Sweep stop", "the high edge of the generator's frequency sweep.", "Hz", output_range);
  generator_real("generator.sweep.span", "Sweep span", "the width of the generator's frequency sweep; 0 is one frequency.", "Hz",
                 Range{.min = 0, .max = model.generator_f_max_hz - generator_min_hz, .step = 0});
  generator_real("generator.sweep.time", "Sweep time", "the time of one generator sweep; the analyzer's sweep time too.", "s",
                 Range{.min = min_sweep_time_s, .max = max_sweep_time_s, .step = 0});
  generator_real("generator.level_change", "Level change", "the change of the level over the generator's sweep.", "dB",
                 Range{.min = -max_level_change_db, .max = max_level_change_db, .step = 0});
  generator_choice("calibration.output", "Calibration output",
                   "an RF output: the calibration signal at this frequency, or off; the device prints no state.", "MHz", calibration_outputs);

  Parameter measurement_choice;
  measurement_choice.id = "measurement";
  measurement_choice.label = "Device measurement";
  measurement_choice.description =
      "channel power measured by the device on its own sweep of three channels around the window's middle; switching it on "
      "changes the device's RBW, attenuation, sweep time and reference level, and off keeps them.";
  measurement_choice.type = Type::choice;
  measurement_choice.group = "setup";
  measurement_choice.shapes_data = true;
  measurement_choice.choices = {Choice{.id = "off", .label = "Off", .tag_value = ""},
                                Choice{.id = "channel_power", .label = "Channel power", .tag_value = ""}};
  schema.parameters.push_back(std::move(measurement_choice));
  auto width = real("measurement.channel_width", "Channel width", "the width of each of the three channels.", "Hz", "", false);
  width.ranges = {Range{.min = min_channel_width_hz, .max = model.f_max_hz / 3, .step = 0}};
  width.group = "setup";
  width.applies_when = AppliesWhen{.id = "measurement", .values = {"channel_power"}};
  schema.parameters.push_back(std::move(width));
  for(auto const &[id, label] : {std::pair{"measurement.lower_power", "Lower channel power"}, std::pair{"measurement.channel_power", "Channel power"},
                                 std::pair{"measurement.upper_power", "Upper channel power"}}) {
    auto power = real(id, label, "as the device measured it; a read waits for one sweep of the device.", "dBm", "", false);
    power.access = Access::read;
    power.group = "setup";
    power.applies_when = AppliesWhen{.id = "measurement", .values = {"channel_power"}};
    schema.parameters.push_back(std::move(power));
  }

  auto start = real("sweep.start", "Start", "the low edge of the sweep window.", "Hz", "spectrum.start", true);
  start.ranges = {Range{.min = model.f_min_hz, .max = model.f_max_hz, .step = 0}};
  auto stop = real("sweep.stop", "Stop", "the high edge of the sweep window.", "Hz", "spectrum.stop", true);
  stop.ranges = {Range{.min = model.f_min_hz, .max = model.f_max_hz, .step = 0}};
  auto center = real("sweep.center", "Center", "the middle of the window; a write moves start and stop.", "Hz", "spectrum.center", true);
  center.ranges = {Range{.min = model.f_min_hz, .max = model.f_max_hz, .step = 0}};
  auto span = real("sweep.span", "Span", "the width of the window; a write moves start and stop.", "Hz", "spectrum.span", true);
  span.ranges = {Range{.min = 0, .max = model.f_max_hz - model.f_min_hz, .step = 0}};
  schema.parameters.insert(schema.parameters.end(), {std::move(start), std::move(stop), std::move(center), std::move(span)});

  Parameter points;
  points.id = "sweep.points";
  points.label = "Points";
  points.description = "the points per scan; every scan sends it to the device.";
  points.type = Type::integer;
  points.ranges = {Range{.min = 2, .max = static_cast<double>(model.max_points), .step = 1}};
  points.shapes_data = true;
  points.tag = "spectrum.points";
  points.group = "sweep"; // the device keeps its sweep settings together, as its DISPLAY menu does
  schema.parameters.push_back(std::move(points));

  auto rbw = real("rbw", "RBW", "the resolution bandwidth; the device rounds other values to this ladder.", "Hz", "spectrum.rbw", true);
  for(double const khz : model.rbw_allowed_khz) {
    rbw.allowed.push_back(khz * 1e3);
  }
  Parameter rbw_auto;
  rbw_auto.id = "rbw.auto";
  rbw_auto.label = "RBW auto";
  rbw_auto.description = "the device picks the RBW from the span.";
  rbw_auto.type = Type::boolean;
  rbw_auto.shapes_data = true;
  rbw_auto.auto_of = "rbw";
  schema.parameters.push_back(std::move(rbw));
  schema.parameters.push_back(std::move(rbw_auto));

  auto attenuation = real("attenuation", "Attenuation", "the input attenuation.", "dB", "spectrum.attenuation", true);
  attenuation.ranges = {Range{.min = 0, .max = max_attenuation_db, .step = 1}};
  Parameter atten_auto;
  atten_auto.id = "attenuation.auto";
  atten_auto.label = "Attenuation auto";
  atten_auto.description = "the device picks the attenuation.";
  atten_auto.type = Type::boolean;
  atten_auto.shapes_data = true;
  atten_auto.auto_of = "attenuation";
  schema.parameters.push_back(std::move(attenuation));
  schema.parameters.push_back(std::move(atten_auto));

  auto sweep_time = real("sweep_time", "Sweep time", "the time of one sweep.", "s", "spectrum.sweep_time", true);
  sweep_time.ranges = {Range{.min = min_sweep_time_s, .max = max_sweep_time_s, .step = 0}};
  schema.parameters.push_back(std::move(sweep_time));

  Parameter preamp;
  preamp.id = "preamp";
  preamp.label = "Preamp";
  preamp.description = "the low-noise amplifier at the input; the device does not report its state.";
  preamp.type = Type::boolean;
  preamp.shapes_data = true;
  preamp.tag = "spectrum.preamp";
  schema.parameters.push_back(std::move(preamp));

  Parameter spur;
  spur.id = "spur_removal";
  spur.label = "Spur removal";
  spur.description = "spurious signals are removed off, on or by the device; the device does not report its state.";
  spur.type = Type::choice;
  spur.shapes_data = true;
  spur.group = "setup"; // the CONFIG menu's item
  spur.choices = {Choice{.id = "off", .label = "Off", .tag_value = ""}, Choice{.id = "on", .label = "On", .tag_value = ""},
                  Choice{.id = "auto", .label = "Auto", .tag_value = ""}};
  schema.parameters.push_back(std::move(spur));

  auto ref_level = real("ref_level", "Reference level", "the top of the display's level axis.", "dBm", "spectrum.ref_level", false);
  schema.parameters.push_back(std::move(ref_level));
  auto display_range = real("display.range", "Display range", "the level span from the reference level down.", "dB", "spectrum.display_range", false);
  display_range.ranges = {Range{.min = min_display_range_db, .max = max_display_range_db, .step = 0}};
  schema.parameters.push_back(std::move(display_range));

  Parameter trace_mode; // the device's `calc 1`: its display and sweep engine mode; the scanraw output is unaffected
  trace_mode.id = "trace[1].mode";
  trace_mode.label = "Trace mode";
  trace_mode.description = "the device's display and sweep engine mode; the scanraw output is unaffected.";
  trace_mode.type = Type::choice;
  trace_mode.shapes_data = true; // untagged: the mode is not applied to the scanned levels, so no reader may treat them as held
  trace_mode.choices = {
      Choice{.id = "off", .label = "Off", .tag_value = ""},         Choice{.id = "minh", .label = "Min hold", .tag_value = ""},
      Choice{.id = "maxh", .label = "Max hold", .tag_value = ""},   Choice{.id = "maxd", .label = "Max deviation", .tag_value = ""},
      Choice{.id = "aver4", .label = "Average 4", .tag_value = ""}, Choice{.id = "aver16", .label = "Average 16", .tag_value = ""},
      Choice{.id = "aver", .label = "Average", .tag_value = ""},    Choice{.id = "quasi", .label = "Quasi peak", .tag_value = ""},
      Choice{.id = "log", .label = "Log", .tag_value = ""},         Choice{.id = "lin", .label = "Lin", .tag_value = ""},
  };
  schema.parameters.push_back(std::move(trace_mode));

  auto enbw =
      real("enbw_ratio", "ENBW ratio", "equivalent noise bandwidth divided by RBW; the Gaussian 1.065 is assumed.", "", "spectrum.enbw_ratio", false);
  enbw.access = Access::read;
  enbw.allowed = {enbw_ratio};
  schema.parameters.push_back(std::move(enbw));

  auto max_input = real("max_input_level", "Max input level", "the maximum safe input level of the model, its data sheet's absolute maximum.", "dBm",
                        "device.max_input_level", false);
  max_input.access = Access::read;
  schema.parameters.push_back(std::move(max_input));

  auto battery = real("battery", "Battery", "the battery voltage.", "V", "", false);
  battery.access = Access::read;
  battery.group = "setup"; // a status line of the Setup chip
  schema.parameters.push_back(std::move(battery));

  Parameter status;
  status.id = "status";
  status.label = "Status";
  status.description = "the device's status line.";
  status.type = Type::text;
  status.access = Access::read;
  status.group = "setup";
  schema.parameters.push_back(std::move(status));

  Parameter continuous;
  continuous.id = "continuous";
  continuous.label = "Continuous";
  continuous.description = "scans run while watched; off: acquire scans only when armed.";
  continuous.type = Type::boolean;
  continuous.tag = "spectrum.continuous";
  schema.parameters.push_back(std::move(continuous));

  auto ext_gain = real("ext_gain", "External gain",
                       "the gain an external preamplifier or attenuator adds; the device applies it to the measured levels.", "dB", "", true);
  ext_gain.ranges = {Range{.min = min_ext_gain_db, .max = max_ext_gain_db, .step = 0}};
  ext_gain.group = "amplitude"; // the LEVEL menu's item
  schema.parameters.push_back(std::move(ext_gain));

  auto choice_parameter = [](Id id, std::string label, std::string description, std::vector<Choice> choices) {
    Parameter parameter;
    parameter.id = std::move(id);
    parameter.label = std::move(label);
    parameter.description = std::move(description);
    parameter.type = Type::choice;
    parameter.shapes_data = true;
    parameter.choices = std::move(choices);
    return parameter;
  };
  auto gain_ladder = [] { // the firmware's ladder for lna2 and agc; it silently takes more, the plugin offers the ladder
    std::vector<Choice> choices{Choice{.id = "auto", .label = "Auto", .tag_value = ""}};
    for(int step = 0; step <= max_gain_step; ++step) {
      choices.push_back(Choice{.id = std::to_string(step), .label = std::to_string(step), .tag_value = ""});
    }
    return choices;
  };
  auto on_off_auto = [] {
    return std::vector<Choice>{Choice{.id = "off", .label = "Off", .tag_value = ""}, Choice{.id = "on", .label = "On", .tag_value = ""},
                               Choice{.id = "auto", .label = "Auto", .tag_value = ""}};
  };
  auto lna2 = choice_parameter("lna2", "LNA2", "the second low-noise amplifier; the device does not report its state.", gain_ladder());
  lna2.group = "amplitude"; // the receiver gain steps of the LEVEL menu
  auto agc = choice_parameter("agc", "AGC", "the automatic gain control step; the device does not report its state.", gain_ladder());
  agc.group = "amplitude";
  auto avoid = choice_parameter("avoid", "Spur avoidance",
                                "the device avoids spurious signals, off, on or automatically; the device does not report its state.", on_off_auto());
  avoid.group = "setup"; // the CONFIG menu's items
  auto ultra = choice_parameter("ultra", "Ultra mode", "the Ultra's ultra mode, off, on or automatically; the device does not report its state.",
                                on_off_auto());
  ultra.group = "setup";
  schema.parameters.insert(schema.parameters.end(), {std::move(lna2), std::move(agc), std::move(avoid), std::move(ultra)});

  auto trigger_mode =
      choice_parameter("trigger.mode", "Trigger mode",
                       "how the sweep runs against the trigger: auto sweeps freely, normal holds every sweep until the trigger condition, "
                       "single waits for one; the zero-span scan waits, the span scan ignores it.",
                       {Choice{.id = "auto", .label = "Auto", .tag_value = "auto"}, Choice{.id = "normal", .label = "Normal", .tag_value = "normal"},
                        Choice{.id = "single", .label = "Single", .tag_value = "single"}});
  trigger_mode.tag = "spectrum.trigger"; // the shared trigger tag
  schema.parameters.push_back(std::move(trigger_mode));

  auto trigger_level = real("trigger.level", "Trigger level", "the threshold the zero-span trigger waits for.", "dBm", "spectrum.trigger", true);
  trigger_level.applies_when = AppliesWhen{.id = "trigger.mode", .values = {"normal", "single"}};
  schema.parameters.push_back(std::move(trigger_level)); // no range: the device takes any number

  Action single;
  single.id = "single_sweep";
  single.label = "Single sweep";
  single.description = "arms one scan; its frame arrives from acquire.";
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

// The readable ids in schema order; read({}) answers all of them.
std::vector<Id> readable_ids(Schema const &schema) {
  std::vector<Id> ids;
  for(Parameter const &parameter : schema.parameters) {
    if(parameter.access != Access::write) {
      ids.push_back(parameter.id);
    }
  }
  return ids;
}

Parameter const *find_parameter(Schema const &schema, Id const &id) {
  auto const entry = std::ranges::find(schema.parameters, id, &Parameter::id);
  return entry == schema.parameters.end() ? nullptr : &*entry;
}

} // namespace rfbench::plugins::tinysa
