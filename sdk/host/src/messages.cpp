#include "messages.hpp"

#include <chrono>
#include <string>
#include <utility>

namespace rfbench::host {
namespace {

using nlohmann::json;

template <class Port> json usb_fields(Port const &port) {
  return {{"vendor", port.vendor_id},
          {"product_id", port.product_id},
          {"serial", port.serial},
          {"product", port.product},
          {"manufacturer", port.manufacturer}};
}

template <class Port> Port usb_from(json const &object) {
  Port port;
  port.vendor_id = object.at("vendor").get<std::uint16_t>();
  port.product_id = object.at("product_id").get<std::uint16_t>();
  port.serial = object.at("serial").get<std::string>();
  port.product = object.at("product").get<std::string>();
  port.manufacturer = object.at("manufacturer").get<std::string>();
  return port;
}

template <class T> T value_or_throw(device::Result<T> result) {
  if(!result.has_value()) {
    throw Malformed{result.error().message};
  }
  return std::move(*result);
}

} // namespace

device::Error error_from_json(json const &object) {
  std::string const name = object.at("code").get<std::string>();
  return device::Error{.code = device::code_from_name(name).value_or(device::Code::device_error),
                       .message = object.at("message").get<std::string>(),
                       .id = object.value("target", "")};
}

json context_to_json(device::DiscoveryContext const &context) {
  json serial_ports = json::array();
  for(auto const &port : context.serial_ports) {
    json entry = usb_fields(port);
    entry["path"] = port.path;
    serial_ports.push_back(std::move(entry));
  }
  json usb = json::array();
  for(auto const &item : context.usb) {
    usb.push_back(usb_fields(item));
  }
  auto const left = std::chrono::duration_cast<std::chrono::milliseconds>(context.deadline - std::chrono::steady_clock::now());
  return json{{"serial_ports", std::move(serial_ports)},
              {"usb", std::move(usb)},
              {"configured", context.configured},
              {"open", context.open},
              {"ms", left.count()}};
}

device::DiscoveryContext context_from_json(json const &object) {
  device::DiscoveryContext context;
  for(auto const &entry : object.at("serial_ports")) {
    auto port = usb_from<transport::UsbSerialPort>(entry);
    port.path = entry.at("path").get<std::string>();
    context.serial_ports.push_back(std::move(port));
  }
  for(auto const &entry : object.at("usb")) {
    context.usb.push_back(usb_from<transport::UsbDevice>(entry));
  }
  context.configured = object.at("configured").get<std::vector<std::string>>();
  context.open = object.at("open").get<std::vector<std::string>>();
  context.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{object.at("ms").get<std::int64_t>()};
  return context;
}

json found_to_json(std::vector<device::Found> const &found) {
  json list = json::array();
  for(auto const &item : found) {
    list.push_back({{"address", item.address}, {"label", item.label}, {"serial", item.serial}, {"in_use", item.in_use}, {"role", item.role}});
  }
  return list;
}

std::vector<device::Found> found_from_json(json const &list) {
  std::vector<device::Found> found;
  for(auto const &item : list) {
    found.push_back({.address = item.at("address").get<std::string>(),
                     .label = item.at("label").get<std::string>(),
                     .serial = item.at("serial").get<std::string>(),
                     .in_use = item.at("in_use").get<bool>(),
                     .role = item.value("role", "")});
  }
  return found;
}

json report_to_json(device::WriteReport const &report) {
  json results = json::array();
  for(auto const &result : report.results) {
    results.push_back(
        {{"id", result.id}, {"outcome", static_cast<int>(result.outcome)}, {"value", device::to_json(result.value)}, {"message", result.message}});
  }
  return {{"results", std::move(results)},
          {"changed", device::to_json(report.changed)},
          {"sequence", report.settings_sequence},
          {"schema_changed", report.schema_changed}};
}

device::WriteReport report_from_json(json const &object, std::function<std::span<device::Parameter const>(bool)> const &parameters) {
  device::WriteReport report;
  report.settings_sequence = object.at("sequence").get<std::uint64_t>();
  report.schema_changed = object.at("schema_changed").get<bool>();
  auto const types = parameters(report.schema_changed);
  for(auto const &entry : object.at("results")) {
    auto const id = entry.at("id").get<std::string>();
    auto values = value_or_throw(device::values_from_json(json{{id, entry.at("value")}}, types));
    report.results.push_back({.id = id,
                              .outcome = enum_from(entry.at("outcome"), device::Outcome::rejected),
                              .value = std::move(values.front().second),
                              .message = entry.at("message").get<std::string>()});
  }
  report.changed = value_or_throw(device::values_from_json(object.at("changed"), types));
  return report;
}

} // namespace rfbench::host
