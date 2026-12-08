// The tinySA driver on an attached tinySA, with RFBENCH_HARDWARE=1. RFBENCH_RECORD_DIR=<dir> also records the attenuation scenario there, as
// tests/data/tinysa_ultra_attenuation.jsonl and the abort scenario as tests/data/tinysa_ultra_abort_recover.jsonl for the replay tests.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include <fmt/base.h>

#include <gtest/gtest.h>

#include "rfbench/instrument.hpp"
#include "rfbench/markers.hpp"
#include "rfbench/measurements.hpp"
#include "rfbench/transport/usb_serial.hpp"
#include "tinysa_scenarios.hpp"

namespace {

using namespace std::chrono_literals;

constexpr std::uint16_t tinysa_vendor_id = 0x0483;
constexpr std::uint16_t tinysa_product_id = 0x5740;

class TinySaHardware : public testing::Test {
protected:
  void SetUp() override {
    char const *const enabled = std::getenv("RFBENCH_HARDWARE");
    if(enabled == nullptr || std::string{enabled} != "1") {
      GTEST_SKIP() << "set RFBENCH_HARDWARE=1 to run the tests on a tinySA";
    }
    for(rfbench::DeviceInfo const &device : rfbench::discover()) {
      if(device.driver == "tinysa") {
        address = device.address;
        return;
      }
    }
    FAIL() << "RFBENCH_HARDWARE=1, but no tinySA was discovered";
  }

  std::string address;
};

/**
 * Makes the settings that request a frequency range and a number of points.
 *
 * @param center_hz the center
 * @param span_hz the span
 * @param points the trace points
 *
 * @return the request
 */
[[nodiscard]] RfbenchSpectrumSettings range(double center_hz, double span_hz, std::uint32_t points) {
  RfbenchSpectrumSettings settings = rfbench::make_spectrum_settings();
  settings.center_hz = center_hz;
  settings.span_hz = span_hz;
  settings.points = points;
  settings.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS;
  return settings;
}

} // namespace

TEST_F(TinySaHardware, IsDiscoveredAndIdentifiesItself) {
  auto const instrument = rfbench::Instrument::open(address);
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const identity = instrument->identity();
  ASSERT_TRUE(identity.has_value());
  EXPECT_EQ(identity->vendor, "tinySA");
  EXPECT_TRUE(identity->model.starts_with("tinySA")) << identity->model;
  EXPECT_TRUE(identity->firmware.starts_with("tinySA")) << identity->firmware;
  EXPECT_FALSE(identity->serial.empty());
  EXPECT_EQ(identity->capabilities, (std::vector<std::string>{"spectrum.v1", "signal_source.v1", "device_settings.v1"}));
}

TEST_F(TinySaHardware, SweepsWithPlausibleLevels) {
  auto const instrument = rfbench::Instrument::open(address);
  ASSERT_TRUE(instrument.has_value());
  auto const spectrum = *instrument->spectrum();
  auto const applied = spectrum.configure(range(100e6, 50e6, 51));
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(applied->center_hz, 100e6);
  EXPECT_EQ(applied->span_hz, 50e6);
  auto const trace = spectrum.acquire(60s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  ASSERT_EQ(trace->levels().size(), 51U);
  EXPECT_EQ(trace->spectrum()->start_hz, 75e6);
  EXPECT_EQ(trace->spectrum()->stop_hz, 125e6);
  auto const [lowest, highest] = std::ranges::minmax_element(trace->levels());
  EXPECT_GT(*lowest, -140.0F) << "noise floor";
  EXPECT_LT(*highest, 0.0F) << "no input signal is that strong";
  EXPECT_EQ(trace->header.unit, RFBENCH_UNIT_DBM);
  EXPECT_EQ(trace->header.settings_generation, applied->settings_generation);
}

TEST_F(TinySaHardware, AttenuationAndAutomaticSettings) {
  char const *const folder = std::getenv("RFBENCH_RECORD_DIR");
  std::string const recorded = folder == nullptr ? address : address + "?record=" + folder + "/tinysa_ultra_attenuation.jsonl";
  auto const instrument = rfbench::Instrument::open(recorded);
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const spectrum = *instrument->spectrum();
  auto const before = spectrum.settings();
  ASSERT_TRUE(before.has_value());
  auto const result = tinysa_scenarios::attenuation(spectrum);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->manual.attenuation_db, 10.0);
  EXPECT_FALSE(result->manual.attenuation_auto);
  EXPECT_EQ(result->manual.rbw_hz, 30e3);
  EXPECT_TRUE(result->automatic.rbw_auto);
  EXPECT_TRUE(result->automatic.attenuation_auto);
  EXPECT_EQ(result->trace.levels().size(), 41U);
  EXPECT_GT(result->trace.header.settings_generation, before->settings_generation);
  EXPECT_EQ(result->read_again.settings_generation, result->trace.header.settings_generation);
  RfbenchSpectrumSettings restore = rfbench::make_spectrum_settings(); // the settings the device had
  restore.rbw_hz = before->rbw_hz;
  restore.rbw_auto = false;
  restore.attenuation_db = before->attenuation_db;
  restore.attenuation_auto = false;
  restore.fields = RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_ATTENUATION;
  auto const restored = spectrum.configure(restore);
  EXPECT_TRUE(restored.has_value()) << restored.error().message;
}

TEST_F(TinySaHardware, DeviceSettingsListSetAndReadBack) {
  char const *const folder = std::getenv("RFBENCH_RECORD_DIR");
  std::string const recorded = folder == nullptr ? address : address + "?record=" + folder + "/tinysa_ultra_settings.jsonl";
  auto const instrument = rfbench::Instrument::open(recorded);
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const descriptors = instrument->device_settings()->describe();
  ASSERT_TRUE(descriptors.has_value());
  ASSERT_EQ(descriptors->size(), 3U);
  EXPECT_EQ((*descriptors)[0].name, "tinysa.lna");
  EXPECT_EQ((*descriptors)[1].choices, (std::vector<std::string>{"off", "on", "auto"}));
  EXPECT_NE((*descriptors)[2].flags & RFBENCH_SETTING_READ_ONLY, 0U);
  auto const result = tinysa_scenarios::settings(*instrument);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->lna_default.boolean);
  EXPECT_EQ(result->spur_default.text, "auto");
  EXPECT_GT(result->battery.integer, 3000) << "mV";
  EXPECT_LT(result->battery.integer, 5500) << "mV";
  EXPECT_TRUE(result->lna_on.boolean);
  EXPECT_EQ(result->spur_on.text, "on");
  EXPECT_FALSE(result->lna_restored.boolean);
  EXPECT_EQ(result->spur_restored.text, "auto");
  EXPECT_GT(result->generation_defaults, result->generation_start);
  EXPECT_GT(result->generation_changed, result->generation_defaults);
  auto const readonly = instrument->device_settings()->set("tinysa.battery_mv", rfbench::Value{.type = RFBENCH_VALUE_INTEGER, .integer = 1});
  ASSERT_FALSE(readonly.has_value());
  EXPECT_EQ(readonly.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  auto const trace = instrument->spectrum()->acquire(60s); // the sweep works with the settings restored
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
}

TEST_F(TinySaHardware, AbortEndsAScanAndTheDeviceStaysUsable) {
  char const *const folder = std::getenv("RFBENCH_RECORD_DIR");
  std::string const recorded = folder == nullptr ? address : address + "?record=" + folder + "/tinysa_ultra_abort_recover.jsonl";
  auto const instrument = rfbench::Instrument::open(recorded);
  ASSERT_TRUE(instrument.has_value());
  auto const spectrum = *instrument->spectrum();
  auto const before = spectrum.settings();
  ASSERT_TRUE(before.has_value());
  RfbenchSpectrumSettings slow = range(100e6, 50e6, 450);
  slow.rbw_hz = 30e3;
  slow.rbw_auto = false;
  slow.fields |= RFBENCH_SPECTRUM_RBW;
  ASSERT_TRUE(spectrum.configure(slow).has_value());
  std::atomic<bool> done = false;
  std::expected<rfbench::Result, rfbench::Error> trace = std::unexpected{rfbench::Error{.status = RFBENCH_OK, .field = 0, .message = ""}};
  std::thread scan{[&] {
    trace = spectrum.acquire(120s);
    done = true;
  }};
  std::this_thread::sleep_for(500ms);
  auto const aborted_at = std::chrono::steady_clock::now();
  while(!done) {
    instrument->abort(); // ignored until the call runs
    std::this_thread::sleep_for(10ms);
  }
  scan.join();
  EXPECT_LT(std::chrono::steady_clock::now() - aborted_at, 1s);
  ASSERT_FALSE(trace.has_value());
  EXPECT_EQ(trace.error().status, RFBENCH_ERROR_ABORTED);
  auto const again = spectrum.acquire(120s); // waits for the end of the abandoned scan, then scans again
  ASSERT_TRUE(again.has_value()) << again.error().message;
  EXPECT_EQ(again->levels().size(), 450U);
  RfbenchSpectrumSettings restore = rfbench::make_spectrum_settings();
  restore.rbw_hz = before->rbw_hz;
  restore.rbw_auto = false;
  restore.fields = RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS;
  restore.center_hz = before->center_hz;
  restore.span_hz = before->span_hz;
  restore.points = before->points;
  auto const restored = spectrum.configure(restore);
  EXPECT_TRUE(restored.has_value()) << restored.error().message;
}

TEST_F(TinySaHardware, RefusesPortsOfOtherDevicesAndASecondOpen) {
  auto const first = rfbench::Instrument::open(address);
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(rfbench::Instrument::open(address).error().status, RFBENCH_ERROR_IN_USE);
  for(auto const &port : rfbench::transport::list_usb_serial_ports()) {
    if(port.vendor_id != tinysa_vendor_id || port.product_id != tinysa_product_id) {
      auto const refused = rfbench::Instrument::open("tinysa:" + port.path);
      ASSERT_FALSE(refused.has_value());
      EXPECT_EQ(refused.error().status, RFBENCH_ERROR_INVALID_ARGUMENT) << port.path;
    }
  }
}

TEST_F(TinySaHardware, TheStrongestFmStationHasAChannelPowerAboveTheNoiseFloor) {
  // the strongest station of the FM band, which the antenna's position decides, is 100 to 330 kHz wide on the tinySA (99 % of its power)
  auto const instrument = rfbench::Instrument::open(address);
  ASSERT_TRUE(instrument.has_value());
  auto const spectrum = *instrument->spectrum();
  RfbenchSpectrumSettings band = range(97.75e6, 20.5e6, 450);
  band.rbw_hz = 100e3;
  band.rbw_auto = false;
  band.fields |= RFBENCH_SPECTRUM_RBW;
  ASSERT_TRUE(spectrum.configure(band).has_value());
  auto const scan = spectrum.acquire(60s);
  ASSERT_TRUE(scan.has_value()) << scan.error().message;
  auto const peaks = rfbench::find_peaks(*scan, 1, std::nullopt, 6.0);
  ASSERT_FALSE(peaks.empty()) << "no FM station stands 6 dB out of the band";
  double const station_hz = std::round(peaks.front().frequency_hz / 100e3) * 100e3; // FM channels lie on a 100 kHz raster
  fmt::println("  the strongest station: {:.1f} MHz", station_hz / 1e6);
  RfbenchSpectrumSettings settings = range(station_hz, 1.5e6, 450);
  settings.rbw_hz = 10e3;
  settings.rbw_auto = false;
  settings.fields |= RFBENCH_SPECTRUM_RBW;
  auto const applied = spectrum.configure(settings);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  auto const limits = spectrum.limits();
  ASSERT_TRUE(limits.has_value());
  auto const trace = spectrum.acquire(60s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  std::vector<rfbench::Measurement> const measurements{
      {.name = "C1", .type = rfbench::MeasurementType::channel_power, .center_hz = station_hz, .bandwidth_hz = 200e3},
      {.name = "O1", .type = rfbench::MeasurementType::obw, .center_hz = station_hz, .bandwidth_hz = 400e3}};
  auto const values = rfbench::evaluate(measurements, *trace, applied->rbw_hz * limits->limits.rbw_enbw_ratio);
  fmt::println("  channel power {:.1f} dBm, noise floor {:.1f} dBm in 200 kHz, OBW {:.0f} kHz", values[0].power, values[0].noise_floor,
               values[1].bandwidth_hz / 1e3);
  EXPECT_FALSE(values[0].is_near_noise_floor);
  EXPECT_GT(values[0].power, -100.0);
  EXPECT_GT(values[1].bandwidth_hz, 30e3);
  EXPECT_LT(values[1].bandwidth_hz, 350e3);
}
