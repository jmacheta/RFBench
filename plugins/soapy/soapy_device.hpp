#ifndef RFBENCH_PLUGIN_SOAPY_DEVICE_HPP
#define RFBENCH_PLUGIN_SOAPY_DEVICE_HPP

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <map>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/device.hpp"

#include "soapy_api.hpp"

// The SDR plugin of doc/plugins/soapy.md: a receive-only SoapySDR device. The Device stays in soapy_device.cpp; tests reach
// it through open_soapy with the fake Soapy, and the real driver builds a SoapySdr.

namespace rfbench::plugins::soapy {

/**
 * Builds the real SoapySDR-backed Soapy for a driver and optional serial (doc/plugins/soapy.md §1).
 *
 * @param driver the SoapySDR driver, e.g. "lime"
 * @param serial the unit's serial, when the address names one
 *
 * @return the interface, or why the device could not be made
 */
[[nodiscard]] device::Result<std::unique_ptr<Soapy>> make_soapy_sdr(std::string const &driver, std::optional<std::string> const &serial);

/**
 * Lists the SoapySDR devices of one driver with `SoapySDR::Device::enumerate("driver=<driver>")`, never an unfiltered
 * enumerate (doc/plugins/soapy.md §1), so no other module's device is touched.
 *
 * @param driver the SoapySDR driver, e.g. "lime"
 *
 * @return one kwargs map per device, empty when none or when enumeration fails
 */
[[nodiscard]] std::vector<std::map<std::string, std::string>> enumerate_soapy(std::string const &driver);

/**
 * Opens an SDR through an already built Soapy interface (doc/plugins/soapy.md §2c). The unit tests pass the fake; the driver
 * passes a SoapySdr.
 *
 * @param sdr the device's Soapy interface; the device owns it
 * @param host where to log
 * @param progress reports the busy states of the open
 * @param clock the time source of every interval of the plugin
 *
 * @return the open device, or why it could not be opened
 */
[[nodiscard]] device::Result<std::unique_ptr<device::Device>> open_soapy(std::unique_ptr<Soapy> sdr, device::Host &host,
                                                                         device::Progress &progress, device::Clock const &clock);

// The driver of the soapy plugin: name "soapy"; discover enumerates only the drivers in its list (default "lime") with
// SoapySDR::Device::enumerate("driver=<name>"), never an unfiltered enumerate; open parses soapy:driver=<driver>[,serial=<serial>].
class SoapyDriver final : public device::Driver {
public:
  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                    device::Progress &progress) override;

private:
  // The drivers discovery enumerates (doc/plugins/soapy.md §1); LimeSDR first, more SDRs later.
  std::vector<std::string> drivers_ = {"lime"};
  device::SteadyClock clock_;
};

} // namespace rfbench::plugins::soapy

#endif