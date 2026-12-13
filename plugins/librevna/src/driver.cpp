// The driver of the librevna plugin: discovery without connecting, and the open of the one address form
// (librevna.md §1, §2b).

#include "librevna_internal.hpp"
#include "link.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

constexpr std::string_view plugin_name = "librevna";

} // namespace

std::string_view LibreVnaDriver::name() const { return plugin_name; }

std::vector<Found> LibreVnaDriver::discover(DiscoveryContext const &context) {
  std::vector<Found> found;
  std::set<std::string> listed;
  for (transport::UsbDevice const &usb : context.usb) {
    // Discovery lists the LibreVNA (1209:4121) only, never the LibreCAL (1209:4122), and opens nothing (device model §10).
    if (usb.vendor_id != usb_vendor_id || usb.product_id != usb_product_id || usb.serial.empty() || !listed.insert(usb.serial).second) {
      continue;
    }
    std::string const address = "librevna:" + usb.serial;
    found.push_back(Found{.address = address,
                          .label = "LibreVNA " + usb.serial,
                          .serial = usb.serial,
                          .in_use = std::ranges::contains(context.open, address)});
  }
  // A configured address is listed only through the bus match above: its serial on the bus is the check, and a listed
  // address is never duplicated (librevna.md §1).
  return found;
}

Result<std::unique_ptr<Device>> LibreVnaDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto const parsed = parse_address(address);
  if (!parsed.has_value()) {
    return std::unexpected{parsed.error()};
  }
  if (parsed->plugin != plugin_name) {
    return std::unexpected{invalid_error("the address '" + std::string{address} + "' is not a librevna address")};
  }
  std::optional<std::string> record_path;
  for (auto const &[key, value] : parsed->options) {
    if (key != "record") {
      return std::unexpected{invalid_error("unknown option " + key)};
    }
    record_path = value.empty() ? (host.data_directory() / "session.jsonl").string() : value;
  }
  auto const locator = parse_librevna_locator(parsed->locator);
  if (!locator.has_value()) {
    return std::unexpected{locator.error()};
  }
  auto opened = open_usb_link(locator->serial);
  if (!opened.has_value()) {
    return std::unexpected{opened.error()};
  }
  std::unique_ptr<PacketLink> link = std::move(opened.value());
  if (record_path.has_value()) {
    auto recorded = record_packets(std::move(link), record_path.value());
    if (!recorded.has_value()) {
      return std::unexpected{recorded.error()};
    }
    link = std::move(recorded.value());
  }
  return open_librevna(std::move(link), host, progress);
}

Result<std::unique_ptr<Device>> open_librevna(std::unique_ptr<PacketLink> link, Host &host, Progress &progress, LibreVnaOptions options) {
  // The trace of the traffic goes outside a recording, so that the recorded packets stay the ones the device sent.
  if (host.log_level() == Level::trace) {
    link = traced_link(std::move(link), [&host](std::string line) { host.log(Level::trace, std::move(line)); });
  }
  auto device = std::make_unique<LibreVnaDevice>(std::move(link), host, options);
  if (auto const opened = device->open(progress); !opened.has_value()) {
    return std::unexpected{opened.error()};
  }
  return device;
}

} // namespace rfbench::plugins::librevna