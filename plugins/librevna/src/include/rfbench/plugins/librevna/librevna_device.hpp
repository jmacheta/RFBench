#ifndef RFBENCH_PLUGIN_LIBREVNA_DEVICE_HPP
#define RFBENCH_PLUGIN_LIBREVNA_DEVICE_HPP

#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/contract.hpp"

// The LibreVNA over its device protocol on USB: one address form, the open seam a test injects a link into, and the
// driver. LibreVNA-GUI takes no part at run time or in tests.

namespace rfbench::plugins::librevna {

class PacketLink;

// How an open behaves; the default is the production value.
struct LibreVnaOptions {
  std::chrono::milliseconds stall_limit{60000};  // how long a sweep may stay silent before it is abandoned
  std::chrono::milliseconds command_limit{5000}; // how long a command's Ack or answer may take
};

/**
 * Opens a LibreVNA over a packet link the caller chose: the USB link of Driver::open, a recording's replay or a test's
 * scripted device. Open reads the device's identity, its status and, passively for 100 ms, what it is doing; it sends
 * nothing that changes the device.
 *
 * @param link the packet link, already recorded when the address asked for it
 * @param host where to log
 * @param progress reports the open to the caller and tells when to stop
 * @param options the stall and command limits
 *
 * @return the open device, or why the device is not one this plugin drives; a failed open closes the link
 */
[[nodiscard]] device::Result<std::unique_ptr<device::Device>> open_librevna(std::unique_ptr<PacketLink> link, device::Host &host,
                                                                            device::Progress &progress, LibreVnaOptions options = {})
    RFBENCH_PRE(link != nullptr);

// The driver of the librevna plugin: name "librevna"; discover lists the LibreVNAs on USB without connecting to anything.
class LibreVnaDriver final : public device::Driver {
public:
  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                     device::Progress &progress) override;
};

} // namespace rfbench::plugins::librevna

#endif
