// The device and the driver seam of the fsh plugin (doc/plugins/fsh.md): the open that brings an FSH into the analyzer
// mode and reads every value, and the driver's discovery over configured addresses and USB.

#include "fsh_internal.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/transport/stream.hpp"
#include "rfbench/transport/tcp_socket.hpp"

namespace rfbench::plugins::fsh {

using namespace rfbench::device;
using namespace std::chrono_literals;

namespace {

constexpr std::uint16_t usb_vendor_id = 0x0aad;
constexpr std::string_view usb_host = "172.16.10.10";
constexpr auto connect_time = std::chrono::milliseconds(3000); // TcpSocket::connect (v1)

std::string lower(std::string_view text) {
  std::string out{text};
  std::ranges::transform(out, out.begin(), [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
  return out;
}

std::string canonical_key(FshLocator const &locator) { return lower(locator.host) + ":" + std::to_string(locator.port); }

// The top of the tuning range of one model (fsh.md §1).
double top_frequency_hz(std::string_view model) {
  if (model == "FSH4") {
    return fsh4_max_frequency_hz;
  }
  if (model == "FSH8") {
    return fsh8_max_frequency_hz;
  }
  if (model == "FSH13") {
    return fsh13_max_frequency_hz;
  }
  return fsh20_max_frequency_hz;
}

} // namespace

Result<std::unique_ptr<Device>>
FshDevice::open_device(std::unique_ptr<transport::Stream> stream, Host &host, Progress &progress, FshOptions options) {
  // The trace of the traffic goes outside a recording, so that the recorded bytes stay the ones the device sent.
  if (host.log_level() == Level::trace) {
    stream = transport::traced(std::move(stream), [&host](std::string line) { host.log(Level::trace, std::move(line)); });
  }
  auto opened = std::make_unique<FshDevice>(std::move(stream), options);
  Current const current{*opened, progress};
  auto const idn = opened->ask("*IDN?");
  if (!idn.has_value()) {
    return std::unexpected(idn.error());
  }
  auto const identity = read_idn(*idn);
  if (!identity.has_value()) {
    return std::unexpected(Error{.code = Code::unsupported,
                                 .message = "fsh: this is no R&S FSH4, FSH8, FSH13 or FSH20: it answers '" + *idn + "' to *IDN?",
                                 .id = ""});
  }
  opened->model = identity->model;
  opened->firmware = identity->firmware;
  opened->max_frequency_hz = top_frequency_hz(identity->model);
  auto const opt = opened->ask("*OPT?");
  if (!opt.has_value()) {
    return std::unexpected(opt.error());
  }
  opened->options_text = *opt;
  if (auto const cleared = opened->scpi.write("*CLS"); !cleared.has_value()) {
    return std::unexpected(lift(cleared.error()));
  }
  auto const mode = opened->read_mode();
  if (!mode.has_value()) {
    return std::unexpected(mode.error());
  }
  // The open changes no state, the mode included (fsh.md §2b): the plugin works in both modes and reads the one it finds.
  if (*mode != "SAN" && *mode != "NAN") {
    return std::unexpected(device_error(mode_message(*mode), "mode"));
  }
  if (*mode == "NAN") {
    opened->mode = "network_analyzer";
    opened->spectrum_unread = true; // the network analyzer mode answers no transducer or GPS query (fsh.md §3, M39)
    if (auto const ok = opened->read_nan_settings(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
    if (auto const ok = opened->read_power(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
  } else {
    // The open sends no state-changing command besides the transducer catalog's directory writes, which step 6
    // restores (fsh.md §2b): INIT:CONT, FORM, FREQ:MODE and TRIG:SOUR move into the operations that need them, and the
    // instrument keeps the settings it holds.
    if (auto const ok = opened->read_settings(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
    if (auto const ok = opened->read_power(); !ok.has_value()) {
      return std::unexpected(ok.error());
    }
    if (auto const ok = opened->read_transducers(); !ok.has_value()) { // §2b step 6: the catalog, the selections, the states
      return std::unexpected(ok.error());
    }
    if (auto const ok = opened->read_gps(); !ok.has_value()) { // §2b step 7: the state, and the position when connected
      return std::unexpected(ok.error());
    }
  }
  opened->built_schema = opened->build_schema();
  opened->last_status = std::chrono::steady_clock::now();
  host.log(Level::info, "fsh: opened " + opened->built_schema.device_label);
  return opened;
}

Result<std::unique_ptr<Device>>
open_fsh(std::unique_ptr<transport::Stream> stream, Host &host, Progress &progress, FshOptions options) {
  return FshDevice::open_device(std::move(stream), host, progress, options);
}

std::string_view FshDriver::name() const { return "fsh"; }

std::vector<Found> FshDriver::discover(DiscoveryContext const &context) {
  auto const left = [&] {
    return std::chrono::duration_cast<std::chrono::milliseconds>(context.deadline - std::chrono::steady_clock::now());
  };
  auto const locator_of = [](std::string_view address) -> std::optional<FshLocator> {
    auto const parsed = parse_address(address);
    if (!parsed.has_value() || parsed->plugin != "fsh") {
      return std::nullopt;
    }
    auto const locator = parse_fsh_locator(parsed->locator);
    return locator.has_value() ? std::optional<FshLocator>{*locator} : std::nullopt;
  };
  std::set<std::string> open;
  for (auto const &address : context.open) {
    if (auto const locator = locator_of(address); locator.has_value()) {
      open.insert(canonical_key(*locator));
    }
  }
  std::set<std::string> seen;
  std::set<std::string> listed;
  std::vector<Found> found;
  for (auto const &address : context.configured) {
    auto const locator = locator_of(address);
    if (!locator.has_value() || !seen.insert(canonical_key(*locator)).second) {
      continue;
    }
    if (open.contains(canonical_key(*locator))) {
      listed.insert(canonical_key(*locator));
      found.push_back(Found{.address = address, .label = "R&S FSH", .serial = "", .in_use = true});
      continue;
    }
    if (left() <= 0ms) {
      continue;
    }
    auto socket = transport::TcpSocket::connect(locator->host, locator->port, std::min<std::chrono::milliseconds>(connect_time, left()));
    if (!socket.has_value() || !socket->write("*IDN?\n").has_value()) {
      continue;
    }
    auto const reply = socket->read_until("\n", std::max<std::chrono::milliseconds>(0ms, std::min<std::chrono::milliseconds>(2000ms, left())));
    if (!reply.has_value()) {
      continue;
    }
    if (auto const identity = read_idn(trim(*reply)); identity.has_value()) {
      listed.insert(canonical_key(*locator));
      found.push_back(Found{.address = address, .label = "R&S " + identity->model, .serial = identity->serial, .in_use = false});
    }
  }
  for (transport::UsbDevice const &usb : context.usb) {
    if (usb.vendor_id != usb_vendor_id || std::ranges::find(models, usb.product) == models.end()) {
      continue;
    }
    FshLocator const locator{.host = std::string{usb_host}, .port = default_port};
    if (listed.contains(canonical_key(locator))) {
      continue;
    }
    found.push_back(
        Found{.address = "fsh:" + std::string{usb_host}, .label = "R&S " + usb.product + " on USB", .serial = "",
              .in_use = open.contains(canonical_key(locator))});
  }
  return found;
}

Result<std::unique_ptr<Device>> FshDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto const parsed = parse_address(address);
  if (!parsed.has_value()) {
    return std::unexpected(parsed.error());
  }
  if (parsed->plugin != "fsh") {
    return std::unexpected(invalid("the address '" + std::string{address} + "' is not an fsh address"));
  }
  std::optional<std::string> record_path;
  for (auto const &[key, value] : parsed->options) {
    if (key != "record") {
      return std::unexpected(invalid("unknown option " + key));
    }
    record_path = value.empty() ? (host.data_directory() / "session.jsonl").string() : value;
  }
  auto const locator = parse_fsh_locator(parsed->locator);
  if (!locator.has_value()) {
    return std::unexpected(locator.error());
  }
  auto socket = transport::TcpSocket::connect(locator->host, locator->port, connect_time);
  if (!socket.has_value()) {
    return std::unexpected(to_device_error(socket.error()));
  }
  std::unique_ptr<transport::Stream> stream = std::make_unique<transport::TcpSocket>(std::move(*socket));
  if (record_path.has_value()) {
    auto recorded = transport::record(std::move(stream), *record_path);
    if (!recorded.has_value()) {
      return std::unexpected(to_device_error(recorded.error()));
    }
    stream = std::move(*recorded);
  }
  return open_fsh(std::move(stream), host, progress);
}

} // namespace rfbench::plugins::fsh