#include "soapy_internal.hpp"

#include <algorithm>
#include <array>

namespace rfbench::plugins::soapy {

namespace {

// The rates are what the USB link of each holds without losses, as its maker or its module's authors say.
constexpr std::array profiles{
    DriverProfile{.driver = "lime", .max_input_dbm = 10, .mimo = true},
    DriverProfile{.driver = "plutosdr", .max_input_dbm = 2.5, .mimo = true}, // the AD9361's peak rating
    DriverProfile{.driver = "rtlsdr",
                  .label = "RTL-SDR",
                  .auto_rate_hz = 2.4e6,
                  .lo_guard_hz = narrow_lo_guard_hz,
                  .in_flight = 2 * rtlsdr_transfer,
                  .bias_tee = "biastee",
                  .digital_agc = "digital_agc",
                  .transmits = false,
                  .cached = true},
    DriverProfile{.driver = "hackrf",
                  .auto_rate_hz = 20e6,
                  .max_input_dbm = -5,
                  .in_flight = 131072,
                  .queue = 15UL * 131072,
                  .bias_tee = "bias_tx",
                  .transmits = false, // half duplex: a transmitter would stop the receiver
                  .cached = true},
    DriverProfile{.driver = "airspy",
                  .max_input_dbm = 10,
                  .lo_guard_hz = narrow_lo_guard_hz,
                  .in_flight = 131072,
                  .queue = 16UL * 65536,
                  .gain_unit = "",
                  .bias_tee = "biastee",
                  .transmits = false,
                  .cached = true},
    DriverProfile{.driver = "airspyhf",
                  .max_input_dbm = 10,
                  .lo_guard_hz = narrow_lo_guard_hz,
                  .in_flight = 8192,
                  .queue = 16UL * 8192,
                  .transmits = false,
                  .cached = true},
    DriverProfile{.driver = "bladerf", .auto_rate_hz = 30.72e6, .bias_tee = "biastee_rx", .reference_rate = false},
    // the last: its enumeration waits for answers from the network
    DriverProfile{.driver = "uhd", .label = "USRP", .auto_rate_hz = 25e6, .max_input_dbm = -15, .reference_rate = false},
};
constexpr DriverProfile unknown_driver{};

} // namespace

std::span<DriverProfile const> driver_profiles() { return profiles; }

DriverProfile const &profile_of(std::string_view driver) {
  // NOLINTNEXTLINE(readability-qualified-auto): an iterator, a class with MSVC
  auto const found = std::ranges::find(profiles, driver, &DriverProfile::driver);
  return found == profiles.end() ? unknown_driver : *found;
}

} // namespace rfbench::plugins::soapy
