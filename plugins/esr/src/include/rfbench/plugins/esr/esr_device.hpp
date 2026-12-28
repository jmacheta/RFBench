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

/** The host and port of an address `esr:<host>[:<port>]`. */
struct EsrLocator {
  std::string host;
  std::uint16_t port = 5025;
};

/** What `*IDN?` says of a receiver this plugin drives. */
struct EsrIdentity {
  std::string model; // ESR7, ESRP3, ...
  std::string serial;
  std::string firmware;
  double max_frequency_hz = 0;
};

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
 * Splits the locator of an address.
 *
 * @param locator `<host>[:<port>]`
 *
 * @return the host and port (default 5025), or Code::invalid_argument naming the faulty part
 */
[[nodiscard]] device::Result<EsrLocator> parse_esr_locator(std::string_view locator);

/**
 * Takes an `*IDN?` reply apart.
 *
 * @param reply `Rohde&Schwarz,<model>,<serial>,<firmware>`
 *
 * @return the identity, or Code::unsupported when it is no ESR3, ESR7, ESR26, ESRP3 or ESRP7
 */
[[nodiscard]] device::Result<EsrIdentity> parse_esr_identity(std::string_view reply);

/**
 * Reads a definite-length block of 32-bit numbers.
 *
 * @param block `#`, one digit d, d digits naming the bytes, the bytes as float32 little endian; a line end may follow
 *
 * @return the numbers, or Code::device_error
 */
[[nodiscard]] device::Result<std::vector<float>> parse_esr_block(std::string_view block);

/**
 * Reads a list of numbers.
 *
 * @param reply numbers separated by `,`; an empty reply is an empty list
 *
 * @return the numbers, or Code::device_error naming the one that is none
 */
[[nodiscard]] device::Result<std::vector<double>> parse_esr_list(std::string_view reply);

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
