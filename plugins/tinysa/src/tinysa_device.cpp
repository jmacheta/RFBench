// The device and the discovery seam of the tinySA plugin (doc/plugins/tinysa.md §1, §2b): the open sequence that reads
// the device's settings and sends only the safety and required commands, and the driver that finds and opens the ports.

#include "tinysa_internal.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "rfbench/transport/serial_port.hpp"
#include "rfbench/transport/usb_serial.hpp"

namespace rfbench::plugins::tinysa {

using namespace rfbench::device;
using transport::Stream;

namespace {

// The USB identities of §1: the generic STM32 virtual COM port, shared with other boards, and the tinysa.org firmware's.
constexpr std::uint16_t stm32_vid = 0x0483;
constexpr std::uint16_t stm32_pid = 0x5740;
constexpr std::uint16_t tinysa_org_vid = 0x1781;
constexpr std::uint16_t tinysa_org_pid = 0x0a44;

constexpr unsigned baud_rate = 115200; // the value is ignored by USB CDC (§1)

// The tty path the locator names with symlinks resolved; "" when the path cannot be resolved (tinysa.md §1).
std::string canonical_port_path(std::string_view locator) {
  std::error_code ec;
  std::filesystem::path path{locator};
  // One link is read by hand: weakly_canonical leaves a link whose target is missing unresolved (§1).
  if (std::filesystem::is_symlink(path, ec)) {
    auto const target = std::filesystem::read_symlink(path, ec);
    path = target.is_absolute() ? target : path.parent_path() / target;
  }
  auto const resolved = std::filesystem::weakly_canonical(path, ec);
  return ec ? std::string{} : resolved.string();
}

/**
 * Tells whether a USB serial port is a tinySA (§1).
 *
 * @param port the port as sysfs describes it
 *
 * @return true for the generic STM32 ID or the tinysa.org ID, each with a product name starting "tinySA"
 */
bool is_tinysa(transport::UsbSerialPort const &port) {
  return port.matches(stm32_vid, stm32_pid, "tinySA") || port.matches(tinysa_org_vid, tinysa_org_pid, "tinySA");
}

/**
 * The serial number discovery reports (§1).
 *
 * @param port a tinySA port
 *
 * @return the USB serial under the tinysa.org ID, empty under the STM32 ID (there it is 400 on every unit)
 */
std::string tinysa_serial(transport::UsbSerialPort const &port) {
  return port.vendor_id == tinysa_org_vid ? port.serial : "";
}

} // namespace

Result<std::unique_ptr<Device>> TinySaDevice::open_device(std::unique_ptr<Stream> stream, Host &host, Progress &progress) {
  // The trace of the traffic goes outside a recording, so that the recorded bytes stay the ones the device sent.
  if (host.log_level() == Level::trace) {
    stream = transport::traced(std::move(stream), [&host](std::string line) { host.log(Level::trace, std::move(line)); });
  }
  auto device = std::make_unique<TinySaDevice>(std::move(stream));

  if (auto const synced = device->sync_input(progress); !synced.has_value()) {
    return std::unexpected(synced.error());
  }

  auto const version = device->ask("version", progress); // §2b: version and info pick the model (§2a)
  if (!version.has_value()) {
    return std::unexpected(version.error());
  }
  const std::string version_first = first_line(*version);
  if (!version_first.starts_with("tinySA4_") && !version_first.starts_with("tinySA_")) {
    return std::unexpected(
        Error{.code = Code::unsupported, .message = "tinysa: unknown model, version answered '" + version_first + "'", .id = ""});
  }
  Model model = version_first.starts_with("tinySA4_") ? Model::ultra_other : Model::basic;
  auto const info = device->ask("info", progress);
  if (!info.has_value()) {
    return std::unexpected(info.error());
  }
  const std::string info_first = first_line(*info);
  if (model == Model::ultra_other && info_first.contains("ZS407")) {
    model = Model::ultra_zs407;
  }
  device->model = model;
  device->device_label = info_first + " (" + version_first + ")"; // §2b: info line and firmware version
  device->current_schema = device->build_schema();

  // The two commands the open sends (tinysa.md §2b): `output off` is the bench safety rule (the generator stays off,
  // hardware_bench.md rule 2), and `mode low input` is the mode the plugin cannot work without — the device cannot scan
  // in another mode and prints no mode to read (bare `mode` answers its usage, bench 2026-12-12); it is a no-op in the
  // low input and switches an RF output path off. The RBW, attenuation, LNA and spur settings are read, not reset.
  for (auto const *command : {"output off", "mode low input"}) {
    if (auto const body = device->ask(command, progress); !body.has_value()) {
      return std::unexpected(body.error());
    }
  }

  auto const sweep = device->ask("sweep", progress); // `<start> <stop> <points>` for the window (§2b)
  if (!sweep.has_value()) {
    return std::unexpected(sweep.error());
  }
  auto const window = parse_window(value_line(*sweep));
  if (!window.has_value()) {
    return std::unexpected(
        device_error("the sweep reply is not '<start> <stop> <points>': '" + std::string{value_line(*sweep)} + "'"));
  }
  device->start_hz = (*window)[0];
  device->stop_hz = (*window)[1];
  device->points = static_cast<std::int64_t>((*window)[2]);

  auto const rbw = device->ask("rbw", progress); // the values of §2b's open sequence
  if (!rbw.has_value()) {
    return std::unexpected(rbw.error());
  }
  device->rbw_hz = parse_with_unit(value_line(*rbw)).value_or(0); // the resolved RBW; the auto state is no copy's value (§3)

  auto const attenuate = device->ask("attenuate", progress);
  if (!attenuate.has_value()) {
    return std::unexpected(attenuate.error());
  }
  device->attenuation_db = parse_with_unit(value_line(*attenuate)).value_or(0);

  auto const sweeptime = device->ask("sweeptime", progress);
  if (!sweeptime.has_value()) {
    return std::unexpected(sweeptime.error());
  }
  device->sweep_time_s = parse_with_unit(value_line(*sweeptime)).value_or(0);

  auto const trace = device->ask("trace", progress); // the reference level and the display range (§2b)
  if (!trace.has_value()) {
    return std::unexpected(trace.error());
  }
  auto const display = parse_trace(value_line(*trace));
  if (!display.has_value()) {
    return std::unexpected(device_error("the trace reply is not '<n>: dBm <reflevel> <scale>': '" +
                                        std::string{value_line(*trace)} + "'"));
  }
  device->ref_level_dbm = (*display)[0];
  device->scale_db_per_div = (*display)[1];

  auto const vbat = device->ask("vbat", progress);
  if (!vbat.has_value()) {
    return std::unexpected(vbat.error());
  }
  device->battery_v = parse_with_unit(value_line(*vbat)).value_or(0);
  device->last_vbat = std::chrono::steady_clock::now();

  auto const status = device->ask("status", progress);
  if (!status.has_value()) {
    return std::unexpected(status.error());
  }
  device->status = std::string{trim(*status)};

  host.log(Level::info, "tinysa: opened " + device->device_label);
  return device;
}

Result<std::unique_ptr<Device>> open_tinysa(std::unique_ptr<Stream> stream, Host &host, Progress &progress) {
  return TinySaDevice::open_device(std::move(stream), host, progress);
}

std::string_view TinySaDriver::name() const { return "tinysa"; }

std::vector<Found> TinySaDriver::discover(DiscoveryContext const &context) {
  std::vector<transport::UsbSerialPort> ports;
  for (transport::UsbSerialPort const &port : context.serial_ports) {
    if (is_tinysa(port)) {
      ports.push_back(port);
    }
  }
  auto const in_use = [&](std::string const &port_path) {
    return std::ranges::any_of(context.open, [&](std::string const &address) {
      auto const parsed = parse_address(address);
      return parsed.has_value() && parsed->plugin == "tinysa" && canonical_port_path(parsed->locator) == port_path;
    });
  };
  std::vector<bool> listed(ports.size(), false);
  std::vector<Found> found;
  for (auto const &address : context.configured) { // a configured address is listed under itself, the port not again under its path (§1)
    auto const parsed = parse_address(address);
    if (!parsed.has_value() || parsed->plugin != "tinysa") {
      continue;
    }
    auto const path = canonical_port_path(parsed->locator);
    for (auto const &[entry_index, port] : enumerate(ports)) {
      auto const index = static_cast<std::size_t>(entry_index); // the enumerate index is signed; the list is indexed unsigned
      if (!listed[index] && port.path == path) {
        listed[index] = true;
        found.push_back(Found{.address = address, .label = port.product, .serial = tinysa_serial(port), .in_use = in_use(port.path)});
        break;
      }
    }
  }
  for (auto const &[entry_index, port] : enumerate(ports)) {
    auto const index = static_cast<std::size_t>(entry_index);
    if (!listed[index]) {
      found.push_back(Found{.address = "tinysa:" + port.path, .label = port.product, .serial = tinysa_serial(port),
                            .in_use = in_use(port.path)});
    }
  }
  return found;
}

Result<std::unique_ptr<Device>> TinySaDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto parsed = parse_address(address);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  std::optional<std::string> record_path;
  for (auto const &[key, value] : parsed->options) {
    if (key != "record") {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "tinysa: unknown option " + key, .id = ""});
    }
    record_path = value.empty() ? (host.data_directory() / "session.jsonl").string() : value; // §10
  }

  auto ports = transport::list_usb_serial_ports(); // §2b: open checks the tty against §1 before it opens anything
  auto const path = canonical_port_path(parsed->locator); // the locator may be a symlink to the port (§1)
  const auto port = std::ranges::find(ports, path, &transport::UsbSerialPort::path);
  if (port == ports.end()) {
    return std::unexpected(Error{.code = Code::unsupported, .message = "tinysa: " + parsed->locator + " is no USB serial port", .id = ""});
  }
  if (!is_tinysa(*port)) {
    return std::unexpected(
        Error{.code = Code::unsupported, .message = "tinysa: " + parsed->locator + " answers '" + port->product + "', no tinySA", .id = ""});
  }

  auto serial = transport::SerialPort::open(port->path, baud_rate); // 115200 is ignored by USB CDC (§1)
  if (!serial.has_value()) {
    return std::unexpected(to_device_error(serial.error()));
  }
  std::unique_ptr<Stream> stream = std::make_unique<transport::SerialPort>(std::move(*serial));
  if (record_path.has_value()) {
    auto recorded = transport::record(std::move(stream), *record_path);
    if (!recorded.has_value()) {
      return std::unexpected(to_device_error(recorded.error()));
    }
    stream = std::move(*recorded);
  }
  return open_tinysa(std::move(stream), host, progress);
}

} // namespace rfbench::plugins::tinysa