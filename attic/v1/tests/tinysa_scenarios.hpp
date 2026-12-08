#ifndef RFBENCH_TESTS_TINYSA_SCENARIOS_HPP
#define RFBENCH_TESTS_TINYSA_SCENARIOS_HPP

#include <chrono>
#include <memory>
#include <optional>
#include <utility>

#include "rfbench/driver.hpp"
#include "rfbench/instrument.hpp"

// Calls on a tinySA that the hardware test records into tests/data and the replay test repeats, so that both make the same calls.

namespace tinysa_scenarios {

// What the attenuation scenario got back.
struct AttenuationResult {
  RfbenchSpectrumSettings manual;     // after setting 10 dB and 30 kHz
  RfbenchSpectrumSettings automatic;  // after setting both automatic
  rfbench::Result trace;              // taken in automatic attenuation and RBW
  RfbenchSpectrumSettings read_again; // the settings read back after the trace
};

/**
 * Sets 10 dB of attenuation and an RBW of 30 kHz, then both automatic, takes a trace and reads the settings back.
 *
 * @param spectrum the instrument's spectrum capability
 *
 * @return what the instrument answered, or nothing when a call failed
 */
[[nodiscard]] inline std::optional<AttenuationResult> attenuation(rfbench::Spectrum const &spectrum) {
  RfbenchSpectrumSettings request = rfbench::make_spectrum_settings();
  request.center_hz = 100e6;
  request.span_hz = 20e6;
  request.points = 41;
  request.rbw_hz = 30e3;
  request.rbw_auto = false;
  request.attenuation_db = 10.0;
  request.attenuation_auto = false;
  request.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_ATTENUATION;
  auto const manual = spectrum.configure(request);
  request.rbw_auto = true;
  request.attenuation_auto = true;
  request.fields = RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_ATTENUATION;
  auto const automatic = spectrum.configure(request);
  auto trace = spectrum.acquire(std::chrono::seconds{30});
  auto const read_again = spectrum.settings();
  if(!manual.has_value() || !automatic.has_value() || !trace.has_value() || !read_again.has_value()) {
    return std::nullopt;
  }
  return AttenuationResult{.manual = *manual, .automatic = *automatic, .trace = std::move(*trace), .read_again = *read_again};
}

// What the device settings scenario got back.
struct SettingsResult {
  rfbench::Value lna_default;   // read first: the driver sends `lna off`
  rfbench::Value spur_default;  // read first: the driver sends `spur auto`
  rfbench::Value battery;       // `vbat`
  rfbench::Value lna_on;        // set to on
  rfbench::Value spur_on;       // set to on
  rfbench::Value lna_restored;  // set to off
  rfbench::Value spur_restored; // set to auto
  std::uint64_t generation_start;
  std::uint64_t generation_defaults; // after the first reads
  std::uint64_t generation_changed;  // after the LNA and the spur removal were switched on
};

/**
 * Reads the three device settings, switches the LNA and the spur removal on, and restores their defaults; the spectrum settings are read
 * between the steps for their generation.
 *
 * @param instrument the instrument
 *
 * @return what the instrument answered, or nothing when a call failed
 */
[[nodiscard]] inline std::optional<SettingsResult> settings(rfbench::Instrument const &instrument) {
  auto const spectrum = instrument.spectrum();
  auto const device = instrument.device_settings();
  if(!spectrum.has_value() || !device.has_value()) {
    return std::nullopt;
  }
  auto const start = spectrum->settings();
  auto const lna_default = device->get("tinysa.lna");
  auto const spur_default = device->get("tinysa.spur_removal");
  auto const battery = device->get("tinysa.battery_mv");
  auto const defaults = spectrum->settings();
  auto const lna_on = device->set("tinysa.lna", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true});
  auto const spur_on = device->set("tinysa.spur_removal", rfbench::Value{.type = RFBENCH_VALUE_CHOICE, .text = "on"});
  auto const changed = spectrum->settings();
  auto const lna_restored = device->set("tinysa.lna", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = false});
  auto const spur_restored = device->set("tinysa.spur_removal", rfbench::Value{.type = RFBENCH_VALUE_CHOICE, .text = "auto"});
  if(!start.has_value() || !lna_default.has_value() || !spur_default.has_value() || !battery.has_value() || !defaults.has_value() ||
     !lna_on.has_value() || !spur_on.has_value() || !changed.has_value() || !lna_restored.has_value() || !spur_restored.has_value()) {
    return std::nullopt;
  }
  return SettingsResult{.lna_default = *lna_default,
                        .spur_default = *spur_default,
                        .battery = *battery,
                        .lna_on = *lna_on,
                        .spur_on = *spur_on,
                        .lna_restored = *lna_restored,
                        .spur_restored = *spur_restored,
                        .generation_start = start->settings_generation,
                        .generation_defaults = defaults->settings_generation,
                        .generation_changed = changed->settings_generation};
}

} // namespace tinysa_scenarios

#endif
