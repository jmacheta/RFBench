#ifndef RFBENCH_PLUGIN_ESR_DEVICE_HPP
#define RFBENCH_PLUGIN_ESR_DEVICE_HPP

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/stream.hpp"

// The R&S ESR and ESRP test receivers in the receiver and the spectrum analyzer mode, over SCPI on a TCP socket.

namespace rfbench::plugins::esr {

/** The waits of an open device; tests shorten them. */
struct EsrOptions {
  std::chrono::milliseconds status_interval{10000}; // between two looks at settings changed on the front panel
  std::chrono::milliseconds poll_interval{20};      // between two *ESR? while a measurement runs
  std::chrono::milliseconds reading_interval{100};  // at least, between two readings of the receiver
  std::chrono::milliseconds reply_limit{5000};
  std::chrono::milliseconds refusal_wait{300}; // before it is asked for an error
  std::chrono::milliseconds mode_switch_limit{30000};
};

/**
 * Opens a receiver over a stream the caller chose. It reads the identity and every setting and changes none.
 *
 * @param stream the byte stream
 * @param host where to log; it outlives the device
 * @param progress reports the open
 * @param options the waits
 *
 * @return the open receiver, or why this plugin does not drive it
 */
[[nodiscard]] device::Result<std::unique_ptr<device::Device>> open_esr(std::unique_ptr<transport::Stream> stream, device::Host &host,
                                                                       device::Progress &progress, EsrOptions options = {});

/** Finds receivers at the configured addresses only: over LAN nothing announces them. */
class EsrDriver final : public device::Driver {
public:
  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                     device::Progress &progress) override;
};

} // namespace rfbench::plugins::esr

#endif
