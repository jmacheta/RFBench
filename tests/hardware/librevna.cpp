// The LibreVNA driver's module on the attached LibreVNA, with RFBENCH_HARDWARE=1: its spectrum analyzer, the mode switches, and its generator
// seen by the LibreSDR, whose input port 1 reaches through a 13 dB attenuator. The generator stays at or below -30 dBm and starts at -40 dBm,
// the engine's limit is -20 dBm, and every test switches the output off when it ends, also when it fails. Each test prints what it measured.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <fmt/base.h>

#include <gtest/gtest.h>

#include "rfbench/instrument.hpp"
#include "rfbench/instrument_control.hpp"
#include "rfbench/plugins.hpp"

namespace {

using namespace std::chrono_literals;

constexpr double tone_hz = 433.92e6;
constexpr double span_hz = 2e6;
constexpr double safety_limit_dbm = -20.0;
constexpr double libre_gain_db = 10.0; // the LibreSDR's gain while the generator is on

class LibreVnaHardware : public testing::Test {
protected:
  void SetUp() override {
    char const *const enabled = std::getenv("RFBENCH_HARDWARE");
    if(enabled == nullptr || std::string{enabled} != "1") {
      GTEST_SKIP() << "set RFBENCH_HARDWARE=1 to run the tests on the LibreVNA";
    }
    static auto const loaded = std::vector{rfbench::load_plugin(RFBENCH_LIBREVNA_PLUGIN_PATH), rfbench::load_plugin(RFBENCH_SOAPYSDR_PLUGIN_PATH),
                                           rfbench::load_plugin(RFBENCH_TINYSA_PLUGIN_PATH)};
    ASSERT_TRUE(loaded[0].has_value()) << loaded[0].error();
    for(rfbench::DeviceInfo const &device : rfbench::discover()) {
      if(device.driver == "librevna") {
        librevna = device.address;
      } else if(device.address.find("plutosdr") != std::string::npos && device.address.find("uri=usb") != std::string::npos) {
        libresdr = device.address;
      } else if(device.address == "tinysa:/dev/ttyACM1") {
        tinysa = device.address;
      }
    }
    if(librevna.empty()) {
      GTEST_SKIP() << "no LibreVNA was discovered";
    }
  }

  std::string librevna;
  std::string libresdr;
  std::string tinysa;
};

/**
 * Makes spectrum settings around the tone.
 *
 * @param rbw_hz the RBW, NaN to leave it
 *
 * @return the request
 */
[[nodiscard]] RfbenchSpectrumSettings around_tone(double rbw_hz) {
  RfbenchSpectrumSettings settings = rfbench::make_spectrum_settings();
  settings.center_hz = tone_hz;
  settings.span_hz = span_hz;
  settings.fields = RFBENCH_SPECTRUM_FREQUENCY;
  if(!std::isnan(rbw_hz)) {
    settings.rbw_hz = rbw_hz;
    settings.fields |= RFBENCH_SPECTRUM_RBW;
  }
  return settings;
}

/**
 * Makes a signal source request.
 *
 * @param level_dbm the level, NaN to leave it
 * @param on the output
 *
 * @return the request
 */
[[nodiscard]] RfbenchSignalSourceSettings source(double level_dbm, bool on) {
  RfbenchSignalSourceSettings settings = rfbench::make_source_settings();
  settings.frequency_hz = tone_hz;
  settings.output_on = on;
  settings.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_OUTPUT;
  if(!std::isnan(level_dbm)) {
    settings.level_dbm = level_dbm;
    settings.fields |= RFBENCH_SOURCE_LEVEL;
  }
  return settings;
}

// The highest point of a trace and the median level.
struct Peak {
  double frequency_hz;
  double level;
  double floor;
  double step_hz;
};

/**
 * Finds the highest point.
 *
 * @param trace the trace
 *
 * @return its peak and floor
 */
[[nodiscard]] Peak peak_of(rfbench::Result const &trace) {
  auto const levels = trace.levels();
  auto const highest = std::ranges::max_element(levels);
  double const step_hz = (trace.spectrum()->stop_hz - trace.spectrum()->start_hz) / static_cast<double>(levels.size() - 1);
  std::vector<float> sorted(levels.begin(), levels.end());
  std::ranges::sort(sorted);
  return {.frequency_hz = trace.spectrum()->start_hz + step_hz * static_cast<double>(highest - levels.begin()),
          .level = *highest,
          .floor = sorted[sorted.size() / 2],
          .step_hz = step_hz};
}

/**
 * Waits for a request of the control thread.
 *
 * @param start queues the request with the callback it gets
 *
 * @return its result
 */
template <class T, class Start> [[nodiscard]] std::expected<T, rfbench::Error> wait(Start start) {
  std::promise<std::expected<T, rfbench::Error>> promise;
  auto future = promise.get_future();
  start([&promise](std::expected<T, rfbench::Error> result) { promise.set_value(std::move(result)); });
  return future.get();
}

} // namespace

TEST_F(LibreVnaHardware, SweepsSwitchesModesAndRefusesLevelsOutsideItsRange) {
  // the recording of this session, without any output on, is the CI replay tests/data/librevna_modes.jsonl
  auto const recording = std::filesystem::path{RFBENCH_HARDWARE_OUTPUT_DIR} / "librevna_modes.jsonl";
  auto const instrument = rfbench::Instrument::open(librevna + "?record=" + recording.string());
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const identity = instrument->identity();
  fmt::println("{}: {} {} serial {} firmware {} hardware {}", librevna, identity->vendor, identity->model, identity->serial, identity->firmware,
               identity->options);
  auto const spectrum = *instrument->spectrum();
  auto const generator = *instrument->signal_source();
  auto const source_limits = generator.limits();
  fmt::println("generator {:.0f}-{:.0f} MHz, {:g} to {:g} dBm", source_limits->frequency_hz.min / 1e6, source_limits->frequency_hz.max / 1e6,
               source_limits->level_dbm.min, source_limits->level_dbm.max);
  auto const applied = spectrum.configure(around_tone(10e3));
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(applied->center_hz, tone_hz);
  EXPECT_EQ(applied->rbw_hz, 10e3);
  auto const trace = spectrum.acquire(30s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  EXPECT_EQ(trace->levels().size(), 1001U);
  EXPECT_EQ(trace->spectrum()->start_hz, tone_hz - span_hz / 2);
  EXPECT_EQ(trace->spectrum()->stop_hz, tone_hz + span_hz / 2);
  EXPECT_EQ(trace->header.settings_generation, applied->settings_generation);
  Peak const peak = peak_of(*trace);
  EXPECT_LT(peak.floor, -60.0);
  EXPECT_GT(peak.floor, -140.0);
  fmt::println("spectrum: 1001 points over 2 MHz, RBW 10 kHz, sweep {:.2f} s, floor {:.1f} dBm, peak {:.1f} dBm at {:.4f} MHz",
               static_cast<double>(trace->spectrum()->end.ns - trace->header.time.ns) / 1e9, peak.floor, peak.level, peak.frequency_hz / 1e6);
  // the generator mode, output off: the analyzer refuses until a configure of its own switches back
  auto const generating = generator.configure(source(-40.0, false));
  ASSERT_TRUE(generating.has_value()) << generating.error().message;
  EXPECT_FALSE(generating->output_on);
  EXPECT_EQ(instrument->identity()->active_capabilities, std::vector<std::string>{"signal_source.v1"});
  EXPECT_EQ(spectrum.acquire(1s).error().status, RFBENCH_ERROR_WRONG_MODE);
  EXPECT_EQ(spectrum.settings().error().status, RFBENCH_ERROR_WRONG_MODE);
  EXPECT_TRUE(spectrum.limits().has_value()) << "limits work in every mode";
  EXPECT_EQ(generator.settings()->level_dbm, -40.0);
  EXPECT_EQ(generator.configure(source(-50.0, false)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(generator.configure(source(5.0, false)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  auto const back = spectrum.configure(around_tone(100e3));
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_EQ(generator.settings().error().status, RFBENCH_ERROR_WRONG_MODE);
  EXPECT_TRUE(spectrum.acquire(30s).has_value());
}

TEST_F(LibreVnaHardware, TheGeneratorIsSeenByTheLibreSdrAndGoesOffWithItsController) {
  if(libresdr.empty()) {
    GTEST_SKIP() << "the LibreSDR over USB was not discovered";
  }
  auto receiver = rfbench::Instrument::open(libresdr);
  ASSERT_TRUE(receiver.has_value()) << receiver.error().message;
  RfbenchIqSettings gain = rfbench::make_iq_settings();
  gain.gain_db = libre_gain_db;
  gain.fields = RFBENCH_IQ_GAIN;
  auto const gained = receiver->iq()->configure(gain);
  ASSERT_TRUE(gained.has_value()) << gained.error().message;
  ASSERT_LE(gained->gain_db, 20.0);
  auto const sdr = *receiver->spectrum();
  RfbenchSpectrumSettings around = around_tone(std::numeric_limits<double>::quiet_NaN());
  around.points = 2001;
  around.fields |= RFBENCH_SPECTRUM_POINTS;
  ASSERT_TRUE(sdr.configure(around).has_value());
  auto const measure = [&] {
    std::optional<Peak> best;
    // the last trace of a second: a change reaches the LibreSDR in about 0.15 s, the first switch to the generator mode in about 0.5 s
    for(auto const end = std::chrono::steady_clock::now() + 1s; std::chrono::steady_clock::now() < end;) {
      auto const trace = sdr.acquire(10s);
      EXPECT_TRUE(trace.has_value());
      if(trace.has_value()) {
        best = peak_of(*trace);
      }
    }
    return *best;
  };
  Peak const quiet = measure();

  auto vna = rfbench::Instrument::open(librevna);
  ASSERT_TRUE(vna.has_value()) << vna.error().message;
  auto control = std::make_unique<rfbench::InstrumentControl>(*std::move(vna));
  control->set_max_output_level(safety_limit_dbm);
  // the output goes off at the end, whatever fails before
  struct OutputsOff {
    std::unique_ptr<rfbench::InstrumentControl> &control;
    ~OutputsOff() {
      if(control != nullptr) {
        std::ignore = wait<void>([&](auto done) { control->outputs_off(std::move(done)); });
      }
    }
  } const outputs_off{control};
  EXPECT_EQ(wait<RfbenchSignalSourceSettings>([&](auto done) { control->signal_source()->configure(0, source(-10.0, true), std::move(done)); })
                .error()
                .status,
            rfbench::safety_limit_status)
      << "above the engine's limit";
  auto const at_40 =
      wait<RfbenchSignalSourceSettings>([&](auto done) { control->signal_source()->configure(0, source(-40.0, true), std::move(done)); });
  ASSERT_TRUE(at_40.has_value()) << at_40.error().message;
  ASSERT_TRUE(at_40->output_on);
  Peak const tone_40 = measure();
  auto const at_30 =
      wait<RfbenchSignalSourceSettings>([&](auto done) { control->signal_source()->configure(0, source(-30.0, true), std::move(done)); });
  ASSERT_TRUE(at_30.has_value()) << at_30.error().message;
  Peak const tone_30 = measure();
  std::optional<Peak> antenna;
  if(!tinysa.empty()) { // the tinySA is on an antenna, not cabled: it reports only
    auto analyzer = rfbench::Instrument::open(tinysa);
    if(analyzer.has_value()) {
      RfbenchSpectrumSettings narrow = around_tone(std::numeric_limits<double>::quiet_NaN());
      narrow.points = 450;
      narrow.fields |= RFBENCH_SPECTRUM_POINTS;
      if(analyzer->spectrum()->configure(narrow).has_value()) {
        if(auto const trace = analyzer->spectrum()->acquire(30s); trace.has_value()) {
          antenna = peak_of(*trace);
        }
      }
    }
  }
  ASSERT_TRUE(wait<void>([&](auto done) { control->outputs_off(std::move(done)); }).has_value());
  Peak const off = measure();
  auto const again =
      wait<RfbenchSignalSourceSettings>([&](auto done) { control->signal_source()->configure(0, source(-40.0, true), std::move(done)); });
  ASSERT_TRUE(again.has_value()) << again.error().message;
  Peak const tone_again = measure();
  control.reset(); // closing the instrument, as the engine does when it stops, switches the output off
  Peak const closed = measure();

  fmt::println("LibreSDR at {:.0f} dB gain, {:.0f} Hz per point: quiet peak {:.1f} dBFS at {:.4f} MHz, floor {:.1f} dBFS", gained->gain_db,
               quiet.step_hz, quiet.level, quiet.frequency_hz / 1e6, quiet.floor);
  for(auto const &[name, peak] : {std::pair{"-40 dBm", tone_40}, std::pair{"-30 dBm", tone_30}, std::pair{"off", off},
                                  std::pair{"-40 dBm again", tone_again}, std::pair{"closed", closed}}) {
    fmt::println("generator {}: peak {:.1f} dBFS at {:.6f} MHz ({:+.0f} Hz), floor {:.1f} dBFS", name, peak.level, peak.frequency_hz / 1e6,
                 peak.frequency_hz - tone_hz, peak.floor);
  }
  if(antenna.has_value()) {
    fmt::println("tinySA on its antenna with the generator at -30 dBm: peak {:.1f} dBm at {:.4f} MHz, floor {:.1f} dBm", antenna->level,
                 antenna->frequency_hz / 1e6, antenna->floor);
  }
  EXPECT_LE(std::abs(tone_40.frequency_hz - tone_hz), tone_40.step_hz);
  EXPECT_LE(std::abs(tone_30.frequency_hz - tone_hz), tone_30.step_hz);
  EXPECT_GT(tone_40.level, tone_40.floor + 20.0);
  EXPECT_NEAR(tone_30.level - tone_40.level, 10.0, 2.0);
  EXPECT_LT(off.level, tone_40.level - 20.0);
  EXPECT_NEAR(tone_again.level, tone_40.level, 2.0);
  EXPECT_LT(closed.level, tone_40.level - 20.0);
}
