// The driver of the librevna plugin: discovery without connecting, and the open of both address forms (librevna.md §1, §2b).

#include <algorithm>
#include <ranges>
#include <set>
#include <string>

#include "librevna_internal.hpp"
#include "rfbench/transport/tcp_socket.hpp"

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

constexpr std::string_view plugin_name = "librevna";

Error invalid(std::string message) { return Error{.code = Code::invalid_argument, .message = "librevna: " + std::move(message), .id = ""}; }

// The locator of an address of this plugin, nullopt for any other address or a faulty one.
std::optional<LibreVnaLocator> locator_of(std::string_view address) {
  auto const parsed = parse_address(address);
  if (!parsed.has_value() || parsed->plugin != plugin_name) {
    return std::nullopt;
  }
  auto const locator = parse_librevna_locator(parsed->locator);
  return locator.has_value() ? std::optional<LibreVnaLocator>{locator.value()} : std::nullopt;
}

std::string host_key(LibreVnaLocator const &locator) { return lower(locator.host) + ":" + std::to_string(locator.port); }

} // namespace

LibreVnaDriver::LibreVnaDriver() : gui_folders{default_gui_folders()} {}

LibreVnaDriver::LibreVnaDriver(std::vector<std::filesystem::path> gui_folders) : gui_folders{std::move(gui_folders)} {}

std::string_view LibreVnaDriver::name() const { return plugin_name; }

std::vector<Found> LibreVnaDriver::discover(DiscoveryContext const &context) {
  std::vector<Found> found;
  auto const is_open = [&](std::string const &address) { return std::ranges::contains(context.open, address); };
  if (find_gui(gui_folders).has_value()) {
    for (transport::UsbDevice const &usb : context.usb) {
      if (usb.vendor_id == usb_vendor_id && usb.product_id == usb_product_id && !usb.serial.empty()) {
        std::string const address = "librevna:" + usb.serial;
        found.push_back(Found{.address = address, .label = "LibreVNA " + usb.serial, .serial = usb.serial, .in_use = is_open(address)});
      }
    }
  }
  std::set<std::string> listed;
  for (std::string const &address : context.configured) {
    auto const locator = locator_of(address);
    if (locator.has_value() && locator->serial.empty() && listed.insert(host_key(locator.value())).second) {
      found.push_back(Found{.address = address,
                            .label = "LibreVNA-GUI " + locator->host + ":" + std::to_string(locator->port),
                            .serial = "",
                            .in_use = is_open(address)});
    }
  }
  return found;
}

Result<std::unique_ptr<Device>> LibreVnaDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto const parsed = parse_address(address);
  if (!parsed.has_value()) {
    return std::unexpected{parsed.error()};
  }
  if (parsed->plugin != plugin_name) {
    return std::unexpected{invalid("the address '" + std::string{address} + "' is not a librevna address")};
  }
  std::optional<std::string> record_path;
  for (auto const &[key, value] : parsed->options) {
    if (key != "record") {
      return std::unexpected{invalid("unknown option " + key)};
    }
    record_path = value.empty() ? (host.data_directory() / "session.jsonl").string() : value;
  }
  auto const locator = parse_librevna_locator(parsed->locator);
  if (!locator.has_value()) {
    return std::unexpected{locator.error()};
  }
  LibreVnaOptions options;
  std::unique_ptr<transport::ChildProcess> process;
  std::unique_ptr<transport::Stream> stream;
  if (locator->serial.empty()) {
    auto socket = transport::TcpSocket::connect(locator->host, locator->port, attach_timeout);
    if (!socket.has_value()) {
      return std::unexpected{to_device_error(socket.error())};
    }
    stream = std::make_unique<transport::TcpSocket>(std::move(socket.value()));
  } else {
    auto const program = find_gui(gui_folders);
    if (!program.has_value()) {
      return std::unexpected{program.error()};
    }
    auto started = start_private_gui(program.value(), locator->serial, host, progress);
    if (!started.has_value()) {
      return std::unexpected{started.error()};
    }
    process = std::move(started->process);
    stream = std::move(started->stream);
    options.private_folder = started->folder;
    options.serial = locator->serial;
  }
  if (record_path.has_value()) {
    auto recorded = transport::record(std::move(stream), record_path.value());
    if (!recorded.has_value()) {
      if (process != nullptr) {
        process->stop(gui_stop_grace);
      }
      process.reset();
      remove_private_folder(options.private_folder);
      return std::unexpected{to_device_error(recorded.error())};
    }
    stream = std::move(recorded.value());
  }
  return open_librevna(std::move(stream), std::move(process), host, progress, std::move(options));
}

Result<std::unique_ptr<Device>> open_librevna(std::unique_ptr<transport::Stream> stream, std::unique_ptr<transport::ChildProcess> gui, Host &host,
                                              Progress &progress, LibreVnaOptions options) {
  // The trace of the traffic goes outside a recording, so that the recorded bytes stay the ones the GUI sent.
  if (host.log_level() == Level::trace) {
    stream = transport::traced(std::move(stream), [&host](std::string line) { host.log(Level::trace, std::move(line)); });
  }
  auto device = std::make_unique<LibreVnaDevice>(std::move(stream), std::move(gui), host, std::move(options));
  if (auto const opened = device->open(progress); !opened.has_value()) {
    return std::unexpected{opened.error()};
  }
  return device;
}

} // namespace rfbench::plugins::librevna
