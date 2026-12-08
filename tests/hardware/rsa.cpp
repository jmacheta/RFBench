// The RSA driver on an attached RSA507A, with RFBENCH_HARDWARE=1. The RF input has an antenna, so the tests only receive; the tracking generator and
// the GNSS antenna power are never switched on, and every test closes the analyzer at its end, also when it fails. Each test prints what it measured.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <fmt/format.h>

#include <gtest/gtest.h>

#include "rfbench/buffer_pool.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/markers.hpp"
#include "support.hpp"

namespace {

using namespace std::chrono_literals;
using rfbench::hardware::Clock;
using rfbench::hardware::read_for;
using rfbench::hardware::Reading;
using rfbench::hardware::sweep;

constexpr double rate_tolerance = 0.05; // of the samples counted against the sample rate over the seconds read
constexpr double impedance_ohm = 50.0;

class RsaHardware : public testing::Test {
protected:
  void SetUp() override {
    char const *const enabled = std::getenv("RFBENCH_HARDWARE");
    if(enabled == nullptr || std::string{enabled} != "1") {
      GTEST_SKIP() << "set RFBENCH_HARDWARE=1 to run the tests on the RSA507A";
    }
    for(rfbench::DeviceInfo const &device : rfbench::discover()) {
      if(device.driver == "rsa") {
        address = device.address;
      }
    }
    if(address.empty()) {
      GTEST_SKIP() << "no RSA was discovered";
    }
  }

  /** Opens the analyzer into the fixture, which closes it with the test, also when the test fails; a failure ends the test. */
  void open() {
    auto opened = rfbench::Instrument::open(address);
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    instrument.emplace(*std::move(opened));
  }

  std::optional<rfbench::Instrument> instrument;
  std::string address;
};

/**
 * Takes the median of the levels of a trace.
 *
 * @param trace the levels
 *
 * @return the median in dBm, a robust measure of the noise floor when a few points hold signals
 */
[[nodiscard]] double median_dbm(std::span<float const> trace) {
  if(trace.empty()) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  std::vector<float> levels{trace.begin(), trace.end()};
  std::ranges::nth_element(levels, levels.begin() + static_cast<std::ptrdiff_t>(levels.size() / 2));
  return static_cast<double>(levels.at(levels.size() / 2));
}

/**
 * Averages traces in power.
 *
 * @param spectrum the configured spectrum
 * @param count the traces to take
 *
 * @return the mean levels in dBm of every point, empty when a trace failed
 */
[[nodiscard]] std::vector<float> average_dbm(rfbench::Spectrum const &spectrum, int count) {
  std::vector<double> power_mw;
  for(int taken = 0; taken < count; ++taken) {
    auto const trace = spectrum.acquire(30s);
    if(!trace.has_value()) {
      ADD_FAILURE() << trace.error().message;
      return {};
    }
    power_mw.resize(trace->levels().size(), 0.0);
    for(std::size_t index = 0; index < power_mw.size(); ++index) {
      power_mw[index] += std::pow(10.0, static_cast<double>(trace->levels()[index]) / 10.0) / count;
    }
  }
  std::vector<float> levels;
  for(double const mw : power_mw) {
    levels.push_back(static_cast<float>(10.0 * std::log10(mw)));
  }
  return levels;
}

/**
 * Measures the noise floor in the FM band, where the stations are few and weak and the median of the points is the floor.
 *
 * @param instrument the analyzer
 * @param reference_level_dbm the reference level
 * @param preamp whether the preamp is on
 *
 * @return the median level in dBm
 */
[[nodiscard]] double floor_dbm(rfbench::Instrument const &instrument, double reference_level_dbm, bool preamp) {
  rfbench::Value value;
  value.type = RFBENCH_VALUE_BOOL;
  value.boolean = preamp;
  EXPECT_TRUE(instrument.device_settings()->set("rsa.preamp", value).has_value());
  RfbenchSpectrumSettings request = rfbench::make_spectrum_settings();
  request.fields = RFBENCH_SPECTRUM_REFERENCE_LEVEL;
  request.reference_level_dbm = reference_level_dbm;
  EXPECT_TRUE(instrument.spectrum()->configure(request).has_value());
  auto const [trace, seconds] = sweep(*instrument.spectrum(), 80e6, 110e6, 1201, 100e3, RFBENCH_DETECTOR_RMS);
  return trace.levels().empty() ? std::numeric_limits<double>::quiet_NaN() : median_dbm(trace.levels());
}

} // namespace

TEST_F(RsaHardware, DiscoveryListsTheAnalyzerWithoutOpeningIt) {
  auto const devices = rfbench::discover();
  ASSERT_EQ(devices.size(), 1U);
  EXPECT_EQ(devices[0].address, "rsa:" + devices[0].serial);
  EXPECT_EQ(devices[0].vendor, "Tektronix");
  fmt::println("{}: {} {}", devices[0].address, devices[0].vendor, devices[0].model);
}

TEST_F(RsaHardware, OpensWithTheOutputsOffAndReportsItsIdentityAndLimits) {
  ASSERT_NO_FATAL_FAILURE(open());
  auto const identity = instrument->identity();
  ASSERT_TRUE(identity.has_value());
  EXPECT_EQ(identity->vendor, "Tektronix");
  EXPECT_EQ(identity->capabilities, (std::vector<std::string>{"spectrum.v1", "iq.v1", "signal_source.v1", "device_settings.v1"}));
  EXPECT_EQ(identity->active_capabilities, (std::vector<std::string>{"spectrum.v1", "signal_source.v1", "device_settings.v1"}));
  EXPECT_TRUE(instrument->has_outputs());
  auto const spectrum = instrument->spectrum()->limits();
  auto const iq = instrument->iq()->limits();
  ASSERT_TRUE(spectrum.has_value() && iq.has_value());
  EXPECT_EQ(spectrum->limits.points.min, 801.0);
  EXPECT_GE(spectrum->limits.span_hz.max, 40e6);
  EXPECT_EQ(iq->sample_rate_hz.max, 56e6);
  fmt::println(
      "{} {} {} firmware '{}', options '{}': {:.0f} kHz to {:.1f} GHz; spectrum: span {:.0f} kHz to {:.2f} GHz, RBW {:.0f} Hz to {:.0f} MHz, "
      "{:.0f} to {:.0f} points; IQ: {:.3f} to {:.0f} MS/s",
      identity->vendor, identity->model, identity->serial, identity->firmware, identity->options, spectrum->limits.frequency_hz.min / 1e3,
      spectrum->limits.frequency_hz.max / 1e9, spectrum->limits.span_hz.min / 1e3, spectrum->limits.span_hz.max / 1e9, spectrum->limits.rbw_hz.min,
      spectrum->limits.rbw_hz.max / 1e6, spectrum->limits.points.min, spectrum->limits.points.max, iq->sample_rate_hz.min / 1e6,
      iq->sample_rate_hz.max / 1e6);
}

TEST_F(RsaHardware, TheFmBandShowsStationsOnTheRaster) {
  // 80 to 110 MHz is one acquisition of the library's; 1201 points are 25 kHz apart and four of them lie in each bin of the 100 kHz raster of the
  // stations. The antenna is weak indoors, so the preamp is on, the reference level low and 60 traces are averaged in power.
  constexpr double raster_hz = 100e3;
  constexpr int traces = 60;
  ASSERT_NO_FATAL_FAILURE(open());
  rfbench::Value preamp;
  preamp.type = RFBENCH_VALUE_BOOL;
  preamp.boolean = true;
  ASSERT_TRUE(instrument->device_settings()->set("rsa.preamp", preamp).has_value());
  RfbenchSpectrumSettings level = rfbench::make_spectrum_settings();
  level.fields = RFBENCH_SPECTRUM_REFERENCE_LEVEL;
  level.reference_level_dbm = -50.0;
  ASSERT_TRUE(instrument->spectrum()->configure(level).has_value());
  auto const [first, seconds] = sweep(*instrument->spectrum(), 80e6, 110e6, 1201, 30e3, RFBENCH_DETECTOR_RMS);
  ASSERT_FALSE(first.levels().empty());
  EXPECT_EQ(first.header.unit, RFBENCH_UNIT_DBM);
  std::vector<float> const averaged = average_dbm(*instrument->spectrum(), traces);
  ASSERT_EQ(averaged.size(), first.levels().size());
  double const floor_dbm = median_dbm(averaged);
  // a station is a raster frequency that stands out of its neighborhood by more than the noise of the average (under 1 dB) and than both its
  // neighbors on the raster
  std::string shown;
  int stations = 0;
  auto const excess_at = [&](double frequency_hz) {
    return static_cast<double>(
        rfbench::hardware::station_excess_db(averaged, first.spectrum()->start_hz, first.spectrum()->stop_hz, frequency_hz, raster_hz));
  };
  for(double frequency_hz = 82e6; frequency_hz <= 108e6 + 1; frequency_hz += raster_hz) {
    double const excess_db = excess_at(frequency_hz);
    if(excess_db >= 6.0 && excess_db > excess_at(frequency_hz - raster_hz) && excess_db >= excess_at(frequency_hz + raster_hz)) {
      ++stations;
      shown += fmt::format(" {:.1f} MHz {:.1f} dB", frequency_hz / 1e6, excess_db);
    }
  }
  fmt::println("{}: 80-110 MHz in {:.3f} s, {} traces averaged, noise floor {:.1f} dBm; {} stations on the 100 kHz raster (each within 100 kHz), "
               "over their neighborhood:{}",
               address, seconds, traces, floor_dbm, stations, shown);
  EXPECT_GE(stations, 3) << "stations at least 6 dB above the noise of their neighborhood";
  EXPECT_LT(seconds, 5.0) << "one acquisition of the library's";
}

TEST_F(RsaHardware, ASpanOf40MHzIsOneAcquisitionAndAWiderOneTakesTheLibrarySeconds) {
  ASSERT_NO_FATAL_FAILURE(open());
  auto const [narrow, narrow_seconds] = sweep(*instrument->spectrum(), 78e6, 118e6, 801, 300e3, RFBENCH_DETECTOR_PEAK);
  auto const [wide, wide_seconds] = sweep(*instrument->spectrum(), 48e6, 148e6, 801, 300e3, RFBENCH_DETECTOR_PEAK);
  ASSERT_FALSE(narrow.levels().empty() || wide.levels().empty());
  fmt::println("40 MHz: {:.3f} s, 100 MHz: {:.3f} s, the second one from {:.1f} to {:.1f} MHz", narrow_seconds, wide_seconds,
               wide.spectrum()->start_hz / 1e6, wide.spectrum()->stop_hz / 1e6);
  EXPECT_LT(narrow_seconds, 1.0);
  EXPECT_EQ(wide.spectrum()->start_hz, 48e6);
  EXPECT_EQ(wide.spectrum()->stop_hz, 148e6);
}

TEST_F(RsaHardware, StreamsIqAtSeveralRatesWithoutGaps) {
  ASSERT_NO_FATAL_FAILURE(open());
  auto const iq = *instrument->iq();
  for(double const rate_hz : {56e6, 28e6, 14e6, 7e6, 3.5e6}) {
    SCOPED_TRACE(rate_hz);
    RfbenchIqSettings request = rfbench::make_iq_settings();
    request.fields = RFBENCH_IQ_FREQUENCY | RFBENCH_IQ_SAMPLE_RATE | RFBENCH_IQ_REFERENCE_LEVEL;
    request.center_hz = 98e6;
    request.sample_rate_hz = rate_hz;
    request.reference_level_dbm = -30.0;
    auto const applied = iq.configure(request);
    ASSERT_TRUE(applied.has_value()) << applied.error().message;
    EXPECT_EQ(applied->sample_rate_hz, rate_hz);
    EXPECT_NEAR(applied->bandwidth_hz, rate_hz * 5.0 / 7.0, 1.0);
    ASSERT_TRUE(iq.start().has_value());
    Reading const reading = read_for(iq, applied->settings_generation, 2s);
    iq.stop();
    double const measured_hz = static_cast<double>(reading.samples) / reading.seconds;
    fmt::println("{:.1f} MS/s: {} samples in {:.3f} s = {:.3f} MS/s, {} gaps, {:.1f} dB re 1 V^2", rate_hz / 1e6, reading.samples, reading.seconds,
                 measured_hz / 1e6, reading.gaps, reading.power_dbfs);
    // 56 MS/s is the limit of the host's USB: a gap there is flagged, and the counts below stay true to it
    EXPECT_TRUE(rate_hz > 28e6 || reading.gaps == 0U);
    EXPECT_TRUE(reading.contiguous);
    EXPECT_NEAR(measured_hz, rate_hz, rate_hz * rate_tolerance);
  }
}

TEST_F(RsaHardware, TheIqPowerAgreesWithTheNativeSpectrum) {
  // the FM band around 98 MHz at the reference level -30 dBm: the power of 10 MHz of IQ samples, from the full scale of the block, against the power
  // that the averaged spectrum's bins add up to over the same 10 MHz; each bin counts for its own spacing, which is also its RBW
  constexpr double band_hz = 10e6;
  constexpr std::uint32_t points = 801;
  ASSERT_NO_FATAL_FAILURE(open());
  RfbenchSpectrumSettings level = rfbench::make_spectrum_settings();
  level.fields = RFBENCH_SPECTRUM_REFERENCE_LEVEL;
  level.reference_level_dbm = -30.0;
  ASSERT_TRUE(instrument->spectrum()->configure(level).has_value());
  auto const [first, seconds] = sweep(*instrument->spectrum(), 93e6, 103e6, points, band_hz / (points - 1), RFBENCH_DETECTOR_RMS);
  ASSERT_FALSE(first.levels().empty());
  double spectrum_mw = 0.0;
  for(float const mean_level : average_dbm(*instrument->spectrum(), 30)) {
    spectrum_mw += std::pow(10.0, static_cast<double>(mean_level) / 10.0);
  }
  RfbenchIqSettings request = rfbench::make_iq_settings();
  request.fields = RFBENCH_IQ_FREQUENCY | RFBENCH_IQ_SAMPLE_RATE | RFBENCH_IQ_REFERENCE_LEVEL;
  request.center_hz = 98e6;
  request.sample_rate_hz = 14e6;
  request.reference_level_dbm = -30.0;
  auto const iq = *instrument->iq();
  auto const applied = iq.configure(request);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  ASSERT_TRUE(iq.start().has_value());
  rfbench::BufferPool pool{1U << 20U};
  double power = 0.0;
  std::uint64_t count = 0;
  double full_scale = 0.0;
  for(int block = 0; block < 100; ++block) {
    auto memory = pool.try_acquire((1U << 16U) * sizeof(std::complex<float>));
    ASSERT_TRUE(static_cast<bool>(memory));
    auto const result = iq.read(1s, std::move(memory));
    ASSERT_TRUE(result.has_value()) << result.error().message;
    full_scale = result->iq()->full_scale;
    for(std::complex<float> const sample : result->channel<std::complex<float>>(0)) {
      power += std::norm(sample);
    }
    count += result->data.count;
  }
  iq.stop();
  double const mean_square = power / static_cast<double>(count);
  double const iq_dbm = applied->reference_level_dbm + 10.0 * std::log10(mean_square / (full_scale * full_scale));
  double const peak_volts_dbm = 10.0 * std::log10(mean_square / (2.0 * impedance_ohm) * 1e3);
  double const spectrum_dbm = 10.0 * std::log10(spectrum_mw);
  fmt::println("band of 10 MHz around 98 MHz: IQ {:.2f} dBm (peak volts into 50 ohm: {:.2f} dBm), spectrum {:.2f} dBm, difference {:.2f} dB", iq_dbm,
               peak_volts_dbm, spectrum_dbm, iq_dbm - spectrum_dbm);
  EXPECT_NEAR(iq_dbm, peak_volts_dbm, 0.01);
  EXPECT_NEAR(iq_dbm, spectrum_dbm, 2.0);
}

TEST_F(RsaHardware, TheReferenceLevelAndThePreampMoveTheNoiseFloorAsDocumented) {
  // doc/rsa507a.md: the reference level alone barely moves the floor, the preamp lowers it by about 20 dB, and with the preamp it stops falling
  // below a reference level of -50 dBm
  ASSERT_NO_FATAL_FAILURE(open());
  double const off_zero = floor_dbm(*instrument, 0.0, false);
  double const off_high = floor_dbm(*instrument, -10.0, false);
  double const off_low = floor_dbm(*instrument, -50.0, false);
  double const on_mid = floor_dbm(*instrument, -30.0, true);
  double const on_50 = floor_dbm(*instrument, -50.0, true);
  double const on_70 = floor_dbm(*instrument, -70.0, true);
  fmt::println("noise floor, median of 80 to 110 MHz at RBW 100 kHz: preamp off: {:.1f} dBm at 0 dBm, {:.1f} at -10, {:.1f} at -50; "
               "preamp on: {:.1f} at -30, {:.1f} at -50, {:.1f} at -70",
               off_zero, off_high, off_low, on_mid, on_50, on_70);
  EXPECT_LT(std::abs(off_high - off_low), 6.0) << "the reference level alone barely moves it";
  EXPECT_GT(off_zero, off_high + 5.0) << "above -10 dBm the automatic attenuator follows the reference level, and the floor follows it";
  EXPECT_LT(on_50, off_low - 15.0) << "the preamp lowers it by about 20 dB";
  EXPECT_LT(on_50, on_mid - 2.0) << "with it a lower reference level lowers the floor further";
  EXPECT_LT(std::abs(on_70 - on_50), 3.0) << "down to -50 dBm, where it stops falling";
}

TEST_F(RsaHardware, TheGeneratorAndTheGnssAntennaPowerAreOff) {
  ASSERT_NO_FATAL_FAILURE(open());
  auto const generator = instrument->signal_source()->settings();
  ASSERT_TRUE(generator.has_value()) << generator.error().message;
  EXPECT_FALSE(generator->output_on);
  auto const power = instrument->device_settings()->get("rsa.gnss_antenna_power");
  ASSERT_TRUE(power.has_value()) << power.error().message;
  EXPECT_FALSE(power->boolean);
  auto const descriptors = instrument->device_settings()->describe();
  ASSERT_TRUE(descriptors.has_value());
  auto const flagged = std::ranges::find(*descriptors, std::string{"rsa.gnss_antenna_power"}, &rfbench::SettingDescriptor::name);
  ASSERT_NE(flagged, descriptors->end());
  EXPECT_NE(flagged->flags & RFBENCH_SETTING_OUTPUT, 0U);
  ASSERT_TRUE(instrument->outputs_off().has_value());
  EXPECT_FALSE(instrument->signal_source()->settings()->output_on);
}

TEST_F(RsaHardware, ReadsTheStateOfTheAnalyzer) {
  ASSERT_NO_FATAL_FAILURE(open());
  auto const settings = *instrument->device_settings();
  std::string shown;
  for(char const *name :
      {"rsa.over_temperature", "rsa.warmed_up", "rsa.alignment_needed", "rsa.preamp", "rsa.attenuation_auto", "rsa.attenuation_db"}) {
    auto const value = settings.get(name);
    ASSERT_TRUE(value.has_value()) << name << ": " << value.error().message;
    shown += fmt::format(" {}={}", name, value->type == RFBENCH_VALUE_BOOL ? (value->boolean ? "true" : "false") : std::to_string(value->integer));
  }
  auto const reference = settings.get("rsa.frequency_reference");
  ASSERT_TRUE(reference.has_value());
  EXPECT_EQ(reference->text, "internal");
  auto const trace = instrument->spectrum()->acquire(30s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  fmt::println("{};{} frequency_reference={}; the trace is calibration {} (0 instrument, 2 relative)", address, shown, reference->text,
               static_cast<int>(trace->header.calibration));
  EXPECT_EQ(settings.get("rsa.over_temperature")->boolean, false);
}

TEST_F(RsaHardware, ClosesAndReopens) {
  for(int round = 0; round < 2; ++round) {
    instrument.reset();
    ASSERT_NO_FATAL_FAILURE(open());
    auto const trace = instrument->spectrum()->acquire(30s);
    ASSERT_TRUE(trace.has_value()) << "round " << round << ": " << trace.error().message;
    EXPECT_FALSE(trace->levels().empty());
    auto const devices = rfbench::discover();
    EXPECT_TRUE(std::ranges::contains(devices, address, &rfbench::DeviceInfo::address)) << "an open analyzer is still listed";
    fmt::println("round {}: {} points, {:.1f} MHz to {:.1f} MHz", round, trace->levels().size(), trace->spectrum()->start_hz / 1e6,
                 trace->spectrum()->stop_hz / 1e6);
  }
}
