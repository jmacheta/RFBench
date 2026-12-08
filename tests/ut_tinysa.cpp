// The tinySA driver against recordings of a tinySA Ultra+ in tests/data: every command it sends must be the recorded one.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "rfbench/driver.hpp"
#include "rfbench/instrument.hpp"
#include "tinysa_scenarios.hpp"

namespace {

using namespace std::chrono_literals;

/**
 * Makes the address of a recorded session.
 *
 * @param name the file in tests/data
 *
 * @return the replay address
 */
[[nodiscard]] std::string replay_of(std::string const &name) { return std::string{"tinysa:replay="} + RFBENCH_TEST_DATA_DIR + "/" + name; }

/**
 * Opens a recorded session.
 *
 * @param name the file in tests/data
 *
 * @return the instrument
 */
[[nodiscard]] rfbench::Instrument open_replay(std::string const &name) {
  auto instrument = rfbench::Instrument::open(replay_of(name));
  EXPECT_TRUE(instrument.has_value()) << (instrument.has_value() ? "" : instrument.error().message);
  return std::move(instrument).value();
}

/**
 * Makes a request for a frequency range and points.
 *
 * @param start_hz the start
 * @param stop_hz the stop
 * @param points the trace points
 *
 * @return the settings
 */
[[nodiscard]] RfbenchSpectrumSettings range(double start_hz, double stop_hz, std::uint32_t points) {
  RfbenchSpectrumSettings settings = rfbench::make_spectrum_settings();
  settings.center_hz = (start_hz + stop_hz) / 2;
  settings.span_hz = stop_hz - start_hz;
  settings.points = points;
  settings.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS;
  return settings;
}

} // namespace

TEST(TinySa, IdentifiesTheDeviceFromItsShell) {
  auto const instrument = open_replay("tinysa_ultra_sweep.jsonl");
  auto const identity = instrument.identity();
  ASSERT_TRUE(identity.has_value());
  EXPECT_EQ(identity->vendor, "tinySA");
  EXPECT_EQ(identity->model, "tinySA ULTRA+ ZS407");
  EXPECT_EQ(identity->firmware, "tinySA4_v1.4-200-g26fc821");
  EXPECT_EQ(identity->options, "HW Version:V0.5.4 max2871");
  EXPECT_EQ(identity->serial, ""); // the USB serial number is not in a recording
  EXPECT_EQ(identity->capabilities, (std::vector<std::string>{"spectrum.v1", "signal_source.v1", "device_settings.v1"}));
  EXPECT_EQ(identity->active_capabilities, (std::vector<std::string>{"spectrum.v1", "device_settings.v1"}));
}

TEST(TinySa, ReportsTheLimitsOfItsModel) {
  auto const instrument = open_replay("tinysa_ultra_sweep.jsonl");
  auto const limits = instrument.spectrum()->limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_EQ(limits->limits.frequency_hz.min, 0.0); // the firmware sweeps from 0 Hz, its default start
  EXPECT_EQ(limits->limits.frequency_hz.max, 7.3e9);
  EXPECT_EQ(limits->limits.points.max, 450.0);
  EXPECT_EQ(limits->rbw_values, (std::vector<double>{200.0, 1e3, 3e3, 10e3, 30e3, 100e3, 300e3, 600e3, 850e3}));
  EXPECT_EQ(limits->limits.attenuation_db.max, 31.0);
  EXPECT_TRUE(limits->points_values.empty());
  EXPECT_EQ(limits->limits.fields, RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_ATTENUATION);
}

TEST(TinySa, ReadsTheSettingsFromTheDeviceAndAcquiresATrace) {
  auto const instrument = open_replay("tinysa_ultra_sweep.jsonl");
  auto const spectrum = *instrument.spectrum();
  auto const initial = spectrum.settings();
  ASSERT_TRUE(initial.has_value());
  EXPECT_EQ(initial->center_hz, (85957684.0 + 105957684.0) / 2);
  EXPECT_EQ(initial->span_hz, 20e6);
  EXPECT_EQ(initial->points, 450U);
  EXPECT_EQ(initial->rbw_hz, 100e3);
  EXPECT_EQ(initial->attenuation_db, 0.0);
  EXPECT_EQ(initial->settings_generation, 1U);
  auto const applied = spectrum.configure(range(75e6, 125e6, 51));
  ASSERT_TRUE(applied.has_value());
  EXPECT_EQ(applied->center_hz, 100e6);
  EXPECT_EQ(applied->span_hz, 50e6);
  EXPECT_EQ(applied->points, 51U);
  EXPECT_EQ(applied->settings_generation, 2U);
  auto const trace = spectrum.acquire(5s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  ASSERT_EQ(trace->levels().size(), 51U);
  EXPECT_EQ(trace->spectrum()->start_hz, 75e6);
  EXPECT_EQ(trace->spectrum()->stop_hz, 125e6);
  EXPECT_EQ(trace->header.settings_generation, 2U);
  EXPECT_EQ(trace->spectrum()->applied.settings_generation, 2U);
  EXPECT_EQ(trace->header.unit, RFBENCH_UNIT_DBM);
  EXPECT_EQ(trace->header.calibration, RFBENCH_CALIBRATION_INSTRUMENT);
  EXPECT_EQ(trace->header.time.source, RFBENCH_TIME_HOST);
  EXPECT_TRUE(std::isnan(trace->spectrum()->level_accuracy_db));
  EXPECT_LE(trace->header.time.ns, trace->spectrum()->end.ns);
  auto const [lowest, highest] = std::ranges::minmax_element(trace->levels());
  EXPECT_GT(*lowest, -120.0F);
  EXPECT_LT(*highest, -20.0F);
}

TEST(TinySa, RoundsTheRbwToTheDevicesSetAndReadsItBack) {
  auto const instrument = open_replay("tinysa_ultra_rbw.jsonl");
  auto const spectrum = *instrument.spectrum();
  ASSERT_TRUE(spectrum.settings().has_value());
  RfbenchSpectrumSettings request = range(90e6, 110e6, 101);
  request.rbw_hz = 30e3;
  request.rbw_auto = false;
  request.fields |= RFBENCH_SPECTRUM_RBW;
  auto const applied = spectrum.configure(request);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(applied->rbw_hz, 30e3);
  EXPECT_FALSE(applied->rbw_auto);
  EXPECT_EQ(applied->points, 101U);
  auto const trace = spectrum.acquire(5s);
  ASSERT_TRUE(trace.has_value());
  EXPECT_EQ(trace->levels().size(), 101U);
  EXPECT_EQ(trace->spectrum()->applied.rbw_hz, 30e3);
}

TEST(TinySa, AutomaticSettingsAreReadBackAfterTheTrace) {
  auto const instrument = open_replay("tinysa_ultra_attenuation.jsonl");
  auto const spectrum = *instrument.spectrum();
  ASSERT_TRUE(spectrum.settings().has_value());
  auto const result = tinysa_scenarios::attenuation(spectrum);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->manual.attenuation_db, 10.0);
  EXPECT_FALSE(result->manual.attenuation_auto);
  EXPECT_EQ(result->manual.rbw_hz, 30e3);
  EXPECT_TRUE(result->automatic.rbw_auto);
  EXPECT_TRUE(result->automatic.attenuation_auto);
  EXPECT_EQ(result->trace.levels().size(), 41U);
  EXPECT_TRUE(result->trace.spectrum()->applied.rbw_auto);
  EXPECT_GT(result->trace.header.settings_generation, 1U);
  EXPECT_EQ(result->read_again.settings_generation, result->trace.header.settings_generation);
}

TEST(TinySa, DeviceSettingsAreReadSetAndRestored) {
  auto const instrument = open_replay("tinysa_ultra_settings.jsonl");
  auto const descriptors = instrument.device_settings()->describe();
  ASSERT_TRUE(descriptors.has_value());
  ASSERT_EQ(descriptors->size(), 3U);
  EXPECT_EQ((*descriptors)[0].name, "tinysa.lna");
  EXPECT_EQ((*descriptors)[0].type, RFBENCH_VALUE_BOOL);
  EXPECT_EQ((*descriptors)[1].choices, (std::vector<std::string>{"off", "on", "auto"}));
  EXPECT_EQ((*descriptors)[2].unit, "mV");
  EXPECT_NE((*descriptors)[2].flags & RFBENCH_SETTING_READ_ONLY, 0U);
  auto const result = tinysa_scenarios::settings(instrument);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->lna_default.boolean);
  EXPECT_EQ(result->spur_default.text, "auto");
  EXPECT_EQ(result->battery.integer, 4248);
  EXPECT_TRUE(result->lna_on.boolean);
  EXPECT_EQ(result->spur_on.text, "on");
  EXPECT_FALSE(result->lna_restored.boolean);
  EXPECT_EQ(result->spur_restored.text, "auto");
  EXPECT_GT(result->generation_defaults, result->generation_start);
  EXPECT_GT(result->generation_changed, result->generation_defaults);
  auto const trace = instrument.spectrum()->acquire(30s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  EXPECT_EQ(trace->levels().size(), 450U);
}

TEST(TinySa, RefusesBadDeviceSettingsWithoutTalkingToTheDevice) {
  auto const instrument = open_replay("tinysa_ultra_sweep.jsonl");
  auto const settings = *instrument.device_settings();
  EXPECT_EQ(settings.get("tinysa.nothing").error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(settings.set("tinysa.nothing", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true}).error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(settings.set("tinysa.battery_mv", rfbench::Value{.type = RFBENCH_VALUE_INTEGER, .integer = 1}).error().status,
            RFBENCH_ERROR_INVALID_ARGUMENT)
      << "read-only";
  EXPECT_EQ(settings.set("tinysa.lna", rfbench::Value{.type = RFBENCH_VALUE_INTEGER, .integer = 1}).error().status, RFBENCH_ERROR_INVALID_ARGUMENT)
      << "wrong type";
  auto const bad_choice = settings.set("tinysa.spur_removal", rfbench::Value{.type = RFBENCH_VALUE_CHOICE, .text = "sometimes"});
  EXPECT_EQ(bad_choice.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}

TEST(TinySa, RefusesBadRequestsWithoutTalkingToTheDevice) {
  auto const instrument = open_replay("tinysa_ultra_sweep.jsonl");
  auto const spectrum = *instrument.spectrum();
  EXPECT_EQ(spectrum.configure(range(1e6, 8e9, 51)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(spectrum.configure(range(-50e3, 1e6, 51)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(spectrum.configure(range(2e6, 1e6, 51)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(spectrum.configure(range(1e6, 1e6, 51)).error().status, RFBENCH_ERROR_UNSUPPORTED) << "zero span";
  EXPECT_EQ(spectrum.configure(range(1e6, 2e6, 451)).error().field, RFBENCH_SPECTRUM_POINTS);
  EXPECT_EQ(spectrum.configure(range(1e6, 2e6, 1)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  RfbenchSpectrumSettings request = rfbench::make_spectrum_settings();
  request.attenuation_db = 32.0;
  request.attenuation_auto = false;
  request.fields = RFBENCH_SPECTRUM_ATTENUATION;
  EXPECT_EQ(spectrum.configure(request).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  request.fields = RFBENCH_SPECTRUM_DETECTOR;
  EXPECT_EQ(spectrum.configure(request).error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(spectrum.acquire(std::chrono::nanoseconds{-1}).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}

TEST(TinySa, FailsClearlyWhenItSendsWhatWasNotRecorded) {
  auto const instrument = open_replay("tinysa_ultra_sweep.jsonl");
  RfbenchSpectrumSettings request = range(75e6, 125e6, 51);
  request.rbw_hz = 30e3;
  request.rbw_auto = false;
  request.fields |= RFBENCH_SPECTRUM_RBW;
  auto const error = instrument.spectrum()->configure(request).error();
  EXPECT_EQ(error.status, RFBENCH_ERROR_DEVICE);
  EXPECT_NE(error.message.find("the driver sent \"rbw 30\\r\", the recording has \"rbw\\r\""), std::string::npos) << error.message;
}

TEST(TinySa, SynchronizesWithTheShellBeforeTheFirstCommand) {
  auto const instrument = open_replay("tinysa_ultra_garbage.jsonl"); // the first empty line is answered with bytes that are no text
  EXPECT_TRUE(instrument.spectrum()->settings().has_value());
}

TEST(TinySa, RefusesADeviceThatIsNoTinySa) {
  auto const instrument = rfbench::Instrument::open(replay_of("not_a_tinysa.jsonl"));
  ASSERT_FALSE(instrument.has_value());
  EXPECT_EQ(instrument.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_NE(instrument.error().message.find("NanoVNA-H 1.2"), std::string::npos);
}

TEST(TinySa, RefusesAddressesThatAreNoTinySa) {
  EXPECT_EQ(rfbench::Instrument::open("tinysa:/dev/null").error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(rfbench::Instrument::open("tinysa:/dev/null?speed=1").error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(rfbench::Instrument::open("tinysa:/nonexistent").error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(rfbench::Instrument::open("tinysa:replay=/nonexistent.jsonl").error().status, RFBENCH_ERROR_DEVICE);
}

TEST(TinySa, ATimeoutLeavesTheScanRunningAndAnAbortEndsTheCall) {
  auto const instrument = open_replay("tinysa_ultra_abort.jsonl"); // the device never answers the scan
  auto const spectrum = *instrument.spectrum();
  ASSERT_TRUE(spectrum.settings().has_value());
  ASSERT_TRUE(spectrum.configure(range(75e6, 125e6, 51)).has_value());
  EXPECT_EQ(spectrum.acquire(20ms).error().status, RFBENCH_ERROR_TIMEOUT);
  EXPECT_EQ(spectrum.acquire(20ms).error().status, RFBENCH_ERROR_TIMEOUT) << "the scan is not sent again";
  std::atomic<bool> done = false;
  std::expected<rfbench::Result, rfbench::Error> trace = std::unexpected{rfbench::Error{.status = RFBENCH_OK, .field = 0, .message = ""}};
  std::thread scan{[&] {
    trace = spectrum.acquire(60s);
    done = true;
  }};
  auto const started = std::chrono::steady_clock::now();
  while(!done) {
    instrument.abort(); // ignored until the call runs
    std::this_thread::sleep_for(5ms);
  }
  scan.join();
  EXPECT_LT(std::chrono::steady_clock::now() - started, 5s);
  ASSERT_FALSE(trace.has_value());
  EXPECT_EQ(trace.error().status, RFBENCH_ERROR_ABORTED);
  auto const resync_started = std::chrono::steady_clock::now();
  EXPECT_EQ(spectrum.acquire(0ns).error().status, RFBENCH_ERROR_TIMEOUT) << "the shell answers with the scan's leftovers, and the timeout is 0";
  EXPECT_LT(std::chrono::steady_clock::now() - resync_started, 1s);
  auto const next = spectrum.acquire(5s);
  ASSERT_TRUE(next.has_value()) << next.error().message; // the shell is synchronized again, and the scan is sent again
  EXPECT_EQ(next->levels().size(), 51U);
}

TEST(TinySa, AScanAfterAnAbortReadsTheFirmwaresMinus100) {
  auto const instrument = open_replay("tinysa_ultra_abort_recover.jsonl"); // 450 points at 30 kHz; both scans have a "-:.000000e+01" level
  auto const spectrum = *instrument.spectrum();
  RfbenchSpectrumSettings slow = range(75e6, 125e6, 450);
  slow.rbw_hz = 30e3;
  slow.rbw_auto = false;
  slow.fields |= RFBENCH_SPECTRUM_RBW;
  ASSERT_TRUE(spectrum.configure(slow).has_value());
  std::atomic<bool> done = false;
  std::expected<rfbench::Result, rfbench::Error> trace = std::unexpected{rfbench::Error{.status = RFBENCH_OK, .field = 0, .message = ""}};
  std::thread scan{[&] {
    trace = spectrum.acquire(60s);
    done = true;
  }};
  while(!done) {
    instrument.abort(); // ignored until the call runs
    std::this_thread::sleep_for(5ms);
  }
  scan.join();
  ASSERT_FALSE(trace.has_value());
  EXPECT_EQ(trace.error().status, RFBENCH_ERROR_ABORTED);
  auto const again = spectrum.acquire(60s);
  ASSERT_TRUE(again.has_value()) << again.error().message;
  ASSERT_EQ(again->levels().size(), 450U);
  EXPECT_EQ(std::ranges::count(again->levels(), -100.0F), 1);
}

TEST(TinySa, ReadingTheSettingsAsksTheDeviceNothingAndLeavesAScanRunning) {
  auto const instrument = open_replay("tinysa_ultra_pending.jsonl"); // the scan is silent for one read
  auto const spectrum = *instrument.spectrum();
  ASSERT_TRUE(spectrum.configure(range(75e6, 125e6, 51)).has_value());
  EXPECT_EQ(spectrum.acquire(0ns).error().status, RFBENCH_ERROR_TIMEOUT);
  auto const settings = spectrum.settings(); // the recording has no command here
  ASSERT_TRUE(settings.has_value()) << settings.error().message;
  EXPECT_EQ(settings->points, 51U);
  EXPECT_EQ(settings->settings_generation, 2U);
  auto const trace = spectrum.acquire(5s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  EXPECT_EQ(trace->levels().size(), 51U);
  EXPECT_EQ(trace->header.settings_generation, 2U);
}

TEST(TinySa, AFailedReadbackStillCountsTheChangeAndKeepsTheSettingsThatApply) {
  auto const instrument = open_replay("tinysa_ultra_readback.jsonl");
  auto const spectrum = *instrument.spectrum();
  RfbenchSpectrumSettings request = range(75e6, 125e6, 51);
  request.rbw_hz = 30e3;
  request.rbw_auto = false;
  request.fields |= RFBENCH_SPECTRUM_RBW;
  auto const first = spectrum.configure(request); // `rbw` reads 30kHz, `attenuate` answers something else
  ASSERT_FALSE(first.has_value());
  EXPECT_EQ(first.error().status, RFBENCH_ERROR_DEVICE);
  auto settings = spectrum.settings().value();
  EXPECT_EQ(settings.settings_generation, 2U);
  EXPECT_EQ(settings.points, 51U);
  EXPECT_EQ(settings.rbw_hz, 30e3) << "what was read before the failure";
  request = rfbench::make_spectrum_settings();
  request.rbw_hz = 100e3;
  request.rbw_auto = false;
  request.fields = RFBENCH_SPECTRUM_RBW;
  ASSERT_FALSE(spectrum.configure(request).has_value()); // `rbw` answers something else than a bandwidth
  settings = spectrum.settings().value();
  EXPECT_EQ(settings.settings_generation, 3U) << "the device may have taken the command";
  auto const trace = spectrum.acquire(5s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  EXPECT_EQ(trace->header.settings_generation, 3U);
  EXPECT_EQ(trace->spectrum()->applied.settings_generation, 3U);
}

TEST(TinySa, ADeviceThatDisappearsMidScanIsDisconnectedAndStaysSo) {
  auto const instrument = open_replay("tinysa_ultra_eof.jsonl");
  auto const spectrum = *instrument.spectrum();
  ASSERT_TRUE(spectrum.configure(range(75e6, 125e6, 51)).has_value());
  EXPECT_EQ(spectrum.acquire(5s).error().status, RFBENCH_ERROR_DISCONNECTED);
  EXPECT_EQ(spectrum.acquire(5s).error().status, RFBENCH_ERROR_DISCONNECTED);
  EXPECT_EQ(spectrum.configure(range(80e6, 90e6, 51)).error().status, RFBENCH_ERROR_DISCONNECTED);
  EXPECT_TRUE(spectrum.settings().has_value()) << "what the driver knows needs no device";
}

TEST(TinySa, AFailingPortMidScanIsADeviceError) {
  auto const instrument = open_replay("tinysa_ultra_error.jsonl");
  auto const spectrum = *instrument.spectrum();
  ASSERT_TRUE(spectrum.configure(range(75e6, 125e6, 51)).has_value());
  auto const error = spectrum.acquire(5s).error();
  EXPECT_EQ(error.status, RFBENCH_ERROR_DEVICE);
  EXPECT_EQ(error.message, "read: Input/output error");
}

TEST(TinySa, AbortWhenNothingRunsIsIgnored) {
  auto const instrument = open_replay("tinysa_ultra_sweep.jsonl");
  instrument.abort();
  EXPECT_TRUE(instrument.spectrum()->settings().has_value());
}

namespace {

/**
 * Makes a generator request.
 *
 * @param fields the groups to change
 * @param frequency_hz the frequency
 * @param level_dbm the level
 * @param on the output
 *
 * @return the settings
 */
[[nodiscard]] RfbenchSignalSourceSettings generator(std::uint64_t fields, double frequency_hz, double level_dbm, bool on) {
  RfbenchSignalSourceSettings settings = rfbench::make_source_settings();
  settings.fields = fields;
  settings.frequency_hz = frequency_hz;
  settings.level_dbm = level_dbm;
  settings.output_on = on;
  return settings;
}

} // namespace

TEST(TinySa, TheGeneratorIsAModeOfItsOwnWhoseOutputGoesOffBeforeTheAnalyzerComesBack) {
  auto const instrument = open_replay("tinysa_ultra_generator.jsonl"); // written by hand, see its first line
  auto const source = *instrument.signal_source();
  auto const spectrum = *instrument.spectrum();
  auto const limits = source.limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_EQ(limits->frequency_hz.max, 900e6);
  EXPECT_EQ(limits->level_dbm.min, -115.0);
  EXPECT_EQ(limits->level_dbm.max, -19.0);
  EXPECT_EQ(source.settings().error().status, RFBENCH_ERROR_WRONG_MODE);
  EXPECT_FALSE(instrument.take_mode_change());

  constexpr std::uint64_t all = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  auto const on = source.configure(generator(all, 100e6, -30.0, true));
  ASSERT_TRUE(on.has_value()) << on.error().message;
  EXPECT_EQ(on->frequency_hz, 100e6);
  EXPECT_EQ(on->level_dbm, -30.0);
  EXPECT_TRUE(on->output_on);
  EXPECT_TRUE(instrument.take_mode_change());
  EXPECT_EQ(instrument.identity()->active_capabilities, (std::vector<std::string>{"signal_source.v1", "device_settings.v1"}));
  EXPECT_EQ(spectrum.settings().error().status, RFBENCH_ERROR_WRONG_MODE);
  EXPECT_EQ(spectrum.acquire(1s).error().status, RFBENCH_ERROR_WRONG_MODE);
  EXPECT_TRUE(spectrum.limits().has_value());

  EXPECT_EQ(source.configure(generator(RFBENCH_SOURCE_LEVEL, 0.0, -40.0, false))->level_dbm, -40.0);
  ASSERT_TRUE(instrument.outputs_off().has_value());
  EXPECT_FALSE(source.settings()->output_on);
  EXPECT_TRUE(source.configure(generator(RFBENCH_SOURCE_OUTPUT, 0.0, 0.0, true))->output_on);

  auto const analyzer = spectrum.configure(range(75e6, 125e6, 51)); // the output goes off first
  ASSERT_TRUE(analyzer.has_value()) << analyzer.error().message;
  EXPECT_TRUE(analyzer->rbw_auto);
  EXPECT_EQ(analyzer->rbw_hz, 850e3);
  EXPECT_TRUE(instrument.take_mode_change());
  EXPECT_EQ(source.settings().error().status, RFBENCH_ERROR_WRONG_MODE);
  ASSERT_TRUE(instrument.outputs_off().has_value()); // the analyzer has no output on: nothing is sent
}

TEST(TinySa, TheGeneratorIsOffWhenTheInstrumentOpensAndCloses) {
  // the replay enforces the order: `output off` is the first thing sent at open, and closing the instrument at the end sends it again
  auto const instrument = open_replay("tinysa_ultra_generator_close.jsonl");
  auto const source = *instrument.signal_source();
  ASSERT_TRUE(source.limits().has_value()) << "the limits are readable in every mode";
  EXPECT_EQ(source.settings().error().status, RFBENCH_ERROR_WRONG_MODE); // the analyzer mode, whose output is off
  constexpr std::uint64_t all = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  auto const on = source.configure(generator(all, 145e6, -50.0, true)); // mode, frequency, level, and the output on goes last
  ASSERT_TRUE(on.has_value()) << on.error().message;
  EXPECT_TRUE(on->output_on);
  EXPECT_TRUE(instrument.take_mode_change());
  ASSERT_TRUE(instrument.outputs_off().has_value()); // sends `output off`, the next command of the recording
  EXPECT_FALSE(source.settings()->output_on);
  ASSERT_TRUE(instrument.outputs_off().has_value()) << "still in the generator mode, so `output off` is sent again";
}

TEST(TinySa, RefusesGeneratorSettingsOutsideItsRangeWithoutSwitchingModes) {
  auto const instrument = open_replay("tinysa_ultra_sweep.jsonl");
  auto const source = *instrument.signal_source();
  EXPECT_EQ(source.configure(generator(RFBENCH_SOURCE_LEVEL, 0.0, -18.0, true)).error().field, RFBENCH_SOURCE_LEVEL);
  EXPECT_EQ(source.configure(generator(RFBENCH_SOURCE_LEVEL, 0.0, std::nan(""), true)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(source.configure(generator(RFBENCH_SOURCE_FREQUENCY, 1e9, 0.0, true)).error().field, RFBENCH_SOURCE_FREQUENCY);
  EXPECT_EQ(source.configure(generator(1ULL << 10U, 0.0, 0.0, true)).error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_FALSE(instrument.take_mode_change());
  EXPECT_TRUE(instrument.spectrum()->settings().has_value());
}
