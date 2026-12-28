#ifndef RFBENCH_PLUGIN_SIGLENT_DEVICE_HPP
#define RFBENCH_PLUGIN_SIGLENT_DEVICE_HPP

#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/stream.hpp"

// The Siglent SSA3000X and SVA1000X analyzers as spectrum and network analyzer, over SCPI on a TCP socket.

namespace rfbench::plugins::siglent {

/** What `*IDN?` says of an analyzer this plugin drives. */
struct SiglentIdentity {
  std::string model; // SSA3032X, SVA1015X, ...
  std::string serial;
  std::string firmware;
  double max_frequency_hz = 0;
};

/** The waits of an open device; tests shorten them. */
struct SiglentOptions {
  std::chrono::milliseconds status_interval{10000}; // between two looks at settings changed on the front panel
  std::chrono::milliseconds poll_interval{20};      // between two looks for a stop while a sweep runs
  std::chrono::milliseconds reply_limit{5000};
  std::chrono::milliseconds refusal_wait{1000};  // a query without a reply for so long counts as refused
  std::chrono::milliseconds settle_limit{30000}; // after a preset, a change of the mode or an aborted sweep
};

/**
 * Takes an `*IDN?` reply apart.
 *
 * @param reply `Siglent[ Technologies],<model>,<serial>,<firmware>`
 *
 * @return the identity, or Code::unsupported when it is no SSA3000X or SVA1000X
 */
[[nodiscard]] device::Result<SiglentIdentity> parse_siglent_identity(std::string_view reply);

/**
 * Reads the numbers of a trace.
 *
 * @param reply numbers separated by `,`; one more may follow the last
 *
 * @return the numbers, or Code::device_error naming the one that is none
 */
[[nodiscard]] device::Result<std::vector<float>> parse_siglent_trace(std::string_view reply);

/**
 * Opens an analyzer over a stream the caller chose. It reads the identity and every setting and changes none.
 *
 * @param stream the byte stream
 * @param host where to log; it outlives the device
 * @param progress reports the open
 * @param options the waits
 *
 * @return the open analyzer, or why this plugin does not drive it
 */
[[nodiscard]] device::Result<std::unique_ptr<device::Device>> open_siglent(std::unique_ptr<transport::Stream> stream, device::Host &host,
                                                                           device::Progress &progress, SiglentOptions options = {});

/** Finds analyzers at the configured addresses only: over LAN nothing announces them. */
class SiglentDriver final : public device::Driver {
public:
  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                     device::Progress &progress) override;
};

} // namespace rfbench::plugins::siglent

#endif
