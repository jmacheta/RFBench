// The schema of the current mode and the values the plugin holds for it (librevna.md §4): the ids, kinds, units, tags
// and streams are the ones the GUI-era plugin had, so the web UI and its tests change nothing.

#include "compute.hpp"
#include "librevna_internal.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): id/label and unit/tag are literals at every call; a wrapper type would add noise there
Parameter param(std::string_view id, std::string_view label, Type type, std::string unit, std::string tag, bool shapes_data) {
  Parameter parameter;
  parameter.id = std::string{id};
  parameter.label = std::string{label};
  parameter.type = type;
  parameter.unit = std::move(unit);
  parameter.tag = std::move(tag);
  parameter.shapes_data = shapes_data;
  return parameter;
}

Parameter read_only(Parameter parameter, std::string description) {
  parameter.access = Access::read;
  parameter.description = std::move(description);
  return parameter;
}

Parameter described(Parameter parameter, std::string description) {
  parameter.description = std::move(description);
  return parameter;
}

std::vector<Choice> choices_of(std::span<Option const> options) {
  std::vector<Choice> choices;
  for (Option const &option : options) {
    choices.push_back(Choice{.id = std::string{option.id}, .label = std::string{option.label}, .tag_value = std::string{option.tag_value}});
  }
  return choices;
}

} // namespace

std::string_view mode_id(Mode mode) {
  switch (mode) {
  case Mode::vna:
    return "network_analyzer";
  case Mode::sa:
    return "analyzer";
  case Mode::gen:
    return "generator";
  }
  return "";
}

std::optional<Mode> mode_from_id(std::string_view id) {
  for (Mode const mode : {Mode::vna, Mode::sa, Mode::gen}) {
    if (id == mode_id(mode)) {
      return mode;
    }
  }
  return std::nullopt;
}

Option const *option_by_id(std::span<Option const> options, std::string_view id) {
  auto const found = std::ranges::find(options, id, &Option::id);
  return found == options.end() ? nullptr : &*found;
}

std::optional<double> number_of(device::Value const &value) {
  if (auto const *number = std::get_if<double>(&value); number != nullptr) {
    return *number;
  }
  if (auto const *integer = std::get_if<std::int64_t>(&value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

std::vector<std::string> LibreVnaDevice::channels() const {
  if (mode == Mode::vna) {
    return sparameter_channels(active().sparameters);
  }
  return {"trace[1]"};
}

Schema LibreVnaDevice::build_schema(Mode target) const {
  Schema schema;
  schema.device_label = "LibreVNA " + hardware + " (firmware " + firmware + ")";
  auto add = [&](Parameter parameter) { schema.parameters.push_back(std::move(parameter)); };
  Range const frequency_range{.min = static_cast<double>(info.min_freq_hz), .max = static_cast<double>(info.max_freq_hz), .step = 0};
  Range const level_range{.min = info.cdbm_min / 100.0, .max = info.cdbm_max / 100.0, .step = 0};

  Parameter mode_parameter = described(param("mode", "Mode", Type::choice, "", "device.mode", true),
                                       "The mode of the LibreVNA; changing it changes the schema.");
  mode_parameter.choices = {Choice{.id = "analyzer", .label = "Spectrum analyzer", .tag_value = ""},
                            Choice{.id = "network_analyzer", .label = "Network analyzer", .tag_value = ""},
                            Choice{.id = "generator", .label = "Generator", .tag_value = ""}};
  add(mode_parameter);
  add(read_only(param("sweeping", "Sweeping", Type::boolean, "", "", false),
                "The acquisition of the mode runs; the stimulus is on while a sweep runs."));
  add(read_only(param("firmware", "Firmware", Type::text, "", "", false), "The firmware version of the LibreVNA."));
  add(read_only(param("hardware", "Hardware", Type::text, "", "", false), "The hardware revision of the LibreVNA."));
  add(read_only(param("status.pll_unlocked", "PLL unlocked", Type::boolean, "", "", false), "A PLL of the LibreVNA is not locked."));
  add(read_only(param("status.level_error", "Output level error", Type::boolean, "", "", false), "The LibreVNA cannot reach the output level."));
  add(read_only(param("status.adc_overload", "ADC overload", Type::boolean, "", "", false), "An input of the LibreVNA is overloaded."));

  if (target != Mode::gen) {
    for (auto const &[id, label, tag] : {std::tuple{"sweep.start", "Start", "spectrum.start"}, std::tuple{"sweep.stop", "Stop", "spectrum.stop"},
                                         std::tuple{"sweep.center", "Center", "spectrum.center"}}) {
      Parameter parameter = described(param(id, label, Type::real, "Hz", tag, true), "Part of the sweep window, in Hz.");
      parameter.ranges = {frequency_range};
      add(parameter);
    }
    Parameter span = described(param("sweep.span", "Span", Type::real, "Hz", "spectrum.span", true),
                               "Part of the sweep window, in Hz; zero is the native zero span.");
    span.ranges = {Range{.min = 0, .max = static_cast<double>(info.max_freq_hz) - static_cast<double>(info.min_freq_hz), .step = 0}};
    add(span);
    Parameter points = described(param("sweep.points", "Points", Type::integer, "", "spectrum.points", true), "Points per trace.");
    if (target == Mode::vna) {
      points.ranges = {Range{.min = 2, .max = static_cast<double>(info.max_points), .step = 1}};
    } else {
      points.allowed = {static_cast<double>(analyzer_points)};
    }
    add(points);
  }
  if (target == Mode::vna) {
    Parameter bandwidth = described(param("if_bandwidth", "IF bandwidth", Type::real, "Hz", "vna.if_bandwidth", true),
                                    "The IF bandwidth of a sweep.");
    bandwidth.ranges = {Range{.min = static_cast<double>(info.min_ifbw_hz), .max = static_cast<double>(info.max_ifbw_hz), .step = 0}};
    bandwidth.log_scale = true;
    add(bandwidth);
  } else if (target == Mode::sa) {
    Parameter rbw = described(param("rbw", "RBW", Type::real, "Hz", "spectrum.rbw", true),
                              "Resolution bandwidth; the analyzer has no automatic RBW.");
    rbw.ranges = {Range{.min = static_cast<double>(info.min_rbw_hz), .max = static_cast<double>(info.max_rbw_hz), .step = 0}};
    rbw.log_scale = true;
    add(rbw);
    Parameter detector = described(param("detector", "Detector", Type::choice, "", "spectrum.detector", true),
                                   "What each point of the trace holds; the device computes it.");
    detector.choices = choices_of(detectors);
    add(detector);
    Parameter window = described(param("dft_window", "DFT window", Type::choice, "", "", true), "The window of the analyzer's DFT.");
    window.choices = choices_of(dft_windows);
    add(window);
    Parameter trace_mode = described(param("trace[1].mode", "Trace mode", Type::choice, "", "spectrum.trace_mode", true),
                                     "How the plugin holds the trace across sweeps.");
    trace_mode.choices = choices_of(trace_modes);
    add(trace_mode);
  }
  if (target != Mode::gen) {
    Parameter average = described(param("trace[1].average_count", "Sweep count", Type::integer, "", "spectrum.average_count", true),
                                  "Sweeps the plugin averages into one frame; one count for every trace.");
    average.ranges = {Range{.min = 1, .max = static_cast<double>(max_average_count), .step = 1}};
    add(average);
  }
  if (target == Mode::gen) {
    Parameter frequency = described(param("generator.frequency", "Frequency", Type::real, "Hz", "generator.frequency", true),
                                    "The output frequency.");
    frequency.ranges = {frequency_range};
    add(frequency);
  }
  if (target == Mode::sa) {
    add(described(param("generator.output", "Output", Type::boolean, "", "generator.output", true),
                  "The tracking generator is on while an analyzer sweep runs."));
  }
  if (target == Mode::vna) {
    add(described(param("generator.level", "Level", Type::real, "dBm", "generator.level", true),
                  "The stimulus level of a sweep, on during a sweep."));
    schema.parameters.back().ranges = {level_range};
  } else {
    Parameter level = described(param("generator.level", "Level", Type::real, "dBm", "generator.level", true),
                                target == Mode::sa ? "The tracking generator's output level." : "The output level.");
    level.ranges = {level_range};
    add(level);
  }
  if (target == Mode::sa) {
    Parameter offset = described(param("generator.offset", "Offset", Type::real, "Hz", "", true),
                                 "The tracking generator's frequency offset from the sweep.");
    offset.ranges = {Range{.min = -static_cast<double>(info.max_freq_hz), .max = static_cast<double>(info.max_freq_hz), .step = 0}};
    add(offset);
  }
  if (target != Mode::vna) {
    Parameter port = described(param("generator.port", "Port", Type::choice, "", "", true), "The port the output uses.");
    port.choices = {Choice{.id = "port1", .label = "Port 1", .tag_value = ""}, Choice{.id = "port2", .label = "Port 2", .tag_value = ""}};
    add(port);
  }
  if (target == Mode::gen) {
    add(described(param("generator.output", "Output", Type::boolean, "", "generator.output", true),
                  "The generator output is on until the next packet or SetIdle."));
  }
  if (target == Mode::vna) {
    Parameter select = described(param("s_parameters.select", "S-parameters", Type::choice, "", "vna.parameters", true),
                                 "The S-parameters a sweep measures, which decide which ports transmit.");
    select.choices = {Choice{.id = "forward", .label = "S11, S21", .tag_value = "s11,s21"},
                      Choice{.id = "full", .label = "S11, S21, S12, S22", .tag_value = "s11,s21,s12,s22"}};
    add(select);
    add(read_only(param("calibration.active", "Calibration", Type::text, "", "vna.calibration", true),
                  "The active error correction; the plugin applies none, so it reads None until Q8."));
  }
  if (target != Mode::gen) {
    add(described(param("continuous", "Continuous", Type::boolean, "", "spectrum.continuous", false),
                  "Sweep continuously; off: sweep only when armed."));
    Action single;
    single.id = "single_sweep";
    single.label = "Single sweep";
    single.description = "Arms one sweep; its frame comes from acquire.";
    single.tag = "spectrum.single_sweep";
    schema.actions.push_back(single);
    Stream stream;
    stream.id = target == Mode::vna ? "s_parameters" : "spectrum";
    stream.label = target == Mode::vna ? "S-parameters" : "Spectrum";
    if (target == Mode::vna) {
      stream.channels = sparameter_channels(settings.at(static_cast<std::size_t>(target)).sparameters);
    } else {
      stream.channels = {"trace[1]"};
    }
    schema.streams.push_back(stream);
  }
  return schema;
}

bool LibreVnaDevice::known_in_any_mode(Id const &id) const {
  return std::ranges::any_of(std::array{Mode::vna, Mode::sa, Mode::gen}, [&](Mode candidate) {
    auto const schema = build_schema(candidate);
    return std::ranges::any_of(schema.parameters, [&](Parameter const &parameter) { return parameter.id == id; });
  });
}

// The measurement shape values: the window, the points, the bandwidths, the detector, the DFT window, the trace mode
// and the sweep count; monostate for every other id.
Value LibreVnaDevice::shape_value(Id const &id) const {
  ModeSettings const &held = active();
  auto const span_hz = held.stop_hz - held.start_hz;
  if (id == "sweep.start") {
    return held.start_hz;
  }
  if (id == "sweep.stop") {
    return held.stop_hz;
  }
  if (id == "sweep.center") {
    return held.start_hz + (span_hz / 2);
  }
  if (id == "sweep.span") {
    return span_hz;
  }
  if (id == "sweep.points") {
    return mode == Mode::sa ? analyzer_points : held.points;
  }
  if (id == "if_bandwidth") {
    return held.if_bandwidth_hz;
  }
  if (id == "rbw") {
    return held.rbw_hz;
  }
  if (id == "trace[1].average_count") {
    return held.average_count;
  }
  if (id == "detector") {
    return held.detector;
  }
  if (id == "dft_window") {
    return held.dft_window;
  }
  if (id == "trace[1].mode") {
    return held.trace_mode;
  }
  return std::monostate{};
}

Value LibreVnaDevice::value_of(Id const &id) const {
  if (auto const shape = shape_value(id); !std::holds_alternative<std::monostate>(shape)) {
    return shape;
  }
  ModeSettings const &held = active();
  if (id == "mode") {
    return std::string{mode_id(mode)};
  }
  if (id == "sweeping") {
    return sweeping;
  }
  if (id == "firmware") {
    return firmware;
  }
  if (id == "hardware") {
    return hardware;
  }
  if (id == "status.pll_unlocked") {
    return pll_unlocked;
  }
  if (id == "status.level_error") {
    return level_error;
  }
  if (id == "status.adc_overload") {
    return adc_overload;
  }
  if (id == "generator.level") {
    if (mode == Mode::vna) {
      return held.stimulus_dbm;
    }
    if (mode == Mode::sa) {
      return held.tracking_level_dbm;
    }
    return held.level_dbm;
  }
  if (id == "generator.frequency") {
    return held.frequency_hz;
  }
  if (id == "generator.offset") {
    return held.tracking_offset_hz;
  }
  if (id == "generator.port") {
    return std::string{held.port == 2 ? "port2" : "port1"};
  }
  if (id == "generator.output") {
    return held.output;
  }
  if (id == "s_parameters.select") {
    return held.sparameters;
  }
  if (id == "calibration.active") {
    return std::string{"None"}; // the plugin applies no error correction (librevna.md §4)
  }
  if (id == "continuous") {
    return continuous;
  }
  return std::monostate{};
}

Values LibreVnaDevice::snapshot() const {
  Values values;
  for (Parameter const &parameter : current_schema.parameters) {
    if (parameter.access != Access::write) {
      values.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return values;
}

Values LibreVnaDevice::provenance_now() const {
  Values values;
  for (Parameter const &parameter : current_schema.parameters) {
    if (parameter.shapes_data) {
      values.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return values;
}

} // namespace rfbench::plugins::librevna