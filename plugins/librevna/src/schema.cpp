#include "compute.hpp"
#include "librevna_internal.hpp"

#include "rfbench/device/helpers.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

std::vector<Choice> choices_of(std::span<Option const> options) {
  std::vector<Choice> choices;
  for(Option const &option : options) {
    choices.push_back(Choice{.id = std::string{option.id}, .label = std::string{option.label}, .tag_value = std::string{option.tag_value}});
  }
  return choices;
}

Type type_of(Setting const &setting) {
  if(!setting.choices.empty()) {
    return Type::choice;
  }
  if(std::holds_alternative<bool ModeSettings::*>(setting.member)) {
    return Type::boolean;
  }
  return std::holds_alternative<std::int64_t ModeSettings::*>(setting.member) ? Type::integer : Type::real;
}

/** Only a network analyzer has a sweep that ignores the window. */
std::optional<AppliesWhen> window_applies(bool network_analyzer) {
  if(!network_analyzer) {
    return std::nullopt;
  }
  return AppliesWhen{.id = "sweep.type", .values = {"frequency"}};
}

} // namespace

std::string_view mode_id(Mode mode) {
  switch(mode) {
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
  for(Mode const mode : {Mode::vna, Mode::sa, Mode::gen}) {
    if(id == mode_id(mode)) {
      return mode;
    }
  }
  return std::nullopt;
}

Option const *option_by_id(std::span<Option const> options, std::string_view id) {
  auto const found = std::ranges::find(options, id, &Option::id);
  return found == options.end() ? nullptr : &*found;
}

std::vector<std::string> channels_of(Mode mode, ModeSettings const &held) {
  if(mode == Mode::vna) {
    return sparameter_channels(held.sparameters);
  }
  return held.port2_trace ? std::vector<std::string>{"trace[1]", "trace[2]"} : std::vector<std::string>{"trace[1]"};
}

Schema LibreVnaDevice::build_schema(Mode target) const {
  Schema schema;
  schema.device_label = "LibreVNA " + hardware + " (firmware " + firmware + ")";
  auto add = [&](Parameter parameter) { schema.parameters.push_back(std::move(parameter)); };
  Range const frequency_range{.min = static_cast<double>(info.min_freq_hz), .max = static_cast<double>(info.max_freq_hz), .step = 0};

  Parameter mode_parameter =
      described(param("mode", "Mode", Type::choice, "", "device.mode", true), "The mode of the LibreVNA; changing it changes the schema.");
  mode_parameter.choices = {Choice{.id = "analyzer", .label = "Spectrum analyzer", .tag_value = ""},
                            Choice{.id = "network_analyzer", .label = "Network analyzer", .tag_value = ""},
                            Choice{.id = "generator", .label = "Generator", .tag_value = ""}};
  add(mode_parameter);
  auto const add_in = [&](std::string_view group, Parameter parameter) {
    parameter.group = group;
    add(std::move(parameter));
  };
  add_in("status",
         read_only(param("sweeping", "Sweeping", Type::boolean), "The acquisition of the mode runs; the stimulus is on while a sweep runs."));
  add_in("status", read_only(param("firmware", "Firmware", Type::text), "The firmware version of the LibreVNA."));
  add_in("status", read_only(param("hardware", "Hardware", Type::text), "The hardware revision of the LibreVNA."));
  add_in("status",
         read_only(param("status.pll_unlocked", "PLL unlocked", Type::boolean, "", "device.fault"), "A PLL of the LibreVNA is not locked."));
  add_in("status", read_only(param("status.level_error", "Output level error", Type::boolean, "", "device.fault"),
                             "The LibreVNA cannot reach the output level."));
  add_in("status",
         read_only(param("status.adc_overload", "ADC overload", Type::boolean, "", "device.fault"), "An input of the LibreVNA is overloaded."));

  add_in("status", read_only(param("temperature.source", "Source temperature", Type::real, "°C"), "The temperature of the source PLL."));
  add_in("status", read_only(param("temperature.lo", "LO temperature", Type::real, "°C"), "The temperature of LO1."));
  add_in("status", read_only(param("temperature.cpu", "CPU temperature", Type::real, "°C"), "The temperature of the MCU."));
  Parameter clock_source =
      described(param("clock.source", "Clock source", Type::choice, "", "", true), "The frequency reference the LibreVNA runs on.");
  clock_source.choices = {Choice{.id = "internal", .label = "Internal", .tag_value = ""},
                          Choice{.id = "external", .label = "External", .tag_value = ""}, Choice{.id = "auto", .label = "Auto", .tag_value = ""}};
  add_in("reference", clock_source);
  Parameter reference_output =
      described(param("reference.output", "Reference output", Type::choice, "MHz", "", true), "The 10 MHz reference output; 0 disables it.");
  reference_output.choices = {Choice{.id = "0", .label = "Off", .tag_value = ""}, Choice{.id = "10", .label = "10 MHz", .tag_value = ""},
                              Choice{.id = "100", .label = "100 MHz", .tag_value = ""}};
  add_in("reference", reference_output);
  add_in("reference", read_only(param("frequency.correction", "Frequency correction", Type::real, "ppm"),
                                "The stored TCXO correction in ppm; no value until a read fetches it."));
  for(auto const &[id, label, description] :
      {std::tuple{"calibration.source", "Source calibration", "The stored source amplitude table; no value until a read fetches it."},
       std::tuple{"calibration.receiver", "Receiver calibration", "The stored receiver amplitude table; no value until a read fetches it."}}) {
    Parameter table = read_only(param(id, label, Type::table), description);
    table.columns = {"frequency", "port1", "port2"};
    add_in("calibration", table);
  }

  if(target != Mode::gen) {
    add_in("amplitude", read_only(param("max_input_level", "Max input level", Type::real, "dBm", "device.max_input_level"),
                                  "The maximum safe input level of every port, the user manual's limit; the ports have no input protection."));
    // A power sweep holds one frequency, so the window is out of force in it.
    auto const window_condition = window_applies(target == Mode::vna);
    for(auto const &[id, label, tag] : {std::tuple{"sweep.start", "Start", "spectrum.start"}, std::tuple{"sweep.stop", "Stop", "spectrum.stop"},
                                        std::tuple{"sweep.center", "Center", "spectrum.center"}}) {
      Parameter parameter = described(param(id, label, Type::real, "Hz", tag, true), "Part of the sweep window, in Hz.");
      parameter.ranges = {frequency_range};
      parameter.applies_when = window_condition;
      add(parameter);
    }
    Parameter span = described(param("sweep.span", "Span", Type::real, "Hz", "spectrum.span", true),
                               "Part of the sweep window, in Hz; zero is the native zero span.");
    span.ranges = {Range{.min = 0, .max = static_cast<double>(info.max_freq_hz) - static_cast<double>(info.min_freq_hz), .step = 0}};
    span.applies_when = window_condition;
    add(span);
  }
  for(Setting const &setting : setting_table()) {
    if((setting.modes & in_mode(target)) == 0) {
      continue;
    }
    Parameter parameter = described(param(setting.id, setting.label, type_of(setting), std::string{setting.unit}, std::string{setting.tag}, true),
                                    std::string{setting.description});
    parameter.choices = choices_of(setting.choices);
    if(setting.range != nullptr) {
      parameter.ranges = {setting.range(info)};
    }
    if(target == Mode::vna && !setting.only_in_sweep_types.empty()) {
      parameter.applies_when = AppliesWhen{.id = "sweep.type", .values = setting.only_in_sweep_types | std::ranges::to<std::vector<std::string>>()};
    }
    if(!setting.only_in_trace_mode.empty()) {
      parameter.applies_when = AppliesWhen{.id = "trace[1].mode", .values = {std::string{setting.only_in_trace_mode}}};
    }
    parameter.auto_of = setting.auto_of;
    parameter.log_scale = setting.log_scale;
    add_in(setting.group, std::move(parameter));
    if(setting.id == "sweep.type") {
      add_in("sweep", segments_parameter());
    }
  }
  if(target == Mode::vna) {
    add_in("calibration", read_only(param("calibration.active", "Calibration", Type::text, "", "vna.calibration", true),
                                    "The active error correction; the plugin applies none, so it reads None."));
  }
  if(target != Mode::gen) {
    add(described(param("continuous", "Continuous", Type::boolean, "", "spectrum.continuous"), "Sweep continuously; off: sweep only when armed."));
    Action single;
    single.id = "single_sweep";
    single.label = "Single sweep";
    single.description = "Arms one sweep; its frame comes from acquire.";
    single.tag = "spectrum.single_sweep";
    schema.actions.push_back(single);
    Parameter limit = described(param("acquisition.limit", "Acquisition limit", Type::integer),
                                "The frames a continuous run delivers before it stops; 0 is unlimited.");
    limit.ranges = {Range{.min = 0, .max = static_cast<double>(max_acquisition_limit), .step = 1}};
    add_in("sweep", limit);
    Stream stream;
    stream.id = target == Mode::vna ? "s_parameters" : "spectrum";
    stream.label = target == Mode::vna ? "S-parameters" : "Spectrum";
    stream.channels = channels_of(target, settings.at(static_cast<std::size_t>(target)));
    schema.streams.push_back(stream);
  }
  // A group that names a chip of the web UI places its parameters there, the others stand under their label in Setup.
  for(auto const &[id, label] :
      {std::pair{"bandwidth", "Bandwidth"}, std::pair{"amplitude", "Amplitude"}, std::pair{"sweep", "Sweep"}, std::pair{"generator", "Generator"},
       std::pair{"status", "Status"}, std::pair{"reference", "Reference"}, std::pair{"calibration", "Calibration"}}) {
    if(std::ranges::contains(schema.parameters, std::string_view{id}, &Parameter::group)) {
      schema.groups.push_back(Group{.id = id, .label = label, .parent = ""});
    }
  }
  mark_advanced(schema.parameters, std::array{
                                       Advanced{.id = "dft_window"},
                                       Advanced{.id = "dft_mode"},
                                       Advanced{.id = "signal_id"},
                                       Advanced{.id = "apply_receiver_correction"},
                                       Advanced{.id = "apply_source_correction"},
                                       Advanced{.id = "acquisition.limit"},
                                       Advanced{.id = "sweep.suppress_peaks"},
                                       Advanced{.id = "dwell_time"},
                                   });
  ModeSettings const start = start_settings(target);
  Values defaults{{"sweep.start", Value{start.start_hz}},
                  {"sweep.stop", Value{start.stop_hz}},
                  {"continuous", Value{true}},
                  {"acquisition.limit", Value{std::int64_t{0}}}};
  for(Setting const &setting : setting_table()) {
    if((setting.modes & in_mode(target)) != 0 && setting.id != "generator.port") { // the port is a matter of the cabling
      defaults.emplace_back(setting.id, held_value(setting, start));
    }
  }
  if(target == Mode::vna) {
    defaults.emplace_back("sweep.segments", to_table(start.segments));
  }
  set_defaults(schema.parameters, defaults);
  return schema;
}

bool LibreVnaDevice::known_in_any_mode(Id const &id) {
  return is_window_id(id) || std::ranges::contains(setting_table(), std::string_view{id}, &Setting::id) || id == "continuous" ||
         id == "acquisition.limit" || id == "calibration.active" || id == "sweep.segments";
}

Value LibreVnaDevice::value_of(Id const &id) const {
  auto const as_value = [](auto const &held) { return Value{held}; };
  ModeSettings const &held = active();
  if(Setting const *const setting = setting_of(id, mode); setting != nullptr) {
    return held_value(*setting, held);
  }
  if(id == "sweep.segments") {
    return to_table(held.segments);
  }
  auto const span_hz = held.stop_hz - held.start_hz;
  if(id == "sweep.start") {
    return held.start_hz;
  }
  if(id == "sweep.stop") {
    return held.stop_hz;
  }
  if(id == "sweep.center") {
    return held.start_hz + (span_hz / 2);
  }
  if(id == "sweep.span") {
    return span_hz;
  }
  if(id == "mode") {
    return std::string{mode_id(mode)};
  }
  if(id == "sweeping") {
    return sweeping;
  }
  if(id == "firmware") {
    return firmware;
  }
  if(id == "hardware") {
    return hardware;
  }
  if(id == "status.pll_unlocked") {
    return pll_unlocked;
  }
  if(id == "status.level_error") {
    return level_error;
  }
  if(id == "status.adc_overload") {
    return adc_overload;
  }
  if(id == "max_input_level") {
    return max_input_level_dbm;
  }
  if(id == "temperature.source") {
    return temp_source_c;
  }
  if(id == "temperature.lo") {
    return temp_lo_c;
  }
  if(id == "temperature.cpu") {
    return temp_cpu_c;
  }
  if(id == "clock.source") {
    return clock_source;
  }
  if(id == "reference.output") {
    return reference_output;
  }
  if(id == "frequency.correction") {
    return frequency_correction.transform(as_value).value_or(Value{});
  }
  if(id == "calibration.source") {
    return calibration_source.transform(as_value).value_or(Value{});
  }
  if(id == "calibration.receiver") {
    return calibration_receiver.transform(as_value).value_or(Value{});
  }
  if(id == "calibration.active") {
    return std::string{"None"}; // the plugin applies no error correction
  }
  if(id == "acquisition.limit") {
    return acquisition_limit;
  }
  if(id == "continuous") {
    return continuous;
  }
  return std::monostate{};
}

Values LibreVnaDevice::snapshot() const {
  Values values;
  for(Parameter const &parameter : current_schema.parameters) {
    if(parameter.access != Access::write) {
      values.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return values;
}

Values LibreVnaDevice::provenance_now() const {
  Values values;
  for(Parameter const &parameter : current_schema.parameters) {
    if(parameter.shapes_data) {
      values.emplace_back(parameter.id, value_of(parameter.id));
    }
  }
  return values;
}

} // namespace rfbench::plugins::librevna
