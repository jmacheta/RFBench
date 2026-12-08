// The FSH driver on an attached R&S FSH, with RFBENCH_HARDWARE=1: over USB, where it is discovered, and over the LAN at RFBENCH_FSH_HOST when
// that is set. Its RF input sees only the tracking generator's port through an attenuator, and the generator stays off in the spectrum
// analyzer mode, so the levels checked are the input's own noise, which follows the RBW and the attenuation. RFBENCH_RECORD_DIR=<dir> also
// records the sessions of the settings test and the VNA test there, the replays tests/data/fsh_spectrum.jsonl and fsh_vna.jsonl. Each test prints
// what it measured.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <expected>
#include <future>
#include <memory>
#include <numbers>
#include <ranges>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <fmt/base.h>

#include <gtest/gtest.h>

#include "rfbench/instrument.hpp"
#include "rfbench/instrument_control.hpp"
#include "rfbench/plugins.hpp"
#include "rfbench/transport/scpi.hpp"
#include "rfbench/transport/tcp_socket.hpp"

namespace {

using namespace std::chrono_literals;

// The connection a test runs over: "usb" for the FSH discovered on USB, "lan" for the one at RFBENCH_FSH_HOST.
class FshHardware : public testing::TestWithParam<std::string> {
protected:
  void SetUp() override {
    char const *const enabled = std::getenv("RFBENCH_HARDWARE"); // NOLINT(concurrency-mt-unsafe): nothing sets the environment
    if(enabled == nullptr || std::string{enabled} != "1") {
      GTEST_SKIP() << "set RFBENCH_HARDWARE=1 to run the tests on the FSH";
    }
    if(GetParam() == "lan") {
      char const *const host = std::getenv("RFBENCH_FSH_HOST"); // NOLINT(concurrency-mt-unsafe): as above
      if(host == nullptr) {
        GTEST_SKIP() << "set RFBENCH_FSH_HOST=<address> to run the tests on the FSH over the LAN";
      }
      address = std::string{"fsh:"} + host;
      return;
    }
    for(rfbench::DeviceInfo const &device : rfbench::discover()) {
      if(device.driver == "fsh") {
        address = device.address;
      }
    }
    if(address.empty()) {
      GTEST_SKIP() << "no FSH was discovered on USB";
    }
  }

  std::string address;
};

/**
 * Makes a request for a sweep with the RMS detector and the given RBW, attenuation and preamplifier.
 *
 * @param rbw_hz the RBW
 * @param attenuation_db the attenuation
 *
 * @return the request
 */
[[nodiscard]] RfbenchSpectrumSettings noise(double rbw_hz, double attenuation_db) {
  RfbenchSpectrumSettings settings = rfbench::make_spectrum_settings();
  settings.center_hz = 1e9;
  settings.span_hz = 10e6;
  settings.rbw_hz = rbw_hz;
  settings.vbw_hz = 1e3;
  settings.detector = RFBENCH_DETECTOR_RMS;
  settings.trace_mode = RFBENCH_TRACE_CLEAR_WRITE;
  settings.average_count = 1;
  settings.reference_level_dbm = -40;
  settings.attenuation_db = attenuation_db;
  settings.preamp = false;
  settings.sweep_time_auto = true;
  settings.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_VBW | RFBENCH_SPECTRUM_DETECTOR |
                    RFBENCH_SPECTRUM_TRACE_MODE | RFBENCH_SPECTRUM_REFERENCE_LEVEL | RFBENCH_SPECTRUM_ATTENUATION | RFBENCH_SPECTRUM_PREAMP |
                    RFBENCH_SPECTRUM_SWEEP_TIME;
  return settings;
}

/**
 * Tells the median level of a trace.
 *
 * @param trace the trace
 *
 * @return its median in dBm
 */
[[nodiscard]] double median(rfbench::Result const &trace) {
  std::vector<float> sorted(trace.levels().begin(), trace.levels().end());
  if(sorted.empty()) {
    return std::nan("");
  }
  std::ranges::sort(sorted);
  return sorted[sorted.size() / 2];
}

/**
 * Takes one trace with the given settings.
 *
 * @param spectrum the analyzer
 * @param settings the request
 *
 * @return the median level of the trace
 */
[[nodiscard]] double floor_with(rfbench::Spectrum const &spectrum, RfbenchSpectrumSettings const &settings) {
  auto const applied = spectrum.configure(settings);
  EXPECT_TRUE(applied.has_value()) << applied.error().message;
  auto const trace = spectrum.acquire(30s);
  EXPECT_TRUE(trace.has_value()) << trace.error().message;
  return trace.has_value() ? median(*trace) : std::nan("");
}

/**
 * Makes a request for a vector sweep of S12 and S22 from 100 MHz to 3 GHz at the given stimulus level.
 *
 * @param stimulus_dbm the tracking generator's level
 *
 * @return the request
 */
[[nodiscard]] RfbenchSParametersSettings through(double stimulus_dbm) {
  RfbenchSParametersSettings settings = rfbench::make_s_parameters_settings();
  settings.start_hz = 100e6;
  settings.stop_hz = 3e9;
  settings.if_bandwidth_hz = 10e3;
  settings.stimulus_level_dbm = stimulus_dbm;
  settings.parameters = RFBENCH_S_PARAMETER(1, 2) | RFBENCH_S_PARAMETER(2, 2);
  settings.average_count = 1;
  settings.fields = RFBENCH_S_PARAMETERS_FREQUENCY | RFBENCH_S_PARAMETERS_IF_BANDWIDTH | RFBENCH_S_PARAMETERS_STIMULUS_LEVEL |
                    RFBENCH_S_PARAMETERS_PARAMETERS | RFBENCH_S_PARAMETERS_AVERAGING;
  return settings;
}

/**
 * Tells the mean magnitude of a parameter in dB.
 *
 * @param values the parameter's points
 *
 * @return the mean of 20 log10 |S|
 */
[[nodiscard]] double mean_db(std::span<std::complex<float> const> values) {
  double sum = 0.0;
  for(std::complex<float> const value : values) {
    sum += 20.0 * std::log10(std::abs(value));
  }
  return values.empty() ? std::nan("") : sum / static_cast<double>(values.size());
}

/**
 * Asks the FSH at an address which mode it is in, over a connection of its own.
 *
 * @param address the driver's address, fsh:<host>
 *
 * @return the reply to INST?, or an empty string when there was none
 */
[[nodiscard]] std::string mode_of(std::string const &address) {
  auto connected = rfbench::transport::TcpSocket::connect(address.substr(4), 5555, 5000ms);
  if(!connected.has_value()) {
    return {};
  }
  rfbench::transport::Scpi scpi{std::make_unique<rfbench::transport::TcpSocket>(std::move(*connected)),
                                {.terminator = "\n", .error_query = "SYST:ERR?", .errors = rfbench::transport::ScpiErrors::queue, .timeout = 5s},
                                [] { return false; }};
  auto const mode = scpi.query("INST?");
  return mode.has_value() ? *mode : std::string{};
}

/**
 * Waits for the answer of an engine call.
 *
 * @param start starts the call with the function that takes its answer
 *
 * @return the answer
 */
template <class T, class Start> [[nodiscard]] std::expected<T, rfbench::Error> wait_for_result(Start start) {
  std::promise<std::expected<T, rfbench::Error>> promise;
  auto future = promise.get_future();
  start([&promise](std::expected<T, rfbench::Error> result) { promise.set_value(std::move(result)); });
  if(future.wait_for(90s) != std::future_status::ready) {
    ADD_FAILURE() << "no answer in 90 s";
    std::abort();
  }
  return future.get();
}

} // namespace

TEST_P(FshHardware, IdentifiesItselfAndItsOptions) {
  auto const instrument = rfbench::Instrument::open(address);
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const identity = instrument->identity();
  ASSERT_TRUE(identity.has_value());
  fmt::println("{}: {} {} serial {} firmware {} options {}", GetParam(), identity->vendor, identity->model, identity->serial, identity->firmware,
               identity->options);
  EXPECT_EQ(identity->vendor, "Rohde & Schwarz");
  EXPECT_TRUE(identity->model.starts_with("FSH"));
  EXPECT_FALSE(identity->serial.empty());
  bool const vector_option = identity->options.find("K42") != std::string::npos;
  auto const expected = vector_option ? std::vector<std::string>{"spectrum.v1", "device_settings.v1", "s_parameters.v1"}
                                      : std::vector<std::string>{"spectrum.v1", "device_settings.v1"};
  EXPECT_EQ(identity->capabilities, expected);
  EXPECT_EQ(identity->active_capabilities, (std::vector<std::string>{"spectrum.v1", "device_settings.v1"}));
  auto const limits = instrument->spectrum()->limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_EQ(limits->limits.points.max, 631.0);
}

TEST_P(FshHardware, AppliesEverySettingAndReadsItBack) {
  char const *const folder = std::getenv("RFBENCH_RECORD_DIR"); // NOLINT(concurrency-mt-unsafe): nothing sets the environment
  bool const record = folder != nullptr && GetParam() == "usb";
  auto const instrument = rfbench::Instrument::open(record ? address + "?record=" + folder + "/fsh_spectrum.jsonl" : address);
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const spectrum = *instrument->spectrum();
  RfbenchSpectrumSettings settings = noise(30e3, 10);
  settings.center_hz = 433.92e6;
  settings.span_hz = 2e6;
  settings.vbw_hz = 10e3;
  settings.detector = RFBENCH_DETECTOR_PEAK;
  settings.trace_mode = RFBENCH_TRACE_AVERAGE;
  settings.average_count = 4;
  settings.reference_level_dbm = -30;
  settings.reference_level_offset_db = 0;
  settings.input_impedance_ohm = 50;
  settings.frequency_reference = RFBENCH_REFERENCE_INTERNAL;
  settings.points = 631;
  settings.fields |= RFBENCH_SPECTRUM_REFERENCE_LEVEL_OFFSET | RFBENCH_SPECTRUM_INPUT_IMPEDANCE | RFBENCH_SPECTRUM_FREQUENCY_REFERENCE |
                     RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_TRIGGER;
  settings.trigger.position = 0;
  auto const applied = spectrum.configure(settings);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(applied->center_hz, 433.92e6);
  EXPECT_EQ(applied->span_hz, 2e6);
  EXPECT_EQ(applied->rbw_hz, 30e3);
  EXPECT_FALSE(applied->rbw_auto);
  EXPECT_EQ(applied->vbw_hz, 10e3);
  EXPECT_EQ(applied->detector, RFBENCH_DETECTOR_PEAK);
  EXPECT_EQ(applied->trace_mode, RFBENCH_TRACE_AVERAGE);
  EXPECT_EQ(applied->average_count, 4U);
  EXPECT_EQ(applied->reference_level_dbm, -30.0);
  EXPECT_EQ(applied->attenuation_db, 10.0);
  EXPECT_FALSE(applied->attenuation_auto);
  EXPECT_FALSE(applied->preamp);
  EXPECT_EQ(applied->input_impedance_ohm, 50.0);
  EXPECT_EQ(applied->trigger.mode, RFBENCH_TRIGGER_MODE_AUTO);
  auto const trace = spectrum.acquire(30s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  EXPECT_EQ(trace->levels().size(), 631U);
  EXPECT_EQ(trace->spectrum()->start_hz, 432.92e6);
  EXPECT_EQ(trace->spectrum()->stop_hz, 434.92e6);
  EXPECT_EQ(trace->header.settings_generation, applied->settings_generation);
  EXPECT_EQ(trace->header.flags & RFBENCH_RESULT_OVERLOAD, 0U);
  fmt::println("{}: average of 4 sweeps in {:.2f} s, median {:.1f} dBm", GetParam(),
               static_cast<double>(trace->spectrum()->end.ns - trace->header.time.ns) / 1e9, median(*trace));
  // the refusals change nothing
  for(auto const &[field, change] : std::vector<std::pair<std::uint64_t, void (*)(RfbenchSpectrumSettings &)>>{
          {RFBENCH_SPECTRUM_FREQUENCY, [](RfbenchSpectrumSettings &request) { request.center_hz = 25e9; }},
          {RFBENCH_SPECTRUM_RBW, [](RfbenchSpectrumSettings &request) { request.rbw_hz = 7e3; }},
          {RFBENCH_SPECTRUM_ATTENUATION, [](RfbenchSpectrumSettings &request) { request.attenuation_db = 7; }},
          {RFBENCH_SPECTRUM_POINTS, [](RfbenchSpectrumSettings &request) { request.points = 1001; }},
      }) {
    RfbenchSpectrumSettings refused = settings;
    change(refused);
    auto const result = spectrum.configure(refused);
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().field, field) << result.error().message;
  }
  auto const after = spectrum.settings();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->center_hz, 433.92e6);
  EXPECT_EQ(after->rbw_hz, 30e3);
  EXPECT_EQ(after->settings_generation, applied->settings_generation);
  RfbenchSpectrumSettings automatic = rfbench::make_spectrum_settings();
  automatic.rbw_auto = automatic.vbw_auto = automatic.attenuation_auto = true;
  automatic.trace_mode = RFBENCH_TRACE_CLEAR_WRITE;
  automatic.average_count = 1;
  automatic.fields = RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_VBW | RFBENCH_SPECTRUM_ATTENUATION | RFBENCH_SPECTRUM_TRACE_MODE;
  auto const coupled = spectrum.configure(automatic);
  ASSERT_TRUE(coupled.has_value()) << coupled.error().message;
  EXPECT_TRUE(coupled->rbw_auto);
  EXPECT_TRUE(coupled->vbw_auto);
  EXPECT_TRUE(coupled->attenuation_auto);
  EXPECT_GT(coupled->settings_generation, applied->settings_generation);
}

TEST_P(FshHardware, TheNoiseFloorFollowsTheRbwAndTheAttenuation) {
  auto const instrument = rfbench::Instrument::open(address);
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const spectrum = *instrument->spectrum();
  double const narrow = floor_with(spectrum, noise(10e3, 0));
  double const wide = floor_with(spectrum, noise(1e6, 0));
  double const attenuated = floor_with(spectrum, noise(10e3, 20));
  RfbenchSpectrumSettings amplified = noise(10e3, 0);
  amplified.preamp = true;
  double const preamp = floor_with(spectrum, amplified);
  fmt::println("{}: noise at 1 GHz, RMS: RBW 10 kHz {:.1f} dBm, 1 MHz {:.1f} dBm, 10 kHz with 20 dB attenuation {:.1f} dBm, with the preamplifier "
               "{:.1f} dBm",
               GetParam(), narrow, wide, attenuated, preamp);
  EXPECT_NEAR(wide - narrow, 20.0, 3.0); // 10 log(1 MHz / 10 kHz), with the narrow and the wide filters' noise bandwidths differing
  EXPECT_NEAR(attenuated - narrow, 20.0, 3.0);
  EXPECT_LT(preamp, narrow - 5.0);
  EXPECT_LT(narrow, -100.0); // the displayed average noise level of the FSH at 10 kHz is near -120 dBm
}

TEST_P(FshHardware, AZeroSpanTraceSpansItsSweepTime) {
  auto const instrument = rfbench::Instrument::open(address);
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const spectrum = *instrument->spectrum();
  RfbenchSpectrumSettings settings = noise(100e3, 10);
  settings.span_hz = 0;
  settings.sweep_time_s = 0.5;
  settings.sweep_time_auto = false;
  auto const applied = spectrum.configure(settings);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(applied->span_hz, 0.0);
  EXPECT_EQ(applied->sweep_time_s, 0.5);
  auto const trace = spectrum.acquire(30s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  double const took_s = static_cast<double>(trace->spectrum()->end.ns - trace->header.time.ns) / 1e9;
  fmt::println("{}: a zero span sweep of 0.5 s took {:.3f} s", GetParam(), took_s);
  EXPECT_EQ(trace->spectrum()->start_hz, 1e9);
  EXPECT_EQ(trace->spectrum()->stop_hz, 1e9);
  EXPECT_GE(took_s, 0.5);
  EXPECT_LT(took_s, 3.0);
}

TEST_P(FshHardware, AbortEndsALongSweepAndTheNextTraceComes) {
  auto const instrument = rfbench::Instrument::open(address);
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const spectrum = *instrument->spectrum();
  RfbenchSpectrumSettings slow = noise(100e3, 10);
  slow.sweep_time_s = 5;
  slow.sweep_time_auto = false;
  ASSERT_TRUE(spectrum.configure(slow).has_value());
  std::atomic<bool> done = false;
  std::expected<rfbench::Result, rfbench::Error> trace = std::unexpected{rfbench::Error{.status = RFBENCH_OK, .field = 0, .message = ""}};
  std::thread sweep{[&] {
    trace = spectrum.acquire(30s);
    done = true;
  }};
  std::this_thread::sleep_for(500ms);
  auto const aborted_at = std::chrono::steady_clock::now();
  while(!done) {
    instrument->abort(); // ignored until the call runs
    std::this_thread::sleep_for(10ms);
  }
  sweep.join();
  EXPECT_LT(std::chrono::steady_clock::now() - aborted_at, 1s);
  ASSERT_FALSE(trace.has_value());
  EXPECT_EQ(trace.error().status, RFBENCH_ERROR_ABORTED);
  auto const again = spectrum.acquire(30s); // waits for the end of the abandoned sweep and delivers it
  ASSERT_TRUE(again.has_value()) << again.error().message;
  EXPECT_EQ(again->levels().size(), 631U);
}

TEST_P(FshHardware, AnExternalTriggerThatNeverComesTimesOutAndFreeRunReturns) {
  auto const instrument = rfbench::Instrument::open(address);
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const spectrum = *instrument->spectrum();
  RfbenchSpectrumSettings settings = noise(100e3, 10);
  settings.trigger.source = RFBENCH_TRIGGER_SOURCE_EXTERNAL;
  settings.trigger.mode = RFBENCH_TRIGGER_MODE_NORMAL;
  settings.trigger.slope = RFBENCH_SLOPE_FALLING;
  settings.fields |= RFBENCH_SPECTRUM_TRIGGER;
  auto const armed = spectrum.configure(settings);
  ASSERT_TRUE(armed.has_value()) << armed.error().message;
  EXPECT_EQ(armed->trigger.source, RFBENCH_TRIGGER_SOURCE_EXTERNAL);
  EXPECT_EQ(armed->trigger.slope, RFBENCH_SLOPE_FALLING);
  auto const waiting = spectrum.acquire(2s);
  ASSERT_FALSE(waiting.has_value());
  EXPECT_EQ(waiting.error().status, RFBENCH_ERROR_TIMEOUT);
  settings.trigger.source = RFBENCH_TRIGGER_SOURCE_CHANNEL;
  settings.trigger.mode = RFBENCH_TRIGGER_MODE_AUTO;
  settings.fields = RFBENCH_SPECTRUM_TRIGGER;
  ASSERT_TRUE(spectrum.configure(settings).has_value());
  auto const trace = spectrum.acquire(30s);
  EXPECT_TRUE(trace.has_value()) << trace.error().message;
}

// The tracking generator drives port 2, and port 1 measures it through the 10 dB attenuator: S12 is the attenuator's loss and phase at any
// stimulus level, S22 is a passive reflection, and the analyzer leaves the generator off when it goes back to
// the spectrum analyzer mode.
TEST_P(FshHardware, ReadsItsPowerSourceAndBatteryAndRefusesToSetThem) {
  char const *const folder = std::getenv("RFBENCH_RECORD_DIR"); // NOLINT(concurrency-mt-unsafe): nothing sets the environment
  bool const record = folder != nullptr && GetParam() == "lan";
  auto const instrument = rfbench::Instrument::open(record ? address + "?record=" + folder + "/fsh_settings.jsonl" : address);
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const settings = instrument->device_settings();
  ASSERT_TRUE(settings.has_value());
  auto const descriptors = settings->describe();
  ASSERT_TRUE(descriptors.has_value()) << descriptors.error().message;
  ASSERT_EQ(descriptors->size(), 2U);
  EXPECT_EQ((*descriptors)[0].choices, (std::vector<std::string>{"mains", "battery"}));
  auto const source = settings->get("fsh.power_source");
  ASSERT_TRUE(source.has_value()) << source.error().message;
  auto const battery = settings->get("fsh.battery_percent");
  ASSERT_TRUE(battery.has_value()) << battery.error().message;
  fmt::println("{}: powered by {}, battery {} %", GetParam(), source->text, battery->number);
  EXPECT_TRUE(source->text == "mains" || source->text == "battery") << source->text;
  EXPECT_TRUE(std::isnan(battery->number) || (battery->number >= 0 && battery->number <= 100)) << battery->number;
  auto const refused = settings->set("fsh.battery_percent", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = 50});
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}

TEST_P(FshHardware, TheVnaMeasuresTheThroughOfThePadAndLeavesTheGeneratorOff) {
  {
    char const *const folder = std::getenv("RFBENCH_RECORD_DIR"); // NOLINT(concurrency-mt-unsafe): nothing sets the environment
    bool const record = folder != nullptr && GetParam() == "usb";
    auto const instrument = rfbench::Instrument::open(record ? address + "?record=" + folder + "/fsh_vna.jsonl" : address);
    ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
    auto const vna = instrument->s_parameters();
    if(!vna.has_value()) {
      GTEST_SKIP() << "the FSH has no vector network analyzer (K42)";
    }
    auto const limits = vna->limits();
    ASSERT_TRUE(limits.has_value()) << limits.error().message;
    EXPECT_EQ(limits->parameters, RFBENCH_S_PARAMETER(1, 2) | RFBENCH_S_PARAMETER(2, 2));
    EXPECT_EQ(limits->stimulus_level_dbm.max, 0.0);
    auto const applied = vna->configure(through(-20.0));
    ASSERT_TRUE(applied.has_value()) << applied.error().message;
    EXPECT_EQ(applied->stimulus_level_dbm, -20.0);
    EXPECT_EQ(applied->if_bandwidth_hz, 10e3);
    EXPECT_EQ(instrument->identity()->active_capabilities, (std::vector<std::string>{"s_parameters.v1", "device_settings.v1"}));
    EXPECT_TRUE(instrument->device_settings()->get("fsh.battery_percent").has_value()); // the settings answer in this mode too
    auto const sweep = vna->acquire(60s);
    ASSERT_TRUE(sweep.has_value()) << sweep.error().message;
    auto const s12 = sweep->s_parameter(RFBENCH_S_PARAMETER(1, 2));
    auto const s22 = sweep->s_parameter(RFBENCH_S_PARAMETER(2, 2));
    ASSERT_EQ(s12.size(), 631U);
    ASSERT_EQ(s22.size(), 631U);
    EXPECT_DOUBLE_EQ(sweep->s_parameters()->start_hz, 100e6);
    EXPECT_DOUBLE_EQ(sweep->s_parameters()->stop_hz, 3e9);
    double const loss = mean_db(s12);
    double const reflection = std::ranges::max(s22 | std::views::transform([](std::complex<float> value) { return std::abs(value); }));
    fmt::println("{}: S12 {:.2f} dB, |S22| at most {:.3f}", GetParam(), loss, reflection);
    EXPECT_NEAR(loss, -10.0, 1.5);
    EXPECT_LT(reflection, 1.1); // passive, within the factory calibration's error
    std::vector<std::complex<float>> const first(s12.begin(), s12.end());
    auto const quieter = vna->configure(through(-30.0));
    ASSERT_TRUE(quieter.has_value()) << quieter.error().message;
    auto const again = vna->acquire(60s);
    ASSERT_TRUE(again.has_value()) << again.error().message;
    auto const s12_quieter = again->s_parameter(RFBENCH_S_PARAMETER(1, 2));
    ASSERT_EQ(s12_quieter.size(), first.size());
    double const quieter_loss = mean_db(s12_quieter);
    double phase_change = 0.0; // the largest phase difference of a point between the two levels, in degrees
    for(std::size_t i = 0; i < first.size(); ++i) {
      phase_change = std::max(phase_change, std::abs(std::arg(s12_quieter[i] / first[i])) * 180.0 / std::numbers::pi);
    }
    fmt::println("{}: S12 at -30 dBm {:.2f} dB, phase within {:.1f} deg of -20 dBm", GetParam(), quieter_loss, phase_change);
    EXPECT_NEAR(quieter_loss, loss, 0.5);
    EXPECT_LT(phase_change, 10.0);
  }
  EXPECT_EQ(mode_of(address), "SAN");
}

// A configure aborted while the analyzer enters its network analyzer leaves the mode unknown, and closing still leaves the generator off.
TEST_P(FshHardware, AConfigureAbortedInTheModeSwitchClosesWithTheGeneratorOff) {
  {
    auto const instrument = rfbench::Instrument::open(address);
    ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
    auto const vna = instrument->s_parameters();
    if(!vna.has_value()) {
      GTEST_SKIP() << "the FSH has no vector network analyzer (K42)";
    }
    std::atomic<bool> done = false;
    std::expected<RfbenchSParametersSettings, rfbench::Error> applied =
        std::unexpected{rfbench::Error{.status = RFBENCH_OK, .field = 0, .message = ""}};
    std::thread configure{[&] {
      applied = vna->configure(through(-30.0));
      done = true;
    }};
    std::this_thread::sleep_for(1500ms); // INST NAN takes about 5 s
    while(!done) {
      instrument->abort();
      std::this_thread::sleep_for(10ms);
    }
    configure.join();
    ASSERT_FALSE(applied.has_value());
    EXPECT_EQ(applied.error().status, RFBENCH_ERROR_ABORTED);
    EXPECT_EQ(instrument->identity()->active_capabilities, std::vector<std::string>{"device_settings.v1"});
  }
  EXPECT_EQ(mode_of(address), "SAN");
}

// With the engine's output limit at -25 dBm, a stimulus of -20 dBm never reaches the analyzer and -30 dBm sweeps; closing the engine leaves
// the analyzer in the spectrum analyzer mode, without its generator.
TEST_P(FshHardware, TheEngineRefusesAStimulusAboveItsLimitAndClosesWithTheGeneratorOff) {
  {
    auto opened = rfbench::Instrument::open(address);
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    if(!opened->s_parameters().has_value()) {
      GTEST_SKIP() << "the FSH has no vector network analyzer (K42)";
    }
    auto control = std::make_unique<rfbench::InstrumentControl>(*std::move(opened));
    control->set_max_output_level(-25.0);
    auto const refused =
        wait_for_result<RfbenchSParametersSettings>([&](auto done) { control->s_parameters()->configure(0, through(-20.0), std::move(done)); });
    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error().status, rfbench::safety_limit_status);
    EXPECT_EQ(mode_of(address), "SAN");
    auto const applied =
        wait_for_result<RfbenchSParametersSettings>([&](auto done) { control->s_parameters()->configure(0, through(-30.0), std::move(done)); });
    ASSERT_TRUE(applied.has_value()) << applied.error().message;
    auto const sweep =
        wait_for_result<std::shared_ptr<rfbench::Result const>>([&](auto done) { control->s_parameters()->acquire(0, 60s, std::move(done)); });
    ASSERT_TRUE(sweep.has_value()) << sweep.error().message;
    double const loss = mean_db((*sweep)->s_parameter(RFBENCH_S_PARAMETER(1, 2)));
    fmt::println("{}: S12 through the engine at -30 dBm {:.2f} dB", GetParam(), loss);
    EXPECT_NEAR(loss, -10.0, 1.5);
  }
  EXPECT_EQ(mode_of(address), "SAN");
}

INSTANTIATE_TEST_SUITE_P(Connections, FshHardware, testing::Values("usb", "lan"), [](auto const &info) { return info.param; });
