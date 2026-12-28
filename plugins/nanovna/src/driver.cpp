#include "nanovna_internal.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/transport/serial_port.hpp"
#include "rfbench/transport/usb_serial.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>

namespace rfbench::plugins::nanovna {

using namespace rfbench::device;

namespace {

constexpr std::string_view plugin_name = "nanovna";
constexpr std::uint16_t stm32_vendor = 0x0483;
constexpr std::uint16_t stm32_product = 0x5740;
constexpr std::uint16_t v2_vendor = 0x04b4;
constexpr std::uint16_t v2_product = 0x0008;
constexpr double least_limit_hz = 1e6;
constexpr unsigned baud_rate = 115200; // ignored by USB CDC

/** Nothing for any other port. The STM32 ID is the tinySA's too, so the product tells them apart. */
std::optional<Dialect> dialect_of(transport::UsbSerialPort const &port) {
  if(port.matches(stm32_vendor, stm32_product, "NanoVNA")) {
    return Dialect::shell;
  }
  return port.matches(v2_vendor, v2_product, "") ? std::optional{Dialect::registers} : std::nullopt;
}

std::string label_of(transport::UsbSerialPort const &port) { return port.product.empty() ? "NanoVNA V2" : port.product; }

/** The port a locator names, which may be a link to it. */
std::string port_path(std::string const &locator) {
  std::error_code ignored;
  return std::filesystem::weakly_canonical(locator, ignored).string();
}

/** The locator of a nanovna address; "" for any other. */
std::string locator_of(std::string const &address) {
  auto const parsed = parse_address(address);
  return parsed.has_value() && parsed->plugin == plugin_name ? port_path(parsed->locator) : std::string{};
}

} // namespace

std::string_view NanoVnaDriver::name() const { return plugin_name; }

std::vector<Found> NanoVnaDriver::discover(DiscoveryContext const &context) {
  std::vector<Found> found;
  for(transport::UsbSerialPort const &port : context.serial_ports) {
    if(!dialect_of(port).has_value()) {
      continue;
    }
    auto const configured = std::ranges::find(context.configured, port.path, locator_of);
    found.push_back(Found{.address = configured == context.configured.end() ? "nanovna:" + port.path : *configured,
                          .label = label_of(port),
                          .serial = "", // the same on every unit of a firmware
                          .in_use = std::ranges::contains(context.open, port.path, locator_of)});
  }
  return found;
}

Result<std::unique_ptr<Device>> NanoVnaDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto const parsed = parse_address(address);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  NanoVnaOptions options;
  std::optional<std::string> record_path;
  for(auto const &[key, value] : parsed->options) {
    if(key == "record") {
      record_path = value.empty() ? (host.data_directory() / "session.jsonl").string() : value;
    } else if(key == "max_frequency") {
      double limit = 0;
      auto const [end, error] = std::from_chars(value.data(), value.data() + value.size(), limit);
      if(error != std::errc{} || end != value.data() + value.size() || !std::isfinite(limit) || limit < least_limit_hz) {
        return failure(Code::invalid_argument, "max_frequency is a number of hertz, not '" + value + "'");
      }
      options.max_frequency_hz = limit;
    } else {
      return failure(Code::invalid_argument, "unknown option " + key);
    }
  }
  auto const ports = transport::list_usb_serial_ports();
  auto const port = std::ranges::find(ports, port_path(parsed->locator), &transport::UsbSerialPort::path);
  auto const dialect = port == ports.end() ? std::nullopt : dialect_of(*port);
  if(!dialect.has_value()) {
    return failure(Code::unsupported, parsed->locator + " is no port of a NanoVNA");
  }
  options.dialect = *dialect;
  options.product = label_of(*port);
  auto serial = transport::SerialPort::open(port->path, baud_rate);
  if(!serial.has_value()) {
    return std::unexpected(to_device_error(serial.error()));
  }
  std::unique_ptr<transport::Stream> stream = std::make_unique<transport::SerialPort>(std::move(*serial));
  if(record_path.has_value()) {
    auto recorded = transport::record(std::move(stream), *record_path);
    if(!recorded.has_value()) {
      return std::unexpected(to_device_error(recorded.error()));
    }
    stream = std::move(*recorded);
  }
  return open_nanovna(std::move(stream), options, host, progress);
}

} // namespace rfbench::plugins::nanovna
