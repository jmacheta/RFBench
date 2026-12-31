#include "rfbench/device/helpers.hpp"
#include "siglent_internal.hpp"

#include <algorithm>
#include <format>

namespace rfbench::plugins::siglent {

using namespace rfbench::device;

namespace {

Parameter info(std::string_view id, std::string_view label) {
  Parameter parameter = param(id, label, Type::text);
  parameter.access = Access::read;
  parameter.group = "setup";
  return parameter;
}

Action action(std::string_view id, std::string_view label, std::string_view description, std::string_view tag) {
  Action made;
  made.id = id;
  made.label = label;
  made.description = description;
  made.tag = tag;
  return made;
}

} // namespace

Parameter SiglentDevice::parameter_for(Setting const &setting) const {
  std::string const now = held_text(held, setting.id);
  Parameter parameter = scpi::parameter_of(setting, setting.unit == level_unit ? unit() : setting.unit, now);
  if(setting.tag == "spectrum.trace_mode" && now != trace_off) {
    std::erase_if(parameter.choices, [](Choice const &choice) { return choice.id == trace_off; });
  }
  if(setting.id == "rbw" && held_text(held, "rbw.filter") == "emi") {
    parameter.allowed = {200, 9e3, 120e3, 1e6}; // NOLINT(readability-magic-numbers) the bandwidths of CISPR 16
  }
  return parameter;
}

Schema SiglentDevice::schema() {
  Schema schema;
  schema.device_label = std::format("Siglent {} {}", identity.model, identity.serial);
  Parameter modes = param("mode", "Mode", Type::choice, "", "device.mode", true);
  modes.choices = {{.id = std::string{analyzer_mode}, .label = "Spectrum analyzer", .tag_value = ""}};
  if(measures_network() || identity.model.starts_with("SVA")) {
    modes.choices.push_back({.id = std::string{network_mode}, .label = "Network analyzer", .tag_value = ""});
  }
  schema.parameters.push_back(std::move(modes));
  if(measures_network()) {
    Parameter select = param("s_parameters.select", "S-parameters", Type::choice, "", "vna.parameters", true);
    select.choices = {{.id = "s11_s21", .label = "S11, S21", .tag_value = "s11,s21"},
                      {.id = "s11", .label = "S11", .tag_value = "s11"},
                      {.id = "s21", .label = "S21", .tag_value = "s21"}};
    schema.parameters.push_back(std::move(select));
  }
  for(auto const &setting : tables.at(mode)) {
    if(available(setting)) {
      schema.parameters.push_back(parameter_for(setting));
    }
  }
  Parameter level = param("max_input_level", "Max input level", Type::real, "dBm", "device.max_input_level");
  level.access = Access::read;
  level.group = "amplitude";
  schema.parameters.push_back(std::move(level));
  schema.parameters.push_back(param("continuous", "Continuous", Type::boolean, "", "spectrum.continuous"));
  schema.parameters.push_back(info("info.model", "Model"));
  schema.parameters.push_back(info("info.serial", "Serial number"));
  schema.parameters.push_back(info("info.firmware", "Firmware"));
  schema.parameters.push_back(info("options", "Options"));
  add_used_groups(
      schema, std::array{Group{.id = "bandwidth", .label = "Bandwidth", .parent = ""}, Group{.id = "amplitude", .label = "Amplitude", .parent = ""},
                         Group{.id = "sweep", .label = "Sweep", .parent = ""}, Group{.id = "generator", .label = "Tracking generator", .parent = ""},
                         Group{.id = "calibration", .label = "Calibration", .parent = ""}, Group{.id = "audio", .label = "Audio", .parent = ""},
                         Group{.id = "setup", .label = "Setup", .parent = ""}});
  schema.actions.push_back(single_sweep_action("Starts one sweep; its frame comes from acquire."));
  schema.actions.push_back(action("preset", "Preset", "*RST: the instrument's own default setup.", "device.preset"));
  if(!measures_network()) {
    schema.actions.push_back(action("auto_tune", "Auto tune", "The instrument finds the strongest signal and sets itself up for it.", ""));
  }
  Stream swept;
  swept.id = measures_network() ? "s_parameters" : "spectrum";
  swept.label = measures_network() ? "S-parameters" : "Spectrum";
  swept.channels = channels();
  schema.streams.push_back(std::move(swept));
  return schema;
}

} // namespace rfbench::plugins::siglent
