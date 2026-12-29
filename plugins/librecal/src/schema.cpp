#include "librecal_internal.hpp"

#include "rfbench/device/helpers.hpp"

#include <string>
#include <utility>

namespace rfbench::plugins::librecal {

using namespace rfbench::device;

namespace {

// The shared builder with the group and the description.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the texts are literals at every call
Parameter grouped(std::string_view id, std::string_view label, std::string description, Type type, std::string tag, std::string group,
                  std::string unit = {}) {
  Parameter parameter = described(param(id, label, type, std::move(unit), std::move(tag)), std::move(description));
  parameter.group = std::move(group);
  return parameter;
}

} // namespace

Schema build_schema(std::string label, std::size_t ports, std::vector<std::string> const &sets) {
  Schema schema;
  schema.device_label = std::move(label);
  schema.groups = {{.id = "ports", .label = "Ports", .parent = ""},
                   {.id = "coefficients", .label = "Coefficients", .parent = ""},
                   {.id = "temperature", .label = "Temperature", .parent = ""}};
  std::vector<Choice> const alone{{.id = "none", .label = "None", .tag_value = ""},
                                  {.id = "open", .label = "Open", .tag_value = ""},
                                  {.id = "short", .label = "Short", .tag_value = ""},
                                  {.id = "load", .label = "Load", .tag_value = ""}};
  auto every =
      grouped("ports.standard", "All ports", "Switches every port to one standard; no value while the ports differ.", Type::choice, "", "ports");
  every.choices = alone;
  schema.parameters.push_back(std::move(every));
  for(auto const port : iota(std::size_t{1}, ports + 1)) {
    std::string const number = std::to_string(port);
    auto standard =
        grouped("port[" + number + "].standard", "Port " + number,
                "The standard switched to port " + number + "; a through also switches its other port.", Type::choice, "ecal.port_standard", "ports");
    standard.choices = alone;
    standard.default_value = Value{std::string{"none"}};
    for(auto const other : iota(std::size_t{1}, ports + 1)) {
      if(other != port) {
        standard.choices.push_back({.id = "through" + std::to_string(other), .label = "Through to port " + std::to_string(other), .tag_value = ""});
      }
    }
    schema.parameters.push_back(std::move(standard));
  }
  auto const add_read = [&schema](Parameter parameter) {
    parameter.access = Access::read;
    schema.parameters.push_back(std::move(parameter));
  };
  auto set = grouped("coefficients.set", "Coefficient set", "The set of stored coefficients the tables are read from.", Type::choice,
                     "ecal.coefficient_set", "coefficients");
  for(auto const &name : sets) {
    set.choices.push_back({.id = name, .label = name, .tag_value = ""});
  }
  schema.parameters.push_back(std::move(set));

  auto const table = [&add_read](std::string const &id, std::string const &label, std::vector<std::string> columns) {
    auto entry = grouped("coefficients." + id, label, "The stored S-parameters of this standard; read when asked for by id.", Type::table,
                         "ecal.coefficients", "coefficients");
    entry.columns = std::move(columns);
    add_read(std::move(entry));
  };
  for(auto const port : iota(std::size_t{1}, ports + 1)) {
    std::string const number = std::to_string(port);
    for(auto const &[key, name] : {std::pair{"open", "open"}, std::pair{"short", "short"}, std::pair{"load", "load"}}) {
      table("p" + number + "_" + key, "Port " + number + " " + name, {"frequency", "s11_re", "s11_im"});
    }
  }
  for(auto const first : iota(std::size_t{1}, ports + 1)) {
    for(auto const second : iota(first + 1, ports + 1)) {
      table("p" + std::to_string(first) + std::to_string(second) + "_through", "Through " + std::to_string(first) + "-" + std::to_string(second),
            {"frequency", "s11_re", "s11_im", "s21_re", "s21_im", "s12_re", "s12_im", "s22_re", "s22_im"});
    }
  }
  add_read(grouped("temperature", "Temperature", "The temperature of the standards.", Type::real, "ecal.temperature", "temperature", "°C"));
  add_read(grouped("temperature.stable", "Temperature stable", "The temperature has held its target for a minute; the coefficients are valid then.",
                   Type::boolean, "ecal.stable", "temperature"));
  add_read(grouped("heater.power", "Heater power", "The power of the heater.", Type::real, "", "temperature", "W"));
  for(Parameter &parameter : schema.parameters) {
    parameter.advanced = parameter.group == "temperature";
  }
  return schema;
}

} // namespace rfbench::plugins::librecal
