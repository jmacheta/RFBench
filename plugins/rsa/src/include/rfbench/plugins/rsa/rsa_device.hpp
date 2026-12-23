#ifndef RFBENCH_PLUGIN_RSA_DEVICE_HPP
#define RFBENCH_PLUGIN_RSA_DEVICE_HPP

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/transport/usb_serial.hpp"

#include "rfbench/plugins/rsa/rsa_api.hpp"

// The Tektronix RSA507A: a spectrum analyzer with a tracking generator behind the vendor library. The device is private
// to the plugin's sources; tests reach it through open_rsa with a scripted Api.

namespace rfbench::plugins::rsa {

/**
 * Lists where the vendor library is looked for.
 *
 * @return the loader's search name, then the vendor's install path
 */
[[nodiscard]] std::vector<std::string> library_candidates();

/**
 * Resolves every function of Api.
 *
 * @param find_symbol the lookup, dlsym on a library handle in production
 *
 * @return the functions, or the name of the first one that is missing
 */
[[nodiscard]] std::expected<Api, std::string> resolve_api(std::function<void *(char const *)> find_symbol);

/**
 * Loads the first candidate that opens and has every function.
 *
 * @param candidates library files or names, tried in order
 *
 * @return the functions, or Code::unsupported naming the error of every candidate
 */
[[nodiscard]] device::Result<Api> load_vendor_library(std::vector<std::string> const &candidates);

/**
 * Tells the serial of the process-wide claim.
 *
 * @return the serial in any phase (connecting, connected, disconnecting), or nothing when no claim exists
 */
[[nodiscard]] std::optional<std::string> claimed_serial();

/**
 * Waits until no claim exists, that is, until a disconnect has ended.
 *
 * @param timeout real time to wait
 *
 * @return true when no claim exists
 */
[[nodiscard]] bool wait_until_released(std::chrono::milliseconds timeout);

/**
 * Tells whether a closed analyzer is still being disconnected: only then does a claim end by itself.
 *
 * @return true from the close of a device until its disconnect has finished
 */
[[nodiscard]] bool disconnect_pending();

/**
 * Opens the analyzer with the given serial through an already loaded library.
 *
 * @param api the library; kept for the life of the claim, the disconnect thread uses it
 * @param serial the unit to open
 * @param host where to log
 * @param progress reports busy states of the open
 * @param clock the time source of every interval of the plugin
 *
 * @return the open analyzer, or why it could not be opened
 */
[[nodiscard]] device::Result<std::unique_ptr<device::Device>> open_rsa(Api api, std::string_view serial, device::Host &host,
                                                                       device::Progress &progress, device::Clock const &clock);

// The driver of the rsa plugin: name "rsa"; discover matches USB vendor 0699 with a product starting "RSA" from the context.
class RsaDriver final : public device::Driver {
public:
  /**
   * @param loader loads the vendor library at the first open; a failure is tried again at the next one
   * @param list_usb lists the USB devices that open checks the serial against
   */
  explicit RsaDriver(
      std::move_only_function<device::Result<Api>()> loader = [] { return load_vendor_library(library_candidates()); },
      std::function<std::vector<transport::UsbDevice>()> list_usb = [] { return transport::list_usb_devices(); });

  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                     device::Progress &progress) override;
  [[nodiscard]] bool wait_until_released(std::chrono::milliseconds timeout) override;

private:
  std::move_only_function<device::Result<Api>()> loader;
  std::function<std::vector<transport::UsbDevice>()> list_usb;
  std::optional<Api> api;
  device::SteadyClock clock;
};

} // namespace rfbench::plugins::rsa

#endif
