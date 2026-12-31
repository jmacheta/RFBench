#include "fsh_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/device/helpers.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::plugins::fsh {

using namespace rfbench::device;
namespace {

constexpr std::uint16_t usb_vendor_id = 0x0aad;
constexpr std::string_view usb_host = "172.16.10.10";

} // namespace

Result<std::unique_ptr<Device>> FshDevice::open_device(std::unique_ptr<transport::Stream> stream, Host &host, Progress &progress,
                                                       FshOptions options) {
  // Outside a recording, so that the recorded bytes stay the ones the device sent.
  if(host.log_level() == Level::trace) {
    stream = transport::traced(std::move(stream), [&host](std::string line) { host.log(Level::trace, std::move(line)); });
  }
  auto opened = std::make_unique<FshDevice>(std::move(stream), options);
  device::scpi::ProgressScope const running{opened->current, progress};
  auto const idn = opened->ask("*IDN?");
  if(!idn.has_value()) {
    return std::unexpected(idn.error());
  }
  auto const identity = read_idn(*idn);
  if(!identity.has_value()) {
    return std::unexpected(
        Error{.code = Code::unsupported, .message = "fsh: this is no R&S FSH4, FSH8, FSH13 or FSH20: it answers '" + *idn + "' to *IDN?", .id = ""});
  }
  opened->model = identity->model;
  opened->firmware = identity->firmware;
  opened->max_frequency_hz = std::ranges::find(models, identity->model, &Model::name)->top_hz;
  auto const opt = opened->ask("*OPT?");
  if(!opt.has_value()) {
    return std::unexpected(opt.error());
  }
  opened->options_text = *opt;
  if(auto const cleared = opened->scpi.write("*CLS"); !cleared.has_value()) {
    return std::unexpected(lift(cleared.error()));
  }
  auto const mode = opened->read_mode();
  if(!mode.has_value()) {
    return std::unexpected(mode.error());
  }
  // The open changes no state, the mode included: the plugin works in both modes and reads the one it finds.
  if(*mode != "SAN" && *mode != "NAN") {
    return std::unexpected(device_error(mode_message(*mode), "mode"));
  }
  ReadPlan plan;
  plan.power = true;
  if(*mode == "NAN") {
    opened->mode = Mode::network;
    opened->spectrum_unread = true; // the network analyzer mode answers no transducer or GPS query
    plan.nan_settings = true;
  } else {
    // Only the transducer catalog's directory writes change state, and they are restored.
    plan.settings = plan.transducers = plan.gps = true;
  }
  if(auto const ok = opened->query_values(plan, true); !ok.has_value()) {
    return std::unexpected(ok.error());
  }
  std::ignore = opened->take_news(); // what the open read is known
  opened->sequence = 1;
  opened->last_status = std::chrono::steady_clock::now();
  host.log(Level::info, "fsh: opened " + opened->schema().device_label);
  return opened;
}

Result<std::unique_ptr<Device>> open_fsh(std::unique_ptr<transport::Stream> stream, Host &host, Progress &progress, FshOptions options) {
  RFBENCH_ASSERT(stream != nullptr);
  return FshDevice::open_device(std::move(stream), host, progress, options);
}

std::string_view FshDriver::name() const { return "fsh"; }

std::vector<Found> FshDriver::discover(DiscoveryContext const &context) {
  auto found = device::scpi::discover_endpoints(
      context, "fsh",
      [](std::string_view reply) -> std::optional<device::scpi::Named> {
        auto identity = read_idn(reply);
        return identity.has_value() ? std::optional{device::scpi::Named{.label = "R&S " + identity->model, .serial = std::move(identity->serial)}}
                                    : std::nullopt;
      },
      "R&S FSH", default_port);
  auto const on_usb = [](std::string_view address) {
    auto const parsed = parse_address(address);
    if(!parsed.has_value() || parsed->plugin != "fsh") {
      return false;
    }
    auto const endpoint = device::scpi::parse_endpoint(parsed->locator, default_port);
    return endpoint.has_value() && endpoint->host == usb_host && endpoint->port == default_port;
  };
  for(transport::UsbDevice const &usb : context.usb) {
    if(usb.vendor_id != usb_vendor_id || std::ranges::find(models, usb.product, &Model::name) == models.end() ||
       std::ranges::any_of(found, on_usb, &Found::address)) {
      continue;
    }
    found.push_back(Found{.address = "fsh:" + std::string{usb_host},
                          .label = "R&S " + usb.product + " on USB",
                          .serial = "",
                          .in_use = std::ranges::any_of(context.open, on_usb)});
  }
  return found;
}

Result<std::unique_ptr<Device>> FshDriver::open(std::string_view address, Host &host, Progress &progress) {
  auto stream = device::scpi::connect_endpoint(address, "fsh", host, default_port);
  return stream.has_value() ? open_fsh(*std::move(stream), host, progress) : std::unexpected(stream.error());
}

} // namespace rfbench::plugins::fsh
