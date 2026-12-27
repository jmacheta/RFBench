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

// The generic STM32 virtual COM port, shared with other boards, and the tinysa.org firmware's.
constexpr std::uint16_t stm32_vid = 0x0483;
constexpr std::uint16_t stm32_pid = 0x5740;
constexpr std::uint16_t tinysa_org_vid = 0x1781;
constexpr std::uint16_t tinysa_org_pid = 0x0a44;

constexpr unsigned baud_rate = 115200; // ignored by USB CDC

// Symlinks resolved; "" when the path cannot be.
std::string canonical_port_path(std::string_view locator) {
  std::error_code ec;
  std::filesystem::path path{locator};
  // weakly_canonical leaves a link whose target is missing unresolved.
  if(std::filesystem::is_symlink(path, ec)) {
    auto const target = std::filesystem::read_symlink(path, ec);
    path = target.is_absolute() ? target : path.parent_path() / target;
  }
  auto const resolved = std::filesystem::weakly_canonical(path, ec);
  return ec ? std::string{} : resolved.string();
}

bool is_tinysa(transport::UsbSerialPort const &port) {
  return port.matches(stm32_vid, stm32_pid, "tinySA") || port.matches(tinysa_org_vid, tinysa_org_pid, "tinySA");
}

/** Empty under the STM32 ID: there it is 400 on every unit. */
std::string tinysa_serial(transport::UsbSerialPort const &port) { return port.vendor_id == tinysa_org_vid ? port.serial : ""; }

} // namespace

Result<std::unique_ptr<Device>> TinySaDevice::open_device(std::unique_ptr<Stream> stream, Host &host, Progress &progress, TinySaOptions options) {
  // The trace goes outside a recording, so that the recorded bytes stay the ones the device sent.
  if(host.log_level() == Level::trace) {
    stream = transport::traced(std::move(stream), [&host](std::string line) { host.log(Level::trace, std::move(line)); });
  }
  auto device = std::make_unique<TinySaDevice>(std::move(stream));
  device->options = options;

  if(auto const synced = device->sync_input(progress); !synced.has_value()) {
    return std::unexpected(synced.error());
  }

  // First, as it waits for a scan of an earlier session: the shell answers `version` and `info` while that one still prints.
  auto const sweep = device->ask("sweep", progress, scan_wait); // `<start> <stop> <points>`
  if(!sweep.has_value()) {
    return std::unexpected(sweep.error());
  }
  auto const window = parse_window(value_line(*sweep));
  if(!window.has_value()) {
    return std::unexpected(device_error("the sweep reply is not '<start> <stop> <points>': '" + std::string{value_line(*sweep)} + "'"));
  }
  device->start_hz = (*window)[0];
  device->stop_hz = (*window)[1];
  device->points = static_cast<std::int64_t>((*window)[2]);

  auto const version = device->ask("version", progress);
  if(!version.has_value()) {
    return std::unexpected(version.error());
  }
  std::string const version_first = first_line(*version);
  if(!version_first.starts_with("tinySA4_") && !version_first.starts_with("tinySA_")) {
    return std::unexpected(Error{.code = Code::unsupported, .message = "tinysa: unknown model, version answered '" + version_first + "'", .id = ""});
  }
  Model model = version_first.starts_with("tinySA4_") ? Model::ultra_other : Model::basic;
  auto const info = device->ask("info", progress);
  if(!info.has_value()) {
    return std::unexpected(info.error());
  }
  std::string const info_first = first_line(*info);
  if(model == Model::ultra_other && info_first.contains("ZS407")) {
    model = Model::ultra_zs407;
  }
  device->model = model;
  device->device_label = info_first + " (" + version_first + ")";
  device->current_schema = device->build_schema();

  // The open sends no state-changing command; the acquisition sends the mode it needs.

  auto const rbw = device->ask("rbw", progress);
  if(!rbw.has_value()) {
    return std::unexpected(rbw.error());
  }
  device->rbw_hz = parse_with_unit(value_line(*rbw)).value_or(0); // the auto state is not reported

  auto const attenuate = device->ask("attenuate", progress);
  if(!attenuate.has_value()) {
    return std::unexpected(attenuate.error());
  }
  device->attenuation_db = parse_with_unit(value_line(*attenuate)).value_or(0);

  auto const sweeptime = device->ask("sweeptime", progress);
  if(!sweeptime.has_value()) {
    return std::unexpected(sweeptime.error());
  }
  device->sweep_time_s = parse_with_unit(value_line(*sweeptime)).value_or(0);

  auto const trace = device->ask("trace", progress);
  if(!trace.has_value()) {
    return std::unexpected(trace.error());
  }
  auto const display = parse_trace(first_line(*trace));
  if(!display.has_value()) {
    return std::unexpected(device_error("the trace reply is not '<n>: dBm <reflevel> <scale>': '" + first_line(*trace) + "'"));
  }
  device->ref_level_dbm = (*display)[0];
  device->scale_db_per_div = (*display)[1];

  auto const vbat = device->ask("vbat", progress);
  if(!vbat.has_value()) {
    return std::unexpected(vbat.error());
  }
  device->battery_v = parse_with_unit(value_line(*vbat)).value_or(0);
  device->last_vbat = std::chrono::steady_clock::now();

  auto const status = device->ask("status", progress);
  if(!status.has_value()) {
    return std::unexpected(status.error());
  }
  device->status = std::string{trim(*status)};

  host.log(Level::info, "tinysa: opened " + device->device_label);
  return device;
}

Result<std::unique_ptr<Device>> open_tinysa(std::unique_ptr<Stream> stream, Host &host, Progress &progress, TinySaOptions options) {
  return TinySaDevice::open_device(std::move(stream), host, progress, options);
}

std::string_view TinySaDriver::name() const { return "tinysa"; }

std::vector<Found> TinySaDriver::discover(DiscoveryContext const &context) {
  std::vector<transport::UsbSerialPort> ports;
  for(transport::UsbSerialPort const &port : context.serial_ports) {
    if(is_tinysa(port)) {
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
  for(auto const &address : context.configured) { // a configured address is listed under itself, the port not again under its path
    auto const parsed = parse_address(address);
    if(!parsed.has_value() || parsed->plugin != "tinysa") {
      continue;
    }
    auto const path = canonical_port_path(parsed->locator);
    for(auto const &[entry_index, port] : enumerate(ports)) {
      auto const index = static_cast<std::size_t>(entry_index);
      if(!listed[index] && port.path == path) {
        listed[index] = true;
        found.push_back(Found{.address = address, .label = port.product, .serial = tinysa_serial(port), .in_use = in_use(port.path)});
        break;
      }
    }
  }
  for(auto const &[entry_index, port] : enumerate(ports)) {
    auto const index = static_cast<std::size_t>(entry_index);
    if(!listed[index]) {
      found.push_back(Found{.address = "tinysa:" + port.path, .label = port.product, .serial = tinysa_serial(port), .in_use = in_use(port.path)});
    }
  }
  return found;
}

Result<std::unique_ptr<Device>> TinySaDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto parsed = parse_address(address);
  if(!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  std::optional<std::string> record_path;
  for(auto const &[key, value] : parsed->options) {
    if(key != "record") {
      return std::unexpected(Error{.code = Code::invalid_argument, .message = "tinysa: unknown option " + key, .id = ""});
    }
    record_path = value.empty() ? (host.data_directory() / "session.jsonl").string() : value;
  }

  auto ports = transport::list_usb_serial_ports();        // the tty is checked against the known USB identities before anything is opened
  auto const path = canonical_port_path(parsed->locator); // the locator may be a symlink to the port
  auto const port = std::ranges::find(ports, path, &transport::UsbSerialPort::path);
  if(port == ports.end()) {
    return std::unexpected(Error{.code = Code::unsupported, .message = "tinysa: " + parsed->locator + " is no USB serial port", .id = ""});
  }
  if(!is_tinysa(*port)) {
    return std::unexpected(
        Error{.code = Code::unsupported, .message = "tinysa: " + parsed->locator + " answers '" + port->product + "', no tinySA", .id = ""});
  }

  auto serial = transport::SerialPort::open(port->path, baud_rate);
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
  return open_tinysa(std::move(stream), host, progress);
}

} // namespace rfbench::plugins::tinysa
