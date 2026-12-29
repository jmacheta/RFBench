#include "tinysa_internal.hpp"

#include <array>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;

namespace {

// Assumed Gaussian: the filter's shape is not documented.
constexpr double enbw_ratio = 1.065;
// The top of the firmware's gain ladder; it silently takes more.
constexpr int max_gain_step = 7;

// What a preset sets.
constexpr double start_generator_hz = 10e6;
constexpr double start_ref_level_dbm = -10;
constexpr double start_range_db = 100;

// The words the firmware takes; the calibration output's are frequencies in MHz.
constexpr std::array<std::string_view, 3> ultra_modulations = {"off", "am", "fm"};
constexpr std::array<std::string_view, 4> basic_modulations = {"off", "am", "nfm", "wfm"};
constexpr std::array<std::string_view, 8> calibration_outputs = {"off", "30", "15", "10", "4", "3", "2", "1"};

Parameter choice(std::string_view id, std::string_view label, std::string description, std::vector<Choice> choices, std::string group = {},
                 std::string tag = {}) {
  Parameter parameter = described(param(id, label, Type::choice, "", std::move(tag), true), std::move(description));
  parameter.choices = std::move(choices);
  parameter.group = std::move(group);
  return parameter;
}

std::vector<Choice> words(std::span<std::string_view const> ids) {
  std::vector<Choice> choices;
  for(std::string_view const id : ids) {
    choices.push_back(Choice{.id = std::string{id}, .label = std::string{id}, .tag_value = ""});
  }
  return choices;
}

Parameter real(std::string_view id, std::string_view label, std::string description, std::string unit, std::string tag, bool shapes) {
  return described(param(id, label, Type::real, std::move(unit), std::move(tag), shapes), std::move(description));
}

Parameter ranged(Parameter parameter, double min, double max, double step = 0) {
  parameter.ranges = {Range{.min = min, .max = max, .step = step}};
  return parameter;
}

Parameter grouped(Parameter parameter, std::string group) {
  parameter.group = std::move(group);
  return parameter;
}

} // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity): a flat id-to-value table, the branches are the schema's parameters; splitting it would only scatter the table
Value TinySaDevice::value_of(Id const &id) const {
  auto const known = [](auto const &copy) { return copy.has_value() ? Value{*copy} : Value{}; };
  if(id == "mode") {
    return known(mode);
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
    return known(rbw_auto);
  }
  if(id == "attenuation") {
    return Value{attenuation_db};
  }
  if(id == "attenuation.auto") {
    return known(attenuation_auto);
  }
  if(id == "sweep_time") {
    return Value{sweep_time_s};
  }
  if(id == "measurement") {
    return known(measurement);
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
    return known(lna);
  }
  if(id == "spur_removal") {
    return known(spur_removal);
  }
  if(id == "ext_gain") {
    return known(ext_gain_db);
  }
  if(id == "lna2") {
    return known(lna2);
  }
  if(id == "agc") {
    return known(agc);
  }
  if(id == "repeat") {
    return known(repeat);
  }
  if(id == "direct") {
    return known(direct);
  }
  if(id == "direct.start") {
    return known(direct_start_hz);
  }
  if(id == "direct.stop") {
    return known(direct_stop_hz);
  }
  if(id == "avoid") {
    return known(avoid);
  }
  if(id == "ultra") {
    return known(ultra);
  }
  if(id == "trace[1].mode") {
    return known(calc_mode);
  }
  if(id == "trigger.mode") {
    return known(trigger_mode);
  }
  if(id == "trigger.level") {
    return known(trigger_level_dbm);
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
  // The device reports no state, so the plugin answers what it wrote.
  if(id == "generator.frequency") {
    return known(generator_frequency_hz);
  }
  if(id == "generator.level") {
    return known(generator_level_dbm);
  }
  if(id == "generator.output") {
    return Value{generator_output};
  }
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
  if(id == "generator.modulation.period") {
    return known(burst_period_s);
  }
  if(id == "generator.modulation.on_time") {
    return known(burst_on_time_s);
  }
  if(id == "generator.modulation.count") {
    return known(burst_count);
  }
  if(id == "generator.modulation.ctcss") {
    return known(ctcss);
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
    return Value{sweep_time_s}; // the one sweep time of the device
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

void TinySaDevice::add_generator_settings(Schema &schema) const {
  ModelInfo const table = info();
  auto const add = [&](Parameter parameter) { schema.parameters.push_back(std::move(parameter)); };
  auto const further = [&](Id const &id, std::string_view label, std::string description, std::string unit, double min, double max, double step) {
    add(grouped(ranged(real(id, label, std::move(description), std::move(unit), "", true), min, max, step), "generator"));
  };
  add(ranged(real("generator.frequency", "Frequency", "the generator's output frequency.", "Hz", "generator.frequency", true), generator_min_hz,
             table.generator_f_max_hz));
  add(ranged(real("generator.level", "Level", "the generator's output level.", "dBm", "generator.level", true), table.generator_level_min_dbm,
             table.generator_level_max_dbm));
  add(described(param("generator.output", "Output", Type::boolean, "", "generator.output", true),
                "the generator's RF output; the device prints no state, so the plugin answers what it wrote."));
  bool const basic = model == Model::basic;
  std::vector<Choice> modulations =
      words(basic ? std::span<std::string_view const>{basic_modulations} : std::span<std::string_view const>{ultra_modulations});
  if(takes_burst) {
    modulations.push_back(Choice{.id = "burst", .label = "burst", .tag_value = ""});
  }
  add(choice("generator.modulation", "Modulation", "the generator's modulation.", std::move(modulations), "generator"));
  further("generator.modulation.frequency", "Modulation frequency", "the frequency of the modulating tone.", "Hz", min_modulation_hz,
          max_modulation_hz, 1);
  schema.parameters.back().applies_when = AppliesWhen{
      .id = "generator.modulation", .values = basic ? std::vector<std::string>{"am", "nfm", "wfm"} : std::vector<std::string>{"am", "fm"}};
  if(!basic) {
    further("generator.modulation.depth", "AM depth", "the depth of the amplitude modulation.", "%", 0, max_depth_percent, 1);
    schema.parameters.back().applies_when = AppliesWhen{.id = "generator.modulation", .values = {"am"}};
    // ponytail: the 100 kHz bound is the plugin's own, to be replaced by the device's once measured
    further("generator.modulation.deviation", "FM deviation", "the deviation of the frequency modulation.", "Hz", min_deviation_hz, max_deviation_hz,
            1);
    schema.parameters.back().applies_when = AppliesWhen{.id = "generator.modulation", .values = {"fm"}};
  }
  add_burst_settings(schema);
  double const top = table.generator_f_max_hz;
  further("generator.sweep.start", "Sweep start", "the low edge of the generator's frequency sweep.", "Hz", generator_min_hz, top, 0);
  further("generator.sweep.stop", "Sweep stop", "the high edge of the generator's frequency sweep.", "Hz", generator_min_hz, top, 0);
  further("generator.sweep.span", "Sweep span", "the width of the generator's frequency sweep; 0 is one frequency.", "Hz", 0, top - generator_min_hz,
          0);
  further("generator.sweep.time", "Sweep time", "the time of one generator sweep; the analyzer's sweep time too.", "s", min_sweep_time_s,
          max_sweep_time_s, 0);
  further("generator.level_change", "Level change", "the change of the level over the generator's sweep.", "dB", -max_level_change_db,
          max_level_change_db, 0);
}

void TinySaDevice::add_burst_settings(Schema &schema) const {
  auto const add = [&](Parameter parameter, char const *applies) {
    parameter.group = "generator";
    parameter.applies_when = AppliesWhen{.id = "generator.modulation", .values = {applies}};
    schema.parameters.push_back(std::move(parameter));
  };
  if(takes_ctcss) {
    add(described(param("generator.modulation.ctcss", "CTCSS + 1 kHz", Type::boolean, "", "", true),
                  "below a modulation frequency of 255 Hz, sends that tone at 15 % of the deviation with a harmonic near 1 kHz added: the CTCSS test "
                  "signal."),
        "fm");
  }
  if(!takes_burst) {
    return;
  }
  add(ranged(real("generator.modulation.period", "Burst period", "the time from one burst to the next.", "s", "", true), min_burst_period_s,
             max_burst_period_s),
      "burst");
  add(ranged(real("generator.modulation.on_time", "Burst on time", "the time the carrier is on in every period; shorter than the period.", "s", "",
                  true),
             min_burst_on_time_s, max_burst_period_s - min_burst_on_time_s),
      "burst");
  add(ranged(described(param("generator.modulation.count", "Burst count", Type::integer, "", "", true),
                       "0: bursts without end; else this many for every trigger."),
             0, max_burst_count, 1),
      "burst");
  if(modulation == "burst") {
    Action trigger;
    trigger.id = "generator.burst_trigger";
    trigger.label = "Trigger burst";
    trigger.description = "starts the counted bursts.";
    trigger.group = "generator";
    schema.actions.push_back(std::move(trigger));
  }
}

void TinySaDevice::add_calibration_output(Schema &schema) {
  Parameter output =
      choice("calibration.output", "Calibration output",
             "an RF output: the calibration signal at this frequency, or off; the device prints no state.", words(calibration_outputs), "generator");
  output.unit = "MHz";
  schema.parameters.push_back(std::move(output));
}

void TinySaDevice::add_analyzer_settings(Schema &schema) const {
  ModelInfo const table = info();
  auto const add = [&](Parameter parameter) { schema.parameters.push_back(std::move(parameter)); };

  add(choice("measurement", "Device measurement",
             "channel power measured by the device on its own sweep of three channels around the window's middle; switching it on "
             "changes the device's RBW, attenuation, sweep time and reference level, and off keeps them.",
             {Choice{.id = "off", .label = "Off", .tag_value = ""}, Choice{.id = "channel_power", .label = "Channel power", .tag_value = ""}},
             "setup"));
  add(grouped(ranged(real("measurement.channel_width", "Channel width", "the width of each of the three channels.", "Hz", "", false),
                     min_channel_width_hz, table.f_max_hz / 3),
              "setup"));
  schema.parameters.back().applies_when = AppliesWhen{.id = "measurement", .values = {"channel_power"}};
  for(auto const &[id, label] : {std::pair{"measurement.lower_power", "Lower channel power"}, std::pair{"measurement.channel_power", "Channel power"},
                                 std::pair{"measurement.upper_power", "Upper channel power"}}) {
    add(grouped(read_only(param(id, label, Type::real, "dBm"), "as the device measured it; a read waits for one sweep of the device."), "setup"));
    schema.parameters.back().applies_when = AppliesWhen{.id = "measurement", .values = {"channel_power"}};
  }

  double const low = table.f_min_hz;
  double const high = table.f_max_hz;
  add(ranged(real("sweep.start", "Start", "the low edge of the sweep window.", "Hz", "spectrum.start", true), low, high));
  add(ranged(real("sweep.stop", "Stop", "the high edge of the sweep window.", "Hz", "spectrum.stop", true), low, high));
  add(ranged(real("sweep.center", "Center", "the middle of the window; a write moves start and stop.", "Hz", "spectrum.center", true), low, high));
  add(ranged(real("sweep.span", "Span", "the width of the window; a write moves start and stop.", "Hz", "spectrum.span", true), 0, high - low));
  add(grouped(ranged(described(param("sweep.points", "Points", Type::integer, "", "spectrum.points", true),
                               "the points per scan; every scan sends it to the device."),
                     2, static_cast<double>(table.max_points), 1),
              "sweep")); // as in the device's DISPLAY menu

  Parameter rbw = real("rbw", "RBW", "the resolution bandwidth; the device rounds other values to this ladder.", "Hz", "spectrum.rbw", true);
  for(double const khz : table.rbw_allowed_khz) {
    rbw.allowed.push_back(khz * 1e3);
  }
  add(std::move(rbw));
  Parameter rbw_auto_parameter = described(param("rbw.auto", "RBW auto", Type::boolean, "", "", true), "the device picks the RBW from the span.");
  rbw_auto_parameter.auto_of = "rbw";
  add(std::move(rbw_auto_parameter));

  add(ranged(real("attenuation", "Attenuation", "the input attenuation.", "dB", "spectrum.attenuation", true), 0, max_attenuation_db, 1));
  Parameter attenuation_auto_parameter =
      described(param("attenuation.auto", "Attenuation auto", Type::boolean, "", "", true), "the device picks the attenuation.");
  attenuation_auto_parameter.auto_of = "attenuation";
  add(std::move(attenuation_auto_parameter));

  add(ranged(real("sweep_time", "Sweep time", "the time of one sweep.", "s", "spectrum.sweep_time", true), min_sweep_time_s, max_sweep_time_s));
  add(described(param("preamp", "Preamp", Type::boolean, "", "spectrum.preamp", true),
                "the low-noise amplifier at the input; the device does not report its state."));
  add(choice("spur_removal", "Spur removal", "spurious signals are removed off, on or by the device; the device does not report its state.",
             {Choice{.id = "off", .label = "Off", .tag_value = ""}, Choice{.id = "on", .label = "On", .tag_value = ""},
              Choice{.id = "auto", .label = "Auto", .tag_value = ""}},
             "setup")); // as in the CONFIG menu

  add(real("ref_level", "Reference level", "the top of the display's level axis.", "dBm", "spectrum.ref_level", false));
  add(ranged(real("display.range", "Display range", "the level span from the reference level down.", "dB", "spectrum.display_range", false),
             min_display_range_db, max_display_range_db));

  // `calc 1`. Untagged: the mode is not applied to the scanned levels.
  add(choice("trace[1].mode", "Trace mode", "the device's display and sweep engine mode; the scanraw output is unaffected.",
             {Choice{.id = "off", .label = "Clear/write", .tag_value = ""}, Choice{.id = "minh", .label = "Min hold", .tag_value = ""},
              Choice{.id = "maxh", .label = "Max hold", .tag_value = ""}, Choice{.id = "maxd", .label = "Max deviation", .tag_value = ""},
              Choice{.id = "aver4", .label = "Average 4", .tag_value = ""}, Choice{.id = "aver16", .label = "Average 16", .tag_value = ""},
              Choice{.id = "aver", .label = "Average", .tag_value = ""}, Choice{.id = "quasi", .label = "Quasi peak", .tag_value = ""},
              Choice{.id = "log", .label = "Log", .tag_value = ""}, Choice{.id = "lin", .label = "Lin", .tag_value = ""}}));

  Parameter enbw = read_only(param("enbw_ratio", "ENBW ratio", Type::real, "", "spectrum.enbw_ratio"),
                             "equivalent noise bandwidth divided by RBW; the Gaussian 1.065 is assumed.");
  enbw.allowed = {enbw_ratio};
  enbw.shapes_data = true; // the noise density needs it beside the RBW
  add(std::move(enbw));
}

Schema TinySaDevice::build_schema() const {
  bool const generator = in_generator_mode(); // a mode not yet known reads as the analyzer: the first scan sets it
  Schema schema;
  schema.device_label = device_label;
  auto const add = [&](Parameter parameter) { schema.parameters.push_back(std::move(parameter)); };
  if(!generator) {
    schema.groups = {Group{.id = "sweep", .label = "Sweep", .parent = ""}, Group{.id = "amplitude", .label = "Amplitude", .parent = ""}};
  }
  schema.groups.push_back(Group{.id = "setup", .label = "Setup", .parent = ""});
  schema.groups.push_back(Group{.id = "generator", .label = "Generator", .parent = ""});

  add(choice("mode", "Mode", "the analyzer measures on the low input; the generator outputs on the low output.",
             {Choice{.id = "analyzer", .label = "Spectrum analyzer", .tag_value = ""},
              Choice{.id = "generator", .label = "Signal generator", .tag_value = ""}},
             "", "device.mode"));
  if(generator) {
    add_generator_settings(schema);
  }
  add_calibration_output(schema);
  if(!generator) {
    add_analyzer_settings(schema);
  }

  Action capture;
  capture.id = "screen.capture";
  capture.label = "Screenshot";
  capture.description = "the device's screen as a PNG file.";
  capture.group = "setup";
  capture.results = {param("screen.png", "Screen", Type::bytes, "")};

  if(!generator) {
    add(read_only(param("max_input_level", "Max input level", Type::real, "dBm", "device.max_input_level"),
                  "the maximum safe input level of the model, its data sheet's absolute maximum."));
  }
  add(grouped(read_only(param("battery", "Battery", Type::real, "V"), "the battery voltage."), "setup"));
  add(grouped(read_only(param("status", "Status", Type::text), "the device's status line."), "setup"));
  if(generator) {
    schema.actions.push_back(std::move(capture));
    set_defaults(schema.parameters, {{"generator.output", Value{false}},
                                     {"generator.frequency", Value{start_generator_hz}},
                                     {"generator.level", Value{info().generator_level_min_dbm}},
                                     {"generator.modulation", Value{std::string{"off"}}},
                                     {"generator.sweep.span", Value{0.0}},
                                     {"generator.level_change", Value{0.0}},
                                     {"calibration.output", Value{std::string{"off"}}}});
    return schema; // the generator has no sweep and no stream
  }

  add(described(param("continuous", "Continuous", Type::boolean, "", "spectrum.continuous"),
                "scans run while watched; off: acquire scans only when armed."));
  add(grouped(ranged(real("ext_gain", "External gain",
                          "the gain an external preamplifier or attenuator adds; the device applies it to the measured levels.", "dB", "", true),
                     min_ext_gain_db, max_ext_gain_db),
              "amplitude")); // as in the LEVEL menu
  std::vector<Choice> gain_ladder{Choice{.id = "auto", .label = "Auto", .tag_value = ""}};
  for(int step = 0; step <= max_gain_step; ++step) {
    gain_ladder.push_back(Choice{.id = std::to_string(step), .label = std::to_string(step), .tag_value = ""});
  }
  std::vector<Choice> const on_off_auto{Choice{.id = "off", .label = "Off", .tag_value = ""}, Choice{.id = "on", .label = "On", .tag_value = ""},
                                        Choice{.id = "auto", .label = "Auto", .tag_value = ""}};
  // The receiver gain steps of the LEVEL menu, then the CONFIG menu's items.
  add(choice("lna2", "LNA2", "the second low-noise amplifier; the device does not report its state.", gain_ladder, "amplitude"));
  add(choice("agc", "AGC", "the automatic gain control step; the device does not report its state.", gain_ladder, "amplitude"));
  add(choice("avoid", "Spur avoidance", "the device avoids spurious signals, off, on or automatically; the device does not report its state.",
             on_off_auto, "setup"));
  add(choice("ultra", "Ultra mode", "the Ultra's ultra mode, off, on or automatically; the device does not report its state.", on_off_auto, "setup"));
  add(grouped(ranged(described(param("repeat", "Samples per point", Type::integer, "", "", true),
                               "the samples the device averages for every point; the sweep takes longer. The device does not report it."),
                     1, max_repeat, 1),
              "sweep"));
  if(model != Model::basic) {
    // Samples the input without the first mixer, in its band around the first IF.
    add(grouped(described(param("direct", "Direct sampling", Type::boolean, "", "", true),
                          "inside the direct band the input bypasses the first mixer; the device does not report its state."),
                "setup"));
    for(auto const &[id, label, description] : {std::tuple{"direct.start", "Direct from", "the low edge of the direct band."},
                                                std::tuple{"direct.stop", "Direct to", "the high edge of the direct band."}}) {
      add(grouped(ranged(real(id, label, description, "Hz", "", true), info().f_min_hz, info().f_max_hz), "setup"));
      schema.parameters.back().applies_when = AppliesWhen{.id = "direct", .values = {"true"}};
    }
  }
  add(choice("trigger.mode", "Trigger mode",
             "how the sweep runs against the trigger: auto sweeps freely, normal holds every sweep until the trigger condition, "
             "single waits for one; the zero-span scan waits, the span scan ignores it.",
             {Choice{.id = "auto", .label = "Auto", .tag_value = "auto"}, Choice{.id = "normal", .label = "Normal", .tag_value = "normal"},
              Choice{.id = "single", .label = "Single", .tag_value = "single"}},
             "", "spectrum.trigger"));
  add(real("trigger.level", "Trigger level",
           "the zero-span trigger fires when the level crosses this threshold; a level that stays on one side never fires it.", "dBm",
           "spectrum.trigger", true));
  schema.parameters.back().applies_when = AppliesWhen{.id = "trigger.mode", .values = {"normal", "single"}};

  Action single;
  single.id = "single_sweep";
  single.label = "Single sweep";
  single.description = "arms one scan; its frame arrives from acquire.";
  single.tag = "spectrum.single_sweep";
  schema.actions.push_back(std::move(single));
  schema.actions.push_back(std::move(capture));

  device::Stream spectrum;
  spectrum.id = "spectrum";
  spectrum.label = "Spectrum";
  spectrum.kind = StreamKind::trace;
  spectrum.channels = {Id{"trace[1]"}};
  schema.streams.push_back(std::move(spectrum));

  mark_advanced(schema.parameters, std::array{
                                       Advanced{.id = "ext_gain"},
                                       Advanced{.id = "lna2"},
                                       Advanced{.id = "agc"},
                                       Advanced{.id = "avoid"},
                                       Advanced{.id = "spur_removal"},
                                       Advanced{.id = "ultra"},
                                       Advanced{.id = "repeat"},
                                       Advanced{.id = "direct"},
                                       Advanced{.id = "direct.start"},
                                       Advanced{.id = "direct.stop"},
                                   });
  std::string const automatic = "auto";
  set_defaults(schema.parameters, {{"measurement", Value{std::string{"off"}}},
                                   {"calibration.output", Value{std::string{"off"}}},
                                   {"sweep.start", Value{0.0}},
                                   {"sweep.stop", Value{info().generator_f_max_hz}}, // its range without the ultra mode
                                   {"sweep.points", Value{info().max_points}},
                                   {"rbw.auto", Value{true}},
                                   {"attenuation.auto", Value{true}},
                                   {"sweep_time", Value{min_sweep_time_s}},
                                   {"preamp", Value{false}},
                                   {"spur_removal", Value{automatic}},
                                   {"ref_level", Value{start_ref_level_dbm}},
                                   {"display.range", Value{start_range_db}},
                                   {"trace[1].mode", Value{std::string{"off"}}},
                                   {"continuous", Value{true}},
                                   {"ext_gain", Value{0.0}},
                                   {"lna2", Value{automatic}},
                                   {"agc", Value{automatic}},
                                   {"avoid", Value{automatic}},
                                   {"ultra", Value{automatic}},
                                   {"repeat", Value{std::int64_t{1}}},
                                   {"direct", Value{false}},
                                   {"trigger.mode", Value{automatic}}});
  return schema;
}

std::vector<Id> readable_ids(Schema const &schema) {
  std::vector<Id> ids;
  for(Parameter const &parameter : schema.parameters) {
    if(parameter.access != Access::write) {
      ids.push_back(parameter.id);
    }
  }
  return ids;
}

} // namespace rfbench::plugins::tinysa
