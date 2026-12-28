#ifndef RFBENCH_PLUGIN_SOAPY_DEVICE_HPP
#define RFBENCH_PLUGIN_SOAPY_DEVICE_HPP

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/device.hpp"

#include "rfbench/plugins/soapy/soapy_api.hpp"

// The SDR plugin: a SoapySDR receiver with a generator. The device itself is private to the plugin's sources; tests reach it
// through open_soapy with the fake Soapy, and the real driver builds a SoapySdr.

namespace rfbench::plugins::soapy {

// The enumeration of one driver: the real one is enumerate_soapy, the unit tests inject a fake list (fake_soapy.hpp),
// so a test can check discovery without SoapySDR or hardware.
using EnumerateFn = std::vector<std::map<std::string, std::string>> (*)(std::string const &);

/**
 * Builds the real SoapySDR-backed Soapy for one unit of a driver.
 *
 * @param driver the SoapySDR driver, e.g. "lime" or "plutosdr"
 * @param unit what names the unit: `serial`, `uri` (a libiio context, for the plutosdr) or `addr` (a USRP on the network); empty for
 * the first one found
 *
 * @return the interface, or why the device could not be made; a second plutosdr device while one is open is `busy`, the
 * module holds one libiio context per process
 */
[[nodiscard]] device::Result<std::unique_ptr<Soapy>> make_soapy_sdr(std::string const &driver, std::map<std::string, std::string> const &unit = {});

/**
 * Lists the SoapySDR devices of one driver with `SoapySDR::Device::enumerate("driver=<driver>")`, never an unfiltered
 * enumerate, so no other module's device is touched.
 *
 * @param driver the SoapySDR driver, e.g. "lime"
 *
 * @return one kwargs map per device, empty when none or when enumeration fails
 */
[[nodiscard]] std::vector<std::map<std::string, std::string>> enumerate_soapy(std::string const &driver);

/**
 * Opens an SDR through an already built Soapy interface. The unit tests pass the fake; the driver passes a SoapySdr.
 *
 * @param sdr the device's Soapy interface; the device owns it
 * @param host where to log
 * @param progress reports the busy states of the open
 * @param clock the time source of every interval of the plugin
 * @param stream_format the wire format of the RX stream the driver uses; "CF32" — the measurements found no format that
 * beats it on either driver
 * @param driver the SoapySDR driver the device was made with, e.g. "lime"; it selects what the module does not say about
 * its devices, such as the maximum safe input level
 *
 * @return the open device, or why it could not be opened
 */
[[nodiscard]] device::Result<std::unique_ptr<device::Device>> open_soapy(std::unique_ptr<Soapy> sdr, device::Host &host, device::Progress &progress,
                                                                         device::Clock const &clock, std::string const &stream_format = "CF32",
                                                                         std::string const &driver = "");

// The driver of the soapy plugin: name "soapy"; discover enumerates only the drivers it knows with
// SoapySDR::Device::enumerate("driver=<name>"), never an unfiltered enumerate; open parses
// soapy:driver=<driver>[,serial=<serial>][,uri=<uri>][,addr=<addr>].
class SoapyDriver final : public device::Driver {
public:
  /**
   * @param enumeration the enumeration of one driver; the product uses enumerate_soapy, a unit test injects a fake list
   */
  explicit SoapyDriver(EnumerateFn enumeration = &enumerate_soapy);

  [[nodiscard]] std::string_view name() const override;
  [[nodiscard]] std::vector<device::Found> discover(device::DiscoveryContext const &context) override;
  [[nodiscard]] device::Result<std::unique_ptr<device::Device>> open(std::string_view address, device::Host &host,
                                                                     device::Progress &progress) override;

private:
  EnumerateFn enumeration;
  device::SteadyClock clock; // the driver outlives its devices
};

} // namespace rfbench::plugins::soapy

#endif
