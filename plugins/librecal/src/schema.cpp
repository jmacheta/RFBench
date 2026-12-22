// The schema of the LibreCAL: a standard per port, the temperature control's state and the coefficient tables.

#include "librecal_internal.hpp"

#include <string>
#include <utility>

namespace rfbench::plugins::librecal {

using namespace rfbench::device;

namespace {

Parameter param(Id id, std::string label, std::string description, Type type, Access access, std::string unit, std::string tag,
                std::string group) {
  Parameter parameter;
  parameter.id = std::move(id);
  parameter.label = std::move(label);
  parameter.description = std::move(description);
  parameter.type = type;
  parameter.access = access;
  parameter.unit = std::move(unit);
  parameter.tag = std::move(tag);
  parameter.group = std::move(group);
  return parameter;
}

} // namespace

Schema build_schema(std::string label, std::size_t ports, std::vector<std::string> const &sets) {
  Schema schema;
  schema.device_label = std::move(label);
  schema.groups = {{.id = "ports", .label = "Ports", .parent = ""},
                   {.id = "temperature", .label = "Temperature", .parent = ""},
                   {.id = "coefficients", .label = "Coefficients", .parent = ""}};
  for (auto const port : iota(std::size_t{1}, ports + 1)) {
    std::string const number = std::to_string(port);
    auto standard = param("port[" + number + "].standard", "Port " + number,
                          "The standard switched to port " + number + "; a through also switches its other port.", Type::choice,
                          Access::read_write, "", "ecal.port_standard", "ports");
    standard.choices = {{.id = "none", .label = "None", .tag_value = ""},
                        {.id = "open", .label = "Open", .tag_value = ""},
                        {.id = "short", .label = "Short", .tag_value = ""},
                        {.id = "load", .label = "Load", .tag_value = ""}};
    for (auto const other : iota(std::size_t{1}, ports + 1)) {
      if (other != port) {
        standard.choices.push_back(
            {.id = "through" + std::to_string(other), .label = "Through to port " + std::to_string(other), .tag_value = ""});
      }
    }
    schema.parameters.push_back(std::move(standard));
  }
  schema.parameters.push_back(param("temperature", "Temperature", "The temperature of the standards.", Type::real, Access::read,
                                    "°C", "", "temperature"));
  schema.parameters.push_back(param("temperature.stable", "Temperature stable",
                                    "The temperature has held its target for a minute; the coefficients are valid then.",
                                    Type::boolean, Access::read, "", "ecal.stable", "temperature"));
  schema.parameters.push_back(
      param("heater.power", "Heater power", "The power of the heater.", Type::real, Access::read, "W", "", "temperature"));
  auto set = param("coefficients.set", "Coefficient set", "The set of stored coefficients the tables are read from.",
                   Type::choice, Access::read_write, "", "ecal.coefficient_set", "coefficients");
  for (auto const &name : sets) {
    set.choices.push_back({.id = name, .label = name, .tag_value = ""});
  }
  schema.parameters.push_back(std::move(set));

  auto const table = [&schema](std::string const &id, std::string const &label, std::vector<std::string> columns) {
    auto entry = param("coefficients." + id, label, "The stored S-parameters of this standard; read when asked for by id.",
                       Type::table, Access::read, "", "ecal.coefficients", "coefficients");
    entry.columns = std::move(columns);
    schema.parameters.push_back(std::move(entry));
  };
  for (auto const port : iota(std::size_t{1}, ports + 1)) {
    std::string const number = std::to_string(port);
    for (auto const &[key, name] : {std::pair{"open", "open"}, std::pair{"short", "short"}, std::pair{"load", "load"}}) {
      table("p" + number + "_" + key, "Port " + number + " " + name, {"frequency", "s11_re", "s11_im"});
    }
  }
  for (auto const first : iota(std::size_t{1}, ports + 1)) {
    for (auto const second : iota(first + 1, ports + 1)) {
      table("p" + std::to_string(first) + std::to_string(second) + "_through",
            "Through " + std::to_string(first) + "-" + std::to_string(second),
            {"frequency", "s11_re", "s11_im", "s21_re", "s21_im", "s12_re", "s12_im", "s22_re", "s22_im"});
    }
  }
  return schema;
}

} // namespace rfbench::plugins::librecal
