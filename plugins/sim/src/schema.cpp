#include "sim_internal.hpp"

#include "rfbench/device/helpers.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace rfbench::plugins::sim {

using namespace rfbench::device;

namespace {

constexpr double max_fm_deviation_hz = 2e6;
constexpr double max_symbol_rate_hz = 2e6;

// `label` is the id when empty.
Choice option(std::string_view id, std::string_view label = {}) {
  return Choice{.id = std::string{id}, .label = std::string{label.empty() ? id : label}, .tag_value = std::string{id}};
}

// The shared builder with the group instead of a tag.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) id/label and unit/group are literals at every call; a wrapper type would add noise there
Parameter grouped(std::string_view id, std::string_view label, Type type, std::string unit, std::string group) {
  Parameter parameter = param(id, label, type, std::move(unit));
  parameter.group = std::move(group);
  return parameter;
}

std::vector<Parameter> signal_parameters(Mode mode) {
  std::vector<Parameter> out;
  if(mode != Mode::analyzer) {
    return out;
  }
  for(auto const &[id, label, extra_unit, min, max] :
      {std::tuple{"tone.harmonics", "Harmonics", "dBc", no_signal_db, 0.0},
       std::tuple{"spur.frequency", "Spur frequency", "Hz", 0.0, max_frequency_hz}, std::tuple{"spur.level", "Spur level", "dBm", no_signal_db, 0.0},
       std::tuple{"tone.pulse.duty", "Pulse duty", "%", 1.0, 100.0}, std::tuple{"tone.pulse.period", "Pulse period", "s", 1e-6, 10.0}}) {
    Parameter parameter = grouped(id, label, Type::real, extra_unit, "tone");
    parameter.description = "Signals beside the steady tone; -200 is none.";
    parameter.ranges = {{min, max, 0}};
    out.push_back(std::move(parameter));
  }
  return out;
}

Group group_of(Mode mode) {
  switch(mode) {
  case Mode::generator:
    return {.id = "generator", .label = "Generator", .parent = ""};
  case Mode::iq:
    return {.id = "iq", .label = "IQ", .parent = ""};
  case Mode::analyzer:
  case Mode::dpx:
    break;
  }
  return {.id = "spectrum", .label = "Spectrum", .parent = ""};
}

} // namespace

void SimDevice::describe_analyzer(Schema &schema) const {
  auto const add = [&](Parameter parameter) { schema.parameters.push_back(std::move(parameter)); };
  for(auto const &[id, label, tag] : {std::tuple{"sweep.start", "Start", "spectrum.start"}, std::tuple{"sweep.stop", "Stop", "spectrum.stop"},
                                      std::tuple{"sweep.center", "Center", "spectrum.center"}, std::tuple{"sweep.span", "Span", "spectrum.span"}}) {
    Parameter parameter = grouped(id, label, Type::real, "Hz", "spectrum");
    parameter.description = "Part of the sweep window, in Hz.";
    parameter.ranges = {{0, max_frequency_hz, 0}};
    parameter.tag = tag;
    parameter.shapes_data = true;
    add(parameter);
  }
  Parameter points = grouped("sweep.points", "Points", Type::integer, "", "spectrum");
  points.description = "Points per trace.";
  points.ranges = {{static_cast<double>(min_sweep_points), static_cast<double>(max_sweep_points), 0}};
  points.tag = "spectrum.points";
  points.shapes_data = true;
  add(points);
  Parameter rbw = grouped("rbw", "RBW", Type::real, "Hz", "spectrum");
  rbw.description = "Resolution bandwidth; requests are coerced to the 1-3-10 ladder.";
  rbw.allowed = rbw_ladder();
  rbw.tag = "spectrum.rbw";
  rbw.shapes_data = true;
  add(rbw);
  Parameter rbw_auto = grouped("rbw.auto", "RBW auto", Type::boolean, "", "spectrum");
  rbw_auto.description = "RBW = span / 500, coerced to the ladder.";
  rbw_auto.auto_of = "rbw";
  rbw_auto.shapes_data = true;
  add(rbw_auto);
  Parameter vbw = grouped("vbw", "VBW", Type::real, "Hz", "spectrum");
  vbw.description = "Video bandwidth; below the RBW it smooths the noise.";
  vbw.allowed = rbw_ladder();
  vbw.tag = "spectrum.vbw";
  vbw.shapes_data = true;
  add(vbw);
  Parameter vbw_auto = grouped("vbw.auto", "VBW auto", Type::boolean, "", "spectrum");
  vbw_auto.description = "VBW = RBW.";
  vbw_auto.auto_of = "vbw";
  vbw_auto.shapes_data = true;
  add(vbw_auto);
  Parameter enbw = grouped("enbw_ratio", "ENBW ratio", Type::real, "", "spectrum");
  enbw.description = "Equivalent noise bandwidth divided by RBW.";
  enbw.access = Access::read;
  enbw.tag = "spectrum.enbw_ratio";
  enbw.shapes_data = true; // the noise density needs it beside the RBW
  add(enbw);
  Parameter detector = grouped("detector", "Detector", Type::choice, "", "spectrum");
  detector.description = "What each point of the trace holds.";
  detector.tag = "spectrum.detector";
  detector.shapes_data = true;
  detector.choices = {option("peak", "Peak"), option("sample", "Sample"), option("rms", "RMS")};
  add(detector);
  Parameter trace_mode = grouped("trace[1].mode", "Trace mode", Type::choice, "", "spectrum");
  trace_mode.description = "Device-side trace processing; frames arrive already held.";
  trace_mode.tag = "spectrum.trace_mode";
  trace_mode.shapes_data = true;
  trace_mode.choices = {option("clear_write", "Clear/write"), option("max_hold", "Max hold"), option("average", "Average")};
  add(trace_mode);
  Parameter sweep_time = grouped("sweep_time", "Sweep time", Type::real, "s", "spectrum");
  sweep_time.description = "Duration of one sweep.";
  sweep_time.ranges = {{min_sweep_time_s, max_sweep_time_s, 0}};
  sweep_time.tag = "spectrum.sweep_time";
  sweep_time.shapes_data = true;
  add(sweep_time);
  Parameter sweep_time_auto = grouped("sweep_time.auto", "Sweep time auto", Type::boolean, "", "spectrum");
  sweep_time_auto.description = "Sweep time = 2 * span / RBW squared, clamped to 0.01-600 s.";
  sweep_time_auto.auto_of = "sweep_time";
  sweep_time_auto.shapes_data = true;
  add(sweep_time_auto);
  Parameter unit_power = grouped("unit.power", "Unit", Type::choice, "", "spectrum");
  unit_power.description = "The unit of the level axis; the reference level and the frames follow it.";
  unit_power.tag = "spectrum.level_unit";
  unit_power.shapes_data = true; // a write of it moves the settings sequence and drops a pending sweep
  unit_power.choices = {option("dBm"), option("dBµV"), option("dBmV"), option("V"), option("W")};
  add(unit_power);
  Parameter ref_level = grouped("ref_level", "Reference level", Type::real, settings.unit, "spectrum");
  ref_level.description = "Top of the display's level axis, held by the plugin.";
  ref_level.ranges = {{from_dbm(min_ref_level_dbm, settings.unit), from_dbm(max_ref_level_dbm, settings.unit), 0}};
  ref_level.tag = "spectrum.ref_level";
  ref_level.shapes_data = true; // a limit line relative to it reads it from the frame's provenance
  add(ref_level);
  Parameter display_range = grouped("display.range", "Display range", Type::real, "dB", "spectrum");
  display_range.description = "Level span from the reference level down; the plot's y axis follows it.";
  display_range.ranges = {{min_display_range_db, max_display_range_db, 0}};
  display_range.tag = "spectrum.display_range";
  add(display_range);
  Parameter max_input = grouped("max_input_level", "Max input level", Type::real, "dBm", "");
  max_input.description = "The maximum safe input level of the device, a plugin-side constant.";
  max_input.access = Access::read;
  max_input.tag = "device.max_input_level";
  add(max_input);
  Parameter trace2 = grouped("trace[2].enabled", "Trace 2", Type::boolean, "", "spectrum");
  trace2.description = "Adds a second channel with the sample detector to every frame.";
  trace2.shapes_data = true;
  trace2.tag = "spectrum.trace_enabled";
  add(trace2);
  Parameter continuous = grouped("continuous", "Continuous", Type::boolean, "", "spectrum");
  continuous.description = "The device sweeps on its own; when off it sweeps only when armed.";
  continuous.tag = "spectrum.continuous";
  add(continuous);
  Action single = single_sweep_action("Arms one sweep; its frame comes from acquire.");
  single.group = "spectrum";
  schema.actions.push_back(single);
  Stream spectrum{};
  spectrum.id = "spectrum";
  spectrum.label = "Spectrum";
  spectrum.kind = StreamKind::trace;
  spectrum.group = "spectrum";
  spectrum.channels = settings.trace2 ? std::vector<Id>{"trace[1]", "trace[2]"} : std::vector<Id>{"trace[1]"};
  schema.streams.push_back(spectrum);
}

Schema SimDevice::schema_for(Mode mode) const {
  Schema schema{};
  schema.device_label = "Simulated analyzer (sim)";
  auto add = [&](Parameter parameter) { schema.parameters.push_back(std::move(parameter)); };
  schema.groups.push_back(group_of(mode));
  // the simulated tone is what the device hears: not when it sends, nor when a cable is at its input
  bool const tone_heard = mode != Mode::generator && (mode != Mode::iq || !options.cable);
  if(mode != Mode::generator) {
    schema.groups.push_back(Group{.id = "tone", .label = "Tone", .parent = ""});
  }
  {
    Parameter parameter = grouped("mode", "Mode", Type::choice, "", "");
    parameter.description = "What the device does; changing it changes the schema.";
    parameter.tag = "device.mode";
    parameter.shapes_data = true;
    parameter.choices = {Choice{.id = "analyzer", .label = "Spectrum analyzer", .tag_value = ""},
                         Choice{.id = "generator", .label = "Generator", .tag_value = ""}, Choice{.id = "iq", .label = "IQ", .tag_value = ""},
                         Choice{.id = "dpx", .label = "DPX", .tag_value = ""}};
    add(parameter);
  }
  if(mode == Mode::analyzer) {
    describe_analyzer(schema);
  } else if(mode == Mode::generator) {
    for(auto const &[id, label, parameter_unit, tag] : {std::tuple{"generator.frequency", "Frequency", "Hz", "generator.frequency"},
                                                        std::tuple{"generator.level", "Level", "dBm", "generator.level"}}) {
      Parameter parameter = grouped(id, label, Type::real, parameter_unit, "generator");
      parameter.description = "The generated signal.";
      parameter.ranges = {parameter_unit == std::string_view{"Hz"} ? Range{.min = 0, .max = max_frequency_hz, .step = 0}
                                                                   : Range{.min = min_level_dbm, .max = max_level_dbm, .step = 0}};
      parameter.tag = tag;
      parameter.shapes_data = true; // the generated signal shapes what a measurement sees
      add(parameter);
    }
    Parameter output = grouped("generator.output", "Output", Type::boolean, "", "generator");
    output.description = "Switches the generator output on.";
    output.tag = "generator.output";
    output.shapes_data = true;
    add(output);
  } else if(mode == Mode::dpx) {
    for(auto const &[id, label, tag] : {std::tuple{"sweep.center", "Center", "spectrum.center"}, std::tuple{"sweep.span", "Span", "spectrum.span"}}) {
      Parameter parameter = grouped(id, label, Type::real, "Hz", "spectrum");
      parameter.description = "Part of the DPX window, in Hz.";
      parameter.ranges = {{0, max_frequency_hz, 0}};
      parameter.tag = tag;
      parameter.shapes_data = true;
      add(parameter);
    }
    for(auto const &[id, label, y_unit] :
        {std::tuple{"spectrum", "Spectrum", ""}, std::tuple{"persistence", "Persistence", "dBm"}, std::tuple{"spectrogram", "Spectrogram", "s"}}) {
      Stream stream{};
      stream.id = id;
      stream.label = label;
      stream.kind = StreamKind::trace;
      stream.group = "spectrum";
      stream.channels = {Id{std::string_view{id} == "spectrum" ? "trace[1]" : id}};
      stream.y_unit = y_unit;
      schema.streams.push_back(stream);
    }
  } else {
    Parameter center = grouped("iq.center", "Center", Type::real, "Hz", "iq");
    center.description = "Center frequency of the received block.";
    center.ranges = {{0, max_frequency_hz, 0}};
    center.tag = "iq.center";
    center.shapes_data = true;
    add(center);
    Parameter rate = grouped("iq.sample_rate", "Sample rate", Type::real, "Hz", "iq");
    rate.description = "Samples per second; requests are coerced to one of the allowed rates.";
    rate.allowed = iq_sample_rates;
    rate.tag = "iq.sample_rate";
    rate.shapes_data = true;
    add(rate);
    Parameter overflow = grouped("iq.overflow_every", "Overflow every", Type::integer, "", "iq");
    overflow.description = "Every n-th block skips one block of time and sets gap; 0 never.";
    overflow.ranges = {{0, 1000, 0}};
    add(overflow);
    Parameter kind = grouped("tone.modulation", "Modulation", Type::choice, "", "tone");
    kind.description = "How the tone is modulated.";
    kind.choices = {option("none", "None"), option("am", "AM"), option("fm", "FM"), option("pm", "PM"), option("psk", "PSK")};
    add(kind);
    // In force only while that modulation is chosen.
    auto const setting = [&](std::string_view id, std::string_view label, std::string parameter_unit, std::string modulation, double min,
                             double max) {
      Parameter parameter = grouped(id, label, Type::real, std::move(parameter_unit), "tone");
      parameter.description = "A setting of the tone's modulation.";
      parameter.ranges = {{min, max, 0}};
      parameter.applies_when = AppliesWhen{.id = "tone.modulation", .values = {std::move(modulation)}};
      add(parameter);
    };
    setting("tone.am.depth", "AM depth", "%", "am", 0, 100);
    setting("tone.am.rate", "AM rate", "Hz", "am", 1, 1e6);
    setting("tone.fm.deviation", "FM deviation", "Hz", "fm", 0, max_fm_deviation_hz);
    setting("tone.fm.rate", "FM rate", "Hz", "fm", 1, 1e6);
    setting("tone.pm.deviation", "PM deviation", "rad", "pm", 0, 100);
    setting("tone.pm.rate", "PM rate", "Hz", "pm", 1, 1e6);
    setting("tone.psk.symbol_rate", "Symbol rate", "Hz", "psk", 1, max_symbol_rate_hz);
    Stream rx_stream{};
    rx_stream.id = "rx";
    rx_stream.label = "IQ receiver";
    rx_stream.kind = StreamKind::iq;
    rx_stream.group = "iq";
    rx_stream.channels = {Id{"rx[1]"}};
    if(options.two_receivers) {
      rx_stream.channels.emplace_back("rx[2]");
      rx_stream.channel_labels = {"RX1", "RX2"};
    }
    schema.streams.push_back(rx_stream);
    if(options.cable) {
      Parameter antennas = grouped("antenna", "Antenna", Type::choice, "", "iq");
      antennas.description = "The input the simulated receiver listens on.";
      antennas.choices = {option("a", "A"), option("b", "B")};
      antennas.shapes_data = true;
      antennas.tag = "iq.antenna";
      add(antennas);
      for(auto const &[id, label, tag, max, step] :
          {std::tuple{"gain", "Gain", "iq.gain", 40.0, 0.0}, std::tuple{"gain.lna", "LNA gain", "iq.gain_element", 30.0, 10.0},
           std::tuple{"gain.pga", "PGA gain", "iq.gain_element", 10.0, 5.0}}) {
        Parameter gain = grouped(id, label, Type::real, "dB", "iq");
        gain.description = "Gain of the simulated receiver.";
        gain.ranges = {{0, max, step}};
        gain.shapes_data = true;
        gain.tag = tag;
        add(gain);
      }
    }
  }
  if(tone_heard) {
    Parameter frequency = grouped("tone.frequency", "Tone frequency", Type::real, "Hz", "tone");
    frequency.description = "Frequency of the simulated tone.";
    frequency.ranges = {{0, max_frequency_hz, 0}};
    add(frequency);
    Parameter level = grouped("tone.level", "Tone level", Type::real, "dBm", "tone");
    level.description = "Level of the simulated tone.";
    level.ranges = {{min_level_dbm, max_tone_dbm, 0}};
    add(level);
  }
  if(mode == Mode::analyzer) {
    Parameter noise = grouped("noise_floor", "Noise floor", Type::real, "dBm", "");
    noise.description = "Noise floor: -174 dBm/Hz + 10 log10(RBW * ENBW) + a 10 dB noise figure.";
    noise.access = Access::read;
    add(noise);
  }
  std::ranges::for_each(signal_parameters(mode), add);
  Action self_test{};
  self_test.id = "self_test";
  self_test.label = "Self test";
  self_test.description = "Runs for five seconds and reports pass.";
  self_test.long_running = true;
  self_test.cancellable = true;
  self_test.results.push_back(grouped("result", "Result", Type::text, "", ""));
  schema.actions.push_back(self_test);
  mark_advanced(schema.parameters, std::to_array<std::string_view>({"iq.overflow_every", "tone.harmonics", "spur.frequency", "spur.level",
                                                                    "tone.pulse.duty", "tone.pulse.period"}));
  set_defaults(schema.parameters, {{"sweep.start", Value{start_frequency_hz}},
                                   {"sweep.stop", Value{stop_frequency_hz}},
                                   {"sweep.points", Value{start_points}},
                                   {"rbw.auto", Value{true}},
                                   {"vbw.auto", Value{true}},
                                   {"tone.harmonics", Value{no_signal_db}},
                                   {"spur.frequency", Value{Extras{}.spur_hz}},
                                   {"spur.level", Value{no_signal_db}},
                                   {"tone.pulse.duty", Value{Extras{}.duty_percent}},
                                   {"tone.pulse.period", Value{Extras{}.period_s}},
                                   {"detector", Value{std::string{"peak"}}},
                                   {"trace[1].mode", Value{std::string{"clear_write"}}},
                                   {"sweep_time.auto", Value{true}},
                                   {"unit.power", Value{std::string{"dBm"}}},
                                   {"ref_level", Value{-20.0}},
                                   {"display.range", Value{100.0}},
                                   {"trace[2].enabled", Value{false}},
                                   {"continuous", Value{true}},
                                   {"generator.output", Value{false}},
                                   {"generator.frequency", Value{start_tone_hz}},
                                   {"generator.level", Value{start_generator_dbm}},
                                   {"iq.center", Value{start_tone_hz}},
                                   {"iq.sample_rate", Value{1e6}},
                                   {"iq.overflow_every", Value{std::int64_t{0}}},
                                   {"gain.lna", Value{10.0}},
                                   {"gain.pga", Value{10.0}}});
  return schema;
}

Schema SimDevice::schema() { return schema_for(mode); }

} // namespace rfbench::plugins::sim
