// The discovery and the open seam of the librecal plugin: the module is found by its USB identity and addressed by its
// serial number, which holds when the tty name changes.

#include "librecal_internal.hpp"

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "rfbench/transport/serial_port.hpp"
#include "rfbench/transport/usb_serial.hpp"

namespace rfbench::plugins::librecal {

using namespace rfbench::device;
using transport::Stream;

namespace {

constexpr std::uint16_t product_id = 0x4122;
constexpr std::uint16_t pid_codes_vid = 0x1209;
constexpr std::uint16_t stm32_vid = 0x0483;
constexpr std::string_view product = "LibreCAL";
constexpr unsigned baud_rate = 115200; // the value is ignored by USB CDC

bool is_librecal(transport::UsbSerialPort const &port) {
  return (port.vendor_id == pid_codes_vid || port.vendor_id == stm32_vid) && port.product_id == product_id && port.product == product;
}

// A discovery's probe holds a free port for a moment, and an open that met it would find the port busy: one at a time.
std::mutex port_mutex; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables): the ports are the machine's

transport::Result<transport::SerialPort> open_port(std::string const &path) {
  std::scoped_lock const lock{port_mutex};
  return transport::SerialPort::open(path, baud_rate);
}

// Whether another program holds the port. It refuses at its lock, before a setting is touched; a free port is closed again.
bool is_held(std::string const &path) {
  std::scoped_lock const lock{port_mutex};
  auto const probe = transport::SerialPort::open(path, baud_rate);
  return !probe.has_value() && probe.error().status == transport::Status::in_use;
}

} // namespace

Result<std::unique_ptr<Device>> open_librecal(std::unique_ptr<Stream> stream, Host &host, Progress &progress) {
  // The trace of the traffic goes outside a recording, so that the recorded bytes stay the ones the device sent.
  if(host.log_level() == Level::trace) {
    stream = transport::traced(std::move(stream), [&host](std::string text) { host.log(Level::trace, std::move(text)); });
  }
  auto device = std::make_unique<LibreCalDevice>(std::move(stream));
  if(auto const opened = device->open(host, progress); !opened.has_value()) {
    return std::unexpected(opened.error());
  }
  return device;
}

std::string_view LibreCalDriver::name() const { return "librecal"; }

std::vector<Found> LibreCalDriver::discover(DiscoveryContext const &context) {
  std::vector<Found> found;
  for(transport::UsbSerialPort const &port : context.serial_ports) {
    if(!is_librecal(port)) {
      continue;
    }
    bool in_use = std::ranges::any_of(context.open, [&](std::string const &address) {
      auto const parsed = parse_address(address);
      return parsed.has_value() && parsed->plugin == "librecal" && parsed->locator == port.serial;
    });
    in_use = in_use || is_held(port.path);
    found.push_back(
        Found{.address = "librecal:" + port.serial, .label = port.product, .serial = port.serial, .in_use = in_use, .role = "calibration_module"});
  }
  return found;
}

Result<std::unique_ptr<Device>> LibreCalDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto const parsed = parse_address(address);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  std::optional<std::string> record_path;
  for(auto const &[key, value] : parsed->options) {
    if(key != "record") {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "librecal: unknown option " + key, .id = ""});
    }
    record_path = value.empty() ? (host.data_directory() / "session.jsonl").string() : value;
  }
  auto const ports = transport::list_usb_serial_ports();
  auto const port =
      std::ranges::find_if(ports, [&](transport::UsbSerialPort const &entry) { return is_librecal(entry) && entry.serial == parsed->locator; });
  if(port == ports.end()) {
    return std::unexpected(Error{.code = Code::unsupported, .message = "librecal: no LibreCAL with serial " + parsed->locator, .id = ""});
  }
  auto serial = open_port(port->path);
  if(!serial.has_value()) {
    return std::unexpected(to_device_error(serial.error()));
  }
  std::unique_ptr<Stream> stream = std::make_unique<transport::SerialPort>(std::move(*serial));
  if(record_path.has_value()) {
    auto recorded = transport::record(std::move(stream), *record_path);
    if(!recorded.has_value()) {
      return std::unexpected(to_device_error(recorded.error()));
    }
    stream = std::move(*recorded);
  }
  return open_librecal(std::move(stream), host, progress);
}

} // namespace rfbench::plugins::librecal
