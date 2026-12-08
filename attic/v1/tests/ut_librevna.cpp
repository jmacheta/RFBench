// The LibreVNA driver on recorded sessions with LibreVNA-GUI: the spectrum analyzer, the mode switches, the generator under the engine's
// safety limit, and the refusals.
#include <chrono>
#include <cmath>
#include <future>
#include <limits>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/instrument.hpp"
#include "rfbench/instrument_control.hpp"

namespace {

using namespace std::chrono_literals;

constexpr double tone_hz = 433.92e6;

[[nodiscard]] std::string replay(std::string const &name) { return "librevna:replay=" RFBENCH_TEST_DATA_DIR "/" + name; }

[[nodiscard]] RfbenchSpectrumSettings around_tone(double rbw_hz) {
  RfbenchSpectrumSettings settings = rfbench::make_spectrum_settings();
  settings.center_hz = tone_hz;
  settings.span_hz = 2e6;
  settings.rbw_hz = rbw_hz;
  settings.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_RBW;
  return settings;
}

[[nodiscard]] RfbenchSignalSourceSettings source(double level_dbm, bool on) {
  RfbenchSignalSourceSettings settings = rfbench::make_source_settings();
  settings.frequency_hz = tone_hz;
  settings.level_dbm = level_dbm;
  settings.output_on = on;
  settings.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  return settings;
}

template <class T, class Start> [[nodiscard]] std::expected<T, rfbench::Error> wait(Start start) {
  std::promise<std::expected<T, rfbench::Error>> promise;
  auto future = promise.get_future();
  start([&promise](std::expected<T, rfbench::Error> result) { promise.set_value(std::move(result)); });
  return future.get();
}

} // namespace

TEST(LibreVna, SweepsAndSwitchesBetweenTheAnalyzerAndTheGenerator) {
  auto const instrument = rfbench::Instrument::open(replay("librevna_modes.jsonl"));
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const identity = instrument->identity();
  EXPECT_EQ(identity->serial, "209D30805532");
  EXPECT_EQ(identity->firmware, "1.6.5");
  EXPECT_EQ(identity->capabilities, (std::vector<std::string>{"spectrum.v1", "signal_source.v1"}));
  EXPECT_EQ(identity->active_capabilities, std::vector<std::string>{"spectrum.v1"});
  auto const spectrum = *instrument->spectrum();
  auto const generator = *instrument->signal_source();
  auto const limits = generator.limits();
  EXPECT_EQ(limits->level_dbm.min, -40.0);
  EXPECT_EQ(limits->level_dbm.max, 0.0);
  EXPECT_EQ(spectrum.limits()->limits.rbw_hz.max, 111500.0);
  auto const applied = spectrum.configure(around_tone(10e3));
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(applied->center_hz, tone_hz);
  EXPECT_EQ(applied->span_hz, 2e6);
  EXPECT_EQ(applied->points, 1001U);
  auto const trace = spectrum.acquire(30s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  EXPECT_EQ(trace->levels().size(), 1001U);
  EXPECT_EQ(trace->spectrum()->start_hz, tone_hz - 1e6);
  EXPECT_EQ(trace->spectrum()->stop_hz, tone_hz + 1e6);
  EXPECT_EQ(trace->header.unit, RFBENCH_UNIT_DBM);
  EXPECT_EQ(trace->header.calibration, RFBENCH_CALIBRATION_INSTRUMENT);
  EXPECT_EQ(trace->header.settings_generation, applied->settings_generation);
  EXPECT_LT(trace->levels()[500], -60.0F);
  auto const generating = generator.configure(source(-40.0, false));
  ASSERT_TRUE(generating.has_value()) << generating.error().message;
  EXPECT_FALSE(generating->output_on);
  EXPECT_TRUE(instrument->take_mode_change());
  EXPECT_EQ(instrument->identity()->active_capabilities, std::vector<std::string>{"signal_source.v1"});
  EXPECT_EQ(spectrum.acquire(1s).error().status, RFBENCH_ERROR_WRONG_MODE);
  EXPECT_EQ(spectrum.settings().error().status, RFBENCH_ERROR_WRONG_MODE);
  EXPECT_EQ(generator.settings()->level_dbm, -40.0);
  EXPECT_EQ(generator.configure(source(-50.0, false)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT) << "below the device's range";
  EXPECT_EQ(generator.configure(source(5.0, false)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT) << "above it";
  RfbenchSpectrumSettings automatic = around_tone(100e3);
  automatic.rbw_auto = true;
  EXPECT_EQ(spectrum.configure(automatic).error().status, RFBENCH_ERROR_INVALID_ARGUMENT) << "no automatic RBW";
  auto const back = spectrum.configure(around_tone(100e3));
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_NE(back->settings_generation, applied->settings_generation);
  EXPECT_EQ(generator.settings().error().status, RFBENCH_ERROR_WRONG_MODE);
  EXPECT_TRUE(spectrum.acquire(30s).has_value());
}

TEST(LibreVna, TheGeneratorStaysUnderTheEnginesLimitAndGoesOff) {
  auto instrument = rfbench::Instrument::open(replay("librevna_generator.jsonl"));
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  std::promise<std::vector<std::string>> mode;
  rfbench::InstrumentControl control{*std::move(instrument), nullptr,
                                     [&mode](std::vector<std::string> capabilities) { mode.set_value(std::move(capabilities)); }};
  control.set_max_output_level(-20.0);
  auto const refused =
      wait<RfbenchSignalSourceSettings>([&](auto done) { control.signal_source()->configure(0, source(-10.0, true), std::move(done)); });
  EXPECT_EQ(refused.error().status, rfbench::safety_limit_status) << "refused before the driver sees it";
  auto const on = wait<RfbenchSignalSourceSettings>([&](auto done) { control.signal_source()->configure(0, source(-30.0, true), std::move(done)); });
  ASSERT_TRUE(on.has_value()) << on.error().message;
  EXPECT_TRUE(on->output_on);
  EXPECT_EQ(on->level_dbm, -30.0);
  EXPECT_EQ(on->frequency_hz, tone_hz);
  EXPECT_EQ(mode.get_future().get(), std::vector<std::string>{"signal_source.v1"});
  EXPECT_TRUE(wait<void>([&](auto done) { control.outputs_off(std::move(done)); }).has_value());
} // the close sends the outputs off again and disconnects, as the recording has it

TEST(LibreVna, RefusesADeviceThatAnotherProgramUsesAndAServerThatIsNoLibreVnaGui) {
  auto const busy = rfbench::Instrument::open(replay("librevna_in_use.jsonl"));
  ASSERT_FALSE(busy.has_value());
  EXPECT_EQ(busy.error().status, RFBENCH_ERROR_IN_USE);
  auto const other = rfbench::Instrument::open(replay("not_a_tinysa.jsonl"));
  ASSERT_FALSE(other.has_value());
  auto const nothing = rfbench::Instrument::open("librevna:000000000000");
  ASSERT_FALSE(nothing.has_value());
  EXPECT_EQ(nothing.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}
