#include "soapy_internal.hpp"

#include <algorithm>
#include <array>

namespace rfbench::plugins::soapy {

namespace {

// SoapyPlutoSDR's link sustains this; at the highest rate the driver's buffer overflows between steps and corrupts the blocks.
constexpr double plutosdr_link_rate_hz = 8e6;
// In samples. SoapyRTLSDR's own transfer of 131072 would hold every retune up by 55 ms.
constexpr std::size_t rtlsdr_transfer = 8192;

// The rates are what the USB link of each holds without losses, as its maker or its module's authors say.
constexpr std::array profiles{
    // Above its MIMO rate the LimeSDR's link drops samples inside the blocks, and a tone smears over the trace.
    DriverProfile{.driver = "lime",
                  .max_input_dbm = 10,
                  .mimo_rate_hz = 30.72e6,
                  .mixing_below_hz = lime_lo_min_hz,
                  .mixing_rate_hz = lime_mixing_rate_hz,
                  .filter_gain_element = "TIA",
                  .mimo = true,
                  .shares_synthesizer = true,
                  .tx_setup_stops_rx = true},
    // SoapyPlutoSDR sends buffers of 4096 samples, one transfer each: above its TX rate the carrier has holes.
    DriverProfile{.driver = "plutosdr",
                  .max_input_dbm = 2.5, // the AD9361's peak rating
                  // Below 25/48 MS/s (read-back rounding included, hence the margin) SoapyPlutoSDR leaves the factor 8 to the
                  // FPGA's decimator and interpolator, which the LibreSDR does not apply: the samples run at another rate than
                  // the one that reads back.
                  .min_rate_hz = 521000,
                  .step_rate_hz = plutosdr_link_rate_hz,
                  .mimo_rate_hz = plutosdr_link_rate_hz,
                  .tx_rate_hz = 2.5e6,
                  .stale_buffers = 5, // four queued ones and the one being filled
                  .automatic_mode = "slow_attack",
                  .mimo = true,
                  .short_step_buffers = true,
                  .watch_constant = true,
                  .powers_down_at_open = true},
    DriverProfile{.driver = "rtlsdr",
                  .label = "RTL-SDR",
                  .auto_rate_hz = 2.4e6,
                  .lo_guard_hz = narrow_lo_guard_hz,
                  .in_flight = 2 * rtlsdr_transfer,
                  .transfer = rtlsdr_transfer,
                  .transfers = 64,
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
constexpr DriverProfile unknown_driver{.automatic_mode = "slow_attack"};

} // namespace

std::span<DriverProfile const> driver_profiles() { return profiles; }

DriverProfile const &profile_of(std::string_view driver) {
  // NOLINTNEXTLINE(readability-qualified-auto): an iterator, a class with MSVC
  auto const found = std::ranges::find(profiles, driver, &DriverProfile::driver);
  return found == profiles.end() ? unknown_driver : *found;
}

} // namespace rfbench::plugins::soapy
