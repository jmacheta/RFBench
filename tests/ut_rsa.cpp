// The RSA driver on a fake of the vendor library's function table, which the loader hands over: discovery, the modes, the settings' mapping to the
// library's structures and back, the refusals, the tracking generator and the GNSS power, the device settings. No library and no analyzer.
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <expected>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/instrument.hpp"

#include "rsa_api.hpp"

namespace vendor = RSA_API;

namespace {

using namespace std::chrono_literals;

constexpr double quiet_nan = std::numeric_limits<double>::quiet_NaN();
constexpr std::uint64_t tick_rate = 112'000'000;
constexpr std::int64_t epoch_s = 1'700'000'000; // the fake's reference time at timestamp 0
constexpr int block_pairs = 65536;
constexpr std::string_view serial = "B0FAKE1";

/**
 * Makes the settings the library starts with.
 *
 * @return the settings
 */
[[nodiscard]] vendor::Spectrum_Settings default_settings() {
  vendor::Spectrum_Settings settings{};
  settings.span = 40e6;
  settings.rbw = 300e3;
  settings.vbw = 300e3;
  settings.traceLength = 801;
  return settings;
}

// The state of the fake analyzer, and the calls it got; the fake functions below are the library's.
struct Fake {
  std::vector<std::string> calls;
  int loads = 0;
  std::string version = "1.0.0014";
  bool connected = false;
  vendor::ReturnStatus connect_status = vendor::noError;
  bool tg_installed = true;
  bool gnss_installed = true;
  bool tg_enabled = false;
  double tg_level = quiet_nan;
  vendor::ReturnStatus tg_level_status = vendor::noError;
  bool gnss_enabled = false;
  bool gnss_power = false;
  double center = 1.5e9;
  double reference = 0.0;
  double attenuator = -20.0;
  bool auto_attenuation = true;
  bool preamp = false;
  vendor::FREQREF_SOURCE source = vendor::FRS_INTERNAL;
  bool external_reference_fails = false;
  bool alignment_needed = true;
  bool warmed_up = false;
  bool over_temperature = false;
  vendor::REFTIME_SRC time_source = vendor::RTSRC_SYSTEM;
  vendor::Spectrum_Limits limits{.maxSpan = 7.5e9,
                                 .minSpan = 1e3,
                                 .maxRBW = 10e6,
                                 .minRBW = 10.0,
                                 .maxVBW = 10e6,
                                 .minVBW = 1.0,
                                 .maxTraceLength = 64001,
                                 .minTraceLength = 801};
  vendor::Spectrum_Settings settings = default_settings();
  vendor::Spectrum_Settings last_set{};
  std::array<bool, 3> trace_on{true, false, false};
  std::array<vendor::SpectrumDetectors, 3> trace_detector{vendor::SpectrumDetector_PosPeak, vendor::SpectrumDetector_NegPeak,
                                                          vendor::SpectrumDetector_AverageVRMS};
  int waits_needed = 0; // SPECTRUM_WaitForTraceReady calls that find the trace not ready
  std::uint16_t trace_status = 0;
  bool spectrum_enabled = false;
  double iq_bandwidth = 0.0;
  bool streaming = false;
  std::uint32_t block_status = 0;
  std::uint64_t block_ticks = 1'120'000'000;
  std::uint64_t skipped_ticks = 0; // added before the next block, as the time of lost samples
  vendor::ReturnStatus run_status = vendor::noError;
  bool time_fails = false; // REFTIME_GetTimeFromTimestamp answers with an error
};

Fake fake;

/**
 * Tells whether the fake got a call.
 *
 * @param call the call's name
 *
 * @return true when it is in the log
 */
[[nodiscard]] bool called(std::string const &call) { return std::ranges::contains(fake.calls, call); }

/**
 * Finds the first call of a name in the log.
 *
 * @param call the call's name
 *
 * @return its position, -1 when it was not made
 */
[[nodiscard]] std::ptrdiff_t index_of(std::string const &call) {
  auto const found = std::ranges::find(fake.calls, call);
  return found == fake.calls.end() ? -1 : found - fake.calls.begin();
}

/**
 * Tells the sample rate the fake picks for the bandwidth it was given.
 *
 * @return the rate, 56 MS/s over a power of two
 */
[[nodiscard]] double iq_rate() {
  double rate = 56e6;
  while(rate * 5.0 / 7.0 / 2.0 >= fake.iq_bandwidth && rate > 13e3) {
    rate /= 2.0;
  }
  return rate;
}

// The library's functions, one for each entry of the driver's table, which rsa_api.hpp declares.
namespace fk {

vendor::ReturnStatus note(char const *call, vendor::ReturnStatus status = vendor::noError) {
  fake.calls.emplace_back(call);
  return status;
}

vendor::ReturnStatus ALIGN_GetAlignmentNeeded(bool *needed) {
  *needed = fake.alignment_needed;
  return vendor::noError;
}
vendor::ReturnStatus ALIGN_GetWarmupStatus(bool *warmed) {
  *warmed = fake.warmed_up;
  return vendor::noError;
}
vendor::ReturnStatus CONFIG_GetAutoAttenuationEnable(bool *enable) {
  *enable = fake.auto_attenuation;
  return vendor::noError;
}
vendor::ReturnStatus CONFIG_GetCenterFreq(double *center) {
  *center = fake.center;
  return vendor::noError;
}
vendor::ReturnStatus CONFIG_GetFrequencyReferenceSource(vendor::FREQREF_SOURCE *source) {
  *source = fake.source;
  return vendor::noError;
}
vendor::ReturnStatus CONFIG_GetMaxCenterFreq(double *maximum) {
  *maximum = 7.5e9;
  return vendor::noError;
}
vendor::ReturnStatus CONFIG_GetMinCenterFreq(double *minimum) {
  *minimum = 9e3;
  return vendor::noError;
}
vendor::ReturnStatus CONFIG_GetRFAttenuator(double *value) {
  *value = fake.attenuator;
  return vendor::noError;
}
vendor::ReturnStatus CONFIG_GetRFPreampEnable(bool *enable) {
  *enable = fake.preamp;
  return vendor::noError;
}
vendor::ReturnStatus CONFIG_GetReferenceLevel(double *level) {
  *level = fake.reference;
  return vendor::noError;
}
vendor::ReturnStatus CONFIG_Preset() { return note("CONFIG_Preset"); }
vendor::ReturnStatus CONFIG_SetAutoAttenuationEnable(bool enable) {
  fake.auto_attenuation = enable;
  return note("CONFIG_SetAutoAttenuationEnable");
}
vendor::ReturnStatus CONFIG_SetCenterFreq(double center) {
  fake.center = center;
  return note("CONFIG_SetCenterFreq");
}
vendor::ReturnStatus CONFIG_SetFrequencyReferenceSource(vendor::FREQREF_SOURCE source) {
  if(fake.external_reference_fails && source == vendor::FRS_EXTREF) {
    return note("CONFIG_SetFrequencyReferenceSource(external)", vendor::errorFailed);
  }
  fake.source = source;
  return note("CONFIG_SetFrequencyReferenceSource");
}
vendor::ReturnStatus CONFIG_SetRFAttenuator(double value) {
  fake.attenuator = value;
  return note("CONFIG_SetRFAttenuator");
}
vendor::ReturnStatus CONFIG_SetRFPreampEnable(bool enable) {
  fake.preamp = enable;
  return note("CONFIG_SetRFPreampEnable");
}
vendor::ReturnStatus CONFIG_SetReferenceLevel(double level) {
  fake.reference = level;
  return note("CONFIG_SetReferenceLevel");
}
vendor::ReturnStatus DEVICE_Connect(int) {
  if(fake.connect_status == vendor::noError) {
    fake.connected = true;
  }
  return note("DEVICE_Connect", fake.connect_status);
}
vendor::ReturnStatus DEVICE_Disconnect() {
  fake.connected = false;
  return note("DEVICE_Disconnect");
}
vendor::ReturnStatus DEVICE_GetAPIVersion(char *version) {
  std::strcpy(version, fake.version.c_str()); // NOLINT(clang-analyzer-security.insecureAPI.strcpy): the library's buffer is large enough
  return vendor::noError;
}
char const *DEVICE_GetErrorString(vendor::ReturnStatus) { return "fake error"; }
vendor::ReturnStatus DEVICE_GetInfo(vendor::DEVICE_INFO *info) {
  std::strcpy(info->fwVersion, "V1.1");
  std::strcpy(info->fpgaVersion, "V3.30");
  std::strcpy(info->hwVersion, "V7");
  return vendor::noError;
}
vendor::ReturnStatus DEVICE_GetOverTemperatureStatus(bool *hot) {
  *hot = fake.over_temperature;
  return vendor::noError;
}
vendor::ReturnStatus DEVICE_Run() { return note("DEVICE_Run", fake.run_status); }
vendor::ReturnStatus DEVICE_Search(int *count, int ids[], char serials[][vendor::DEVSRCH_SERIAL_MAX_STRLEN],
                                   char types[][vendor::DEVSRCH_TYPE_MAX_STRLEN]) {
  *count = 1;
  ids[0] = 7;
  std::strcpy(serials[0], std::string{serial}.c_str());
  std::strcpy(types[0], "RSA507A");
  return note("DEVICE_Search");
}
vendor::ReturnStatus DEVICE_Stop() { return note("DEVICE_Stop"); }
vendor::ReturnStatus GNSS_GetAntennaPower(bool *powered) {
  *powered = fake.gnss_power;
  return vendor::noError;
}
vendor::ReturnStatus GNSS_GetEnable(bool *enabled) {
  *enabled = fake.gnss_enabled;
  return vendor::noError;
}
vendor::ReturnStatus GNSS_GetHwInstalled(bool *installed) {
  *installed = fake.gnss_installed;
  return vendor::noError;
}
vendor::ReturnStatus GNSS_SetAntennaPower(bool powered) {
  if(!fake.gnss_enabled) {
    return note(powered ? "GNSS_SetAntennaPower(true)" : "GNSS_SetAntennaPower(false)", vendor::errorGNSSNotEnabled);
  }
  fake.gnss_power = powered;
  return note(powered ? "GNSS_SetAntennaPower(true)" : "GNSS_SetAntennaPower(false)");
}
vendor::ReturnStatus GNSS_SetEnable(bool enable) {
  fake.gnss_enabled = enable;
  return note(enable ? "GNSS_SetEnable(true)" : "GNSS_SetEnable(false)");
}
void IQSTREAM_ClearAcqStatus() {}
vendor::ReturnStatus IQSTREAM_GetAcqParameters(double *bandwidth, double *rate) {
  *bandwidth = fake.iq_bandwidth;
  *rate = iq_rate();
  return vendor::noError;
}
vendor::ReturnStatus IQSTREAM_GetIQData(void *data, int *length, vendor::IQSTRMIQINFO *info) {
  if(!fake.streaming) {
    *length = 0;
    return vendor::noError;
  }
  *length = std::min(*length, block_pairs);
  auto *pairs = static_cast<float *>(data);
  for(int index = 0; index < *length; ++index) {
    pairs[2 * index] = 0.001F * static_cast<float>(index % 7);
    pairs[(2 * index) + 1] = -0.002F;
  }
  fake.block_ticks += fake.skipped_ticks;
  fake.skipped_ticks = 0;
  info->timestamp = fake.block_ticks;
  info->acqStatus = fake.block_status;
  fake.block_status = 0;
  fake.block_ticks += static_cast<std::uint64_t>(static_cast<double>(*length) * static_cast<double>(tick_rate) / iq_rate());
  return vendor::noError;
}
vendor::ReturnStatus IQSTREAM_GetIQDataBufferSize(int *size) {
  *size = block_pairs;
  return vendor::noError;
}
vendor::ReturnStatus IQSTREAM_GetMaxAcqBandwidth(double *bandwidth) {
  *bandwidth = 40e6;
  return vendor::noError;
}
vendor::ReturnStatus IQSTREAM_GetMinAcqBandwidth(double *bandwidth) {
  *bandwidth = 40e6 / 4096.0;
  return vendor::noError;
}
vendor::ReturnStatus IQSTREAM_SetAcqBandwidth(double bandwidth) {
  fake.iq_bandwidth = bandwidth;
  return note("IQSTREAM_SetAcqBandwidth");
}
vendor::ReturnStatus IQSTREAM_SetIQDataBufferSize(int) { return vendor::noError; }
vendor::ReturnStatus IQSTREAM_SetOutputConfiguration(vendor::IQSOUTDEST, vendor::IQSOUTDTYPE) { return vendor::noError; }
vendor::ReturnStatus IQSTREAM_Start() {
  fake.streaming = true;
  return note("IQSTREAM_Start");
}
vendor::ReturnStatus IQSTREAM_Stop() {
  fake.streaming = false;
  return note("IQSTREAM_Stop");
}
vendor::ReturnStatus REFTIME_GetCurrentTime(std::time_t *seconds, std::uint64_t *nanoseconds, std::uint64_t *ticks) {
  *seconds = epoch_s + 100;
  *nanoseconds = 5;
  *ticks = 0;
  return vendor::noError;
}
vendor::ReturnStatus REFTIME_GetReferenceTimeSource(vendor::REFTIME_SRC *source) {
  *source = fake.time_source;
  return vendor::noError;
}
vendor::ReturnStatus REFTIME_GetTimeFromTimestamp(std::uint64_t ticks, std::time_t *seconds, std::uint64_t *nanoseconds) {
  if(fake.time_fails) {
    return vendor::errorFailed;
  }
  *seconds = static_cast<std::time_t>(epoch_s + static_cast<std::int64_t>(ticks / tick_rate));
  *nanoseconds = ticks % tick_rate * 1'000'000'000 / tick_rate;
  return vendor::noError;
}
vendor::ReturnStatus REFTIME_GetTimestampRate(std::uint64_t *rate) {
  *rate = tick_rate;
  return vendor::noError;
}
vendor::ReturnStatus SPECTRUM_AcquireTrace() { return note("SPECTRUM_AcquireTrace"); }
vendor::ReturnStatus SPECTRUM_GetLimits(vendor::Spectrum_Limits *limits) {
  *limits = fake.limits;
  return vendor::noError;
}
vendor::ReturnStatus SPECTRUM_GetSettings(vendor::Spectrum_Settings *settings) {
  *settings = fake.settings;
  return vendor::noError;
}
vendor::ReturnStatus SPECTRUM_GetTrace(vendor::SpectrumTraces trace, int capacity, float *data, int *points) {
  *points = std::min(capacity, fake.settings.traceLength);
  for(int index = 0; index < *points; ++index) {
    data[index] = -50.0F - (10.0F * static_cast<float>(trace)) + (0.01F * static_cast<float>(index));
  }
  return vendor::noError;
}
vendor::ReturnStatus SPECTRUM_GetTraceInfo(vendor::Spectrum_TraceInfo *info) {
  info->timestamp = tick_rate * 3;
  info->acqDataStatus = fake.trace_status;
  return vendor::noError;
}
vendor::ReturnStatus SPECTRUM_SetDefault() { return vendor::noError; }
vendor::ReturnStatus SPECTRUM_SetEnable(bool enable) {
  fake.spectrum_enabled = enable;
  return note(enable ? "SPECTRUM_SetEnable(true)" : "SPECTRUM_SetEnable(false)");
}
vendor::ReturnStatus SPECTRUM_SetSettings(vendor::Spectrum_Settings settings) {
  if(settings.traceLength % 2 == 0 || settings.traceLength < fake.limits.minTraceLength) {
    return note("SPECTRUM_SetSettings", vendor::errorParameterTraceLength);
  }
  fake.last_set = settings;
  fake.settings = settings;
  fake.settings.actualStartFreq = fake.center - (settings.span / 2);
  fake.settings.actualStopFreq = fake.center + (settings.span / 2);
  fake.settings.actualFreqStepSize = settings.span / (settings.traceLength - 1);
  fake.settings.actualRBW = settings.rbw * 1.0003; // the library's filter is not exactly the requested one
  fake.settings.actualVBW = settings.enableVBW ? settings.vbw : 0.0;
  return note("SPECTRUM_SetSettings");
}
vendor::ReturnStatus SPECTRUM_SetTraceType(vendor::SpectrumTraces trace, bool enable, vendor::SpectrumDetectors detector) {
  fake.trace_on.at(static_cast<std::size_t>(trace)) = enable;
  fake.trace_detector.at(static_cast<std::size_t>(trace)) = detector;
  return vendor::noError;
}
vendor::ReturnStatus SPECTRUM_WaitForTraceReady(int, bool *ready) {
  *ready = fake.waits_needed-- <= 0;
  return vendor::noError;
}
vendor::ReturnStatus TRKGEN_GetEnable(bool *enabled) {
  *enabled = fake.tg_enabled;
  return vendor::noError;
}
vendor::ReturnStatus TRKGEN_GetHwInstalled(bool *installed) {
  *installed = fake.tg_installed;
  return vendor::noError;
}
vendor::ReturnStatus TRKGEN_GetOutputLevel(double *level) {
  *level = fake.tg_level;
  return fake.tg_enabled ? vendor::noError : vendor::errorFailed;
}
vendor::ReturnStatus TRKGEN_SetEnable(bool enable) {
  fake.tg_enabled = enable;
  return note(enable ? "TRKGEN_SetEnable(true)" : "TRKGEN_SetEnable(false)");
}
vendor::ReturnStatus TRKGEN_SetOutputLevel(double level) {
  if(!fake.tg_enabled || fake.tg_level_status != vendor::noError) { // the library refuses a level while the generator is disabled
    return note("TRKGEN_SetOutputLevel", fake.tg_enabled ? fake.tg_level_status : vendor::errorFailed);
  }
  fake.tg_level = level;
  return note("TRKGEN_SetOutputLevel");
}

} // namespace fk

/**
 * The loader of the tests: every function of the table is the fake's.
 *
 * @return the table
 */
[[nodiscard]] std::expected<rfbench::rsa::Api, std::string> fake_loader() {
  ++fake.loads;
  rfbench::rsa::Api api;
#define X(name) api.name = &fk::name; // NOLINT(cppcoreguidelines-macro-usage): the driver's own list of functions
  RFBENCH_RSA_FUNCTIONS(X)
#undef X
  return api;
}

class Rsa : public testing::Test {
protected:
  void SetUp() override {
    fake = Fake{};
    rfbench::rsa::set_loader(fake_loader);
  }

  [[nodiscard]] static rfbench::Instrument open() {
    auto opened = rfbench::Instrument::open("rsa:" + std::string{serial});
    EXPECT_TRUE(opened.has_value()) << opened.error().message;
    return *std::move(opened);
  }
};

/**
 * Makes a request of the FM band's center, span, points, RBW and reference level.
 *
 * @return the settings
 */
[[nodiscard]] RfbenchSpectrumSettings request_spectrum() {
  RfbenchSpectrumSettings settings = rfbench::make_spectrum_settings();
  settings.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_REFERENCE_LEVEL;
  settings.center_hz = 98e6;
  settings.span_hz = 20e6;
  settings.points = 801;
  settings.rbw_hz = 100e3;
  settings.reference_level_dbm = -30.0;
  return settings;
}

/**
 * Makes an IQ request of 98 MHz, 14 MS/s and -30 dBm.
 *
 * @return the settings
 */
[[nodiscard]] RfbenchIqSettings request_iq() {
  RfbenchIqSettings settings = rfbench::make_iq_settings();
  settings.fields = RFBENCH_IQ_FREQUENCY | RFBENCH_IQ_SAMPLE_RATE | RFBENCH_IQ_REFERENCE_LEVEL;
  settings.center_hz = 98e6;
  settings.sample_rate_hz = 14e6;
  settings.reference_level_dbm = -30.0;
  return settings;
}

/**
 * Makes a generator request of a level and an output state.
 *
 * @param level_dbm the level
 * @param on the output
 *
 * @return the settings
 */
[[nodiscard]] RfbenchSignalSourceSettings request_source(double level_dbm, bool on) {
  RfbenchSignalSourceSettings settings = rfbench::make_source_settings();
  settings.fields = RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  settings.level_dbm = level_dbm;
  settings.output_on = on;
  return settings;
}

/**
 * Makes a choice value.
 *
 * @param choice the choice
 *
 * @return the value
 */
[[nodiscard]] rfbench::Value text(char const *choice) {
  rfbench::Value value;
  value.type = RFBENCH_VALUE_CHOICE;
  value.text = choice;
  return value;
}

/**
 * Makes a boolean value.
 *
 * @param on the value
 *
 * @return the value
 */
[[nodiscard]] rfbench::Value flag(bool on) {
  rfbench::Value value;
  value.type = RFBENCH_VALUE_BOOL;
  value.boolean = on;
  return value;
}

} // namespace

TEST_F(Rsa, LoadsTheLibraryOnlyInDiscoveryAndOpen) {
  EXPECT_EQ(fake.loads, 0) << "the plugin is registered and the library is not touched";
  std::ignore = rfbench::discover();
  EXPECT_EQ(fake.loads, 1);
}

TEST_F(Rsa, DiscoveryListsTheAnalyzerWithoutConnecting) {
  auto const devices = rfbench::discover();
  ASSERT_EQ(devices.size(), 1U);
  EXPECT_EQ(devices[0].address, "rsa:B0FAKE1");
  EXPECT_EQ(devices[0].driver, "rsa");
  EXPECT_EQ(devices[0].vendor, "Tektronix");
  EXPECT_EQ(devices[0].model, "RSA507A");
  EXPECT_EQ(devices[0].serial, "B0FAKE1");
  EXPECT_FALSE(called("DEVICE_Connect"));
}

TEST_F(Rsa, DiscoveryWithoutTheLibraryListsNothingAndOpenSaysWhy) {
  rfbench::rsa::set_loader([]() -> std::expected<rfbench::rsa::Api, std::string> { return std::unexpected{"libRSA_API.so: cannot open"}; });
  EXPECT_TRUE(rfbench::discover().empty());
  auto const opened = rfbench::Instrument::open("rsa:B0FAKE1");
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_NE(opened.error().message.find("libRSA_API.so: cannot open"), std::string::npos);
}

TEST_F(Rsa, RefusesTheLibraryVersionThatDeliversEveryBlockTwice) {
  fake.version = "2.0.0096";
  EXPECT_TRUE(rfbench::discover().empty());
  auto const opened = rfbench::Instrument::open("rsa:B0FAKE1");
  ASSERT_FALSE(opened.has_value());
  EXPECT_NE(opened.error().message.find("2.0.0096"), std::string::npos);
}

TEST_F(Rsa, DiscoveryListsAnOpenAnalyzerFromMemory) {
  auto const instrument = open();
  fake.calls.clear();
  auto const devices = rfbench::discover();
  ASSERT_EQ(devices.size(), 1U);
  EXPECT_EQ(devices[0].address, "rsa:B0FAKE1");
  EXPECT_FALSE(called("DEVICE_Search")) << "a search while connected is not known to be safe";
}

TEST_F(Rsa, ASecondOpenIsRefusedWhileTheFirstIsOpen) {
  auto const instrument = open();
  auto const second = rfbench::Instrument::open("rsa:B0FAKE1");
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error().status, RFBENCH_ERROR_IN_USE);
}

TEST_F(Rsa, OpenPresetsTheAnalyzerAndSwitchesTheOutputsOff) {
  auto const instrument = open();
  EXPECT_EQ(index_of("CONFIG_Preset"), index_of("DEVICE_Connect") + 1) << "the preset follows the connect";
  EXPECT_TRUE(called("TRKGEN_SetEnable(false)"));
  EXPECT_FALSE(called("TRKGEN_SetEnable(true)"));
  EXPECT_TRUE(called("GNSS_SetAntennaPower(false)"));
  EXPECT_FALSE(fake.tg_enabled);
  EXPECT_FALSE(fake.gnss_power);
}

TEST_F(Rsa, TheIdentityNamesTheAnalyzerAndTheCapabilityInstances) {
  auto const instrument = open();
  auto const identity = instrument.identity();
  ASSERT_TRUE(identity.has_value());
  EXPECT_EQ(identity->vendor, "Tektronix");
  EXPECT_EQ(identity->model, "RSA507A");
  EXPECT_EQ(identity->serial, "B0FAKE1");
  EXPECT_EQ(identity->firmware, "V1.1 (FPGA V3.30, hardware V7)");
  EXPECT_EQ(identity->options, "tracking generator, GNSS receiver");
  EXPECT_EQ(identity->capabilities, (std::vector<std::string>{"spectrum.v1", "iq.v1", "signal_source.v1", "device_settings.v1"}));
  EXPECT_EQ(identity->active_capabilities, (std::vector<std::string>{"spectrum.v1", "signal_source.v1", "device_settings.v1"}));
  auto const instances = instrument.capabilities();
  ASSERT_TRUE(instances.has_value());
  std::vector<std::string> names;
  for(auto const &instance : *instances) {
    names.push_back(instance.name);
  }
  EXPECT_EQ(names, (std::vector<std::string>{"spectrum", "iq", "tracking_generator", "settings"}));
}

TEST_F(Rsa, AnAnalyzerWithoutTheGeneratorHasNoSignalSource) {
  fake.tg_installed = false;
  auto const instrument = open();
  EXPECT_FALSE(instrument.signal_source().has_value());
  EXPECT_FALSE(called("TRKGEN_SetEnable(false)"));
}

TEST_F(Rsa, ClosingSwitchesTheOutputsOffAndDisconnects) {
  {
    auto const instrument = open();
    ASSERT_TRUE(instrument.signal_source()->configure(request_source(-30.0, true)).has_value());
    fake.gnss_enabled = true;
    fake.gnss_power = true;
  }
  EXPECT_FALSE(fake.tg_enabled);
  EXPECT_FALSE(fake.gnss_power);
  EXPECT_FALSE(fake.connected);
}

TEST_F(Rsa, OutputsOffSwitchesTheGeneratorAndTheAntennaPowerOff) {
  auto const instrument = open();
  ASSERT_TRUE(instrument.signal_source()->configure(request_source(-30.0, true)).has_value());
  fake.gnss_enabled = true;
  fake.gnss_power = true;
  ASSERT_TRUE(instrument.outputs_off().has_value());
  EXPECT_FALSE(fake.tg_enabled);
  EXPECT_FALSE(fake.gnss_power);
}

TEST_F(Rsa, TheSpectrumSettingsGoToTheLibrarysStructures) {
  auto const instrument = open();
  ASSERT_TRUE(instrument.spectrum()->configure(request_spectrum()).has_value());
  EXPECT_EQ(fake.center, 98e6);
  EXPECT_EQ(fake.reference, -30.0);
  EXPECT_EQ(fake.last_set.span, 20e6);
  EXPECT_EQ(fake.last_set.traceLength, 801);
  EXPECT_EQ(fake.last_set.rbw, 100e3);
  EXPECT_EQ(fake.last_set.verticalUnit, vendor::SpectrumVerticalUnit_dBm);
  EXPECT_FALSE(fake.last_set.enableVBW);
}

TEST_F(Rsa, TheAppliedSettingsAreWhatTheLibraryHas) {
  auto const instrument = open();
  auto const applied = instrument.spectrum()->configure(request_spectrum());
  ASSERT_TRUE(applied.has_value());
  EXPECT_EQ(applied->center_hz, 98e6);
  EXPECT_EQ(applied->span_hz, 20e6);
  EXPECT_EQ(applied->points, 801U);
  EXPECT_EQ(applied->rbw_hz, 100e3 * 1.0003) << "the library's own RBW, not the requested one";
  EXPECT_EQ(applied->reference_level_dbm, -30.0);
  EXPECT_EQ(applied->detector, RFBENCH_DETECTOR_PEAK);
  EXPECT_EQ(applied->trace_mode, RFBENCH_TRACE_CLEAR_WRITE);
  EXPECT_TRUE(applied->vbw_auto);
}

TEST_F(Rsa, TheSpectrumLimitsComeFromTheLibrary) {
  auto const instrument = open();
  auto const limits = instrument.spectrum()->limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_EQ(limits->limits.span_hz.min, 1e3);
  EXPECT_EQ(limits->limits.span_hz.max, 7.5e9);
  EXPECT_EQ(limits->limits.points.min, 801.0);
  EXPECT_EQ(limits->limits.points.max, 64001.0);
  EXPECT_EQ(limits->limits.rbw_hz.min, 10.0);
  EXPECT_EQ(limits->limits.rbw_hz.max, 10e6);
  EXPECT_EQ(limits->limits.frequency_hz.min, 9e3);
  EXPECT_EQ(limits->limits.frequency_hz.max, 7.5e9);
  EXPECT_EQ(limits->limits.unit, RFBENCH_UNIT_DBM);
  EXPECT_EQ(limits->limits.trace_modes, 1U << RFBENCH_TRACE_CLEAR_WRITE);
}

TEST_F(Rsa, SpectrumValuesOutsideTheLimitsAreRefusedBeforeTheLibraryHearsOfThem) {
  auto const instrument = open();
  auto const spectrum = *instrument.spectrum();
  struct Case {
    char const *what;
    void (*change)(RfbenchSpectrumSettings &);
    RfbenchStatus status;
  };
  for(Case const &refused :
      {Case{"a span under the minimum", [](RfbenchSpectrumSettings &s) { s.span_hz = 500.0; }, RFBENCH_ERROR_INVALID_ARGUMENT},
       Case{"a span over the maximum", [](RfbenchSpectrumSettings &s) { s.span_hz = 8e9; }, RFBENCH_ERROR_INVALID_ARGUMENT},
       Case{"a center over the range", [](RfbenchSpectrumSettings &s) { s.center_hz = 8e9; }, RFBENCH_ERROR_INVALID_ARGUMENT},
       Case{"a NaN center", [](RfbenchSpectrumSettings &s) { s.center_hz = quiet_nan; }, RFBENCH_ERROR_INVALID_ARGUMENT},
       Case{"an even point count", [](RfbenchSpectrumSettings &s) { s.points = 802; }, RFBENCH_ERROR_INVALID_ARGUMENT},
       Case{"too few points", [](RfbenchSpectrumSettings &s) { s.points = 401; }, RFBENCH_ERROR_INVALID_ARGUMENT},
       Case{"an RBW under the minimum", [](RfbenchSpectrumSettings &s) { s.rbw_hz = 1.0; }, RFBENCH_ERROR_INVALID_ARGUMENT},
       Case{"an automatic RBW", [](RfbenchSpectrumSettings &s) { s.rbw_auto = true; }, RFBENCH_ERROR_INVALID_ARGUMENT},
       Case{"a reference level over 30 dBm", [](RfbenchSpectrumSettings &s) { s.reference_level_dbm = 40.0; }, RFBENCH_ERROR_INVALID_ARGUMENT},
       Case{"a detector it does not have",
            [](RfbenchSpectrumSettings &s) {
              s.fields |= RFBENCH_SPECTRUM_DETECTOR;
              s.detector = RFBENCH_DETECTOR_QUASI_PEAK;
            },
            RFBENCH_ERROR_UNSUPPORTED},
       Case{"a trigger", [](RfbenchSpectrumSettings &s) { s.fields |= RFBENCH_SPECTRUM_TRIGGER; }, RFBENCH_ERROR_UNSUPPORTED}}) {
    SCOPED_TRACE(refused.what);
    RfbenchSpectrumSettings request = request_spectrum();
    refused.change(request);
    fake.calls.clear();
    auto const applied = spectrum.configure(request);
    ASSERT_FALSE(applied.has_value());
    EXPECT_EQ(applied.error().status, refused.status);
    EXPECT_NE(applied.error().field, 0U) << "the failure names the setting";
    EXPECT_FALSE(called("SPECTRUM_SetSettings"));
    EXPECT_FALSE(called("CONFIG_SetCenterFreq"));
  }
}

TEST_F(Rsa, AnErrorOfTheLibraryNamesTheSetting) {
  auto const instrument = open();
  fake.limits.minTraceLength = 1001; // the library is stricter than the limits it told at open
  auto const applied = instrument.spectrum()->configure(request_spectrum());
  ASSERT_FALSE(applied.has_value());
  EXPECT_EQ(applied.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(applied.error().field, RFBENCH_SPECTRUM_POINTS);
}

TEST_F(Rsa, ATraceIsInDbmFromTheLibrarysStartToItsStop) {
  auto const instrument = open();
  auto const spectrum = *instrument.spectrum();
  ASSERT_TRUE(spectrum.configure(request_spectrum()).has_value());
  auto const trace = spectrum.acquire(1s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  EXPECT_EQ(trace->levels().size(), 801U);
  EXPECT_EQ(trace->spectrum()->start_hz, 88e6);
  EXPECT_EQ(trace->spectrum()->stop_hz, 108e6);
  EXPECT_EQ(trace->header.unit, RFBENCH_UNIT_DBM);
  EXPECT_FLOAT_EQ(trace->levels()[0], -50.0F);
  EXPECT_EQ(trace->negative_levels().size(), 0U);
  EXPECT_LT(trace->header.time.ns, trace->spectrum()->end.ns);
}

TEST_F(Rsa, AutoPeakDeliversThePeaksAndTheNegativePeaks) {
  auto const instrument = open();
  auto const spectrum = *instrument.spectrum();
  RfbenchSpectrumSettings request = request_spectrum();
  request.fields |= RFBENCH_SPECTRUM_DETECTOR;
  request.detector = RFBENCH_DETECTOR_AUTO_PEAK;
  ASSERT_TRUE(spectrum.configure(request).has_value());
  EXPECT_TRUE(fake.trace_on[1]);
  EXPECT_EQ(fake.trace_detector[1], vendor::SpectrumDetector_NegPeak);
  auto const trace = spectrum.acquire(1s);
  ASSERT_TRUE(trace.has_value());
  EXPECT_FLOAT_EQ(trace->levels()[0], -50.0F);
  EXPECT_FLOAT_EQ(trace->negative_levels()[0], -60.0F) << "the second trace of the library";
}

TEST_F(Rsa, TheDetectorsGoToTheFirstTrace) {
  auto const instrument = open();
  RfbenchSpectrumSettings request = rfbench::make_spectrum_settings();
  request.fields = RFBENCH_SPECTRUM_DETECTOR;
  request.detector = RFBENCH_DETECTOR_RMS;
  ASSERT_TRUE(instrument.spectrum()->configure(request).has_value());
  EXPECT_EQ(fake.trace_detector[0], vendor::SpectrumDetector_AverageVRMS);
  EXPECT_FALSE(fake.trace_on[1]);
}

TEST_F(Rsa, ATimeoutLeavesTheAcquisitionRunningForTheNextCall) {
  auto const instrument = open();
  auto const spectrum = *instrument.spectrum();
  fake.waits_needed = 3;
  auto const late = spectrum.acquire(0ns);
  ASSERT_FALSE(late.has_value());
  EXPECT_EQ(late.error().status, RFBENCH_ERROR_TIMEOUT);
  fake.waits_needed = 0;
  ASSERT_TRUE(spectrum.acquire(1s).has_value());
  EXPECT_EQ(std::ranges::count(fake.calls, std::string{"SPECTRUM_AcquireTrace"}), 1) << "the second call waited for the first acquisition";
}

TEST_F(Rsa, TheCalibrationSaysWhetherAnAlignmentIsNeeded) {
  auto const instrument = open();
  auto const spectrum = *instrument.spectrum();
  fake.alignment_needed = true;
  EXPECT_EQ(spectrum.acquire(1s)->header.calibration, RFBENCH_CALIBRATION_RELATIVE);
  fake.alignment_needed = false;
  EXPECT_EQ(spectrum.acquire(1s)->header.calibration, RFBENCH_CALIBRATION_INSTRUMENT);
}

TEST_F(Rsa, TheTimeSourceIsTheLibrarysReferenceTime) {
  auto const instrument = open();
  auto const spectrum = *instrument.spectrum();
  EXPECT_EQ(spectrum.acquire(1s)->header.time.source, RFBENCH_TIME_INSTRUMENT);
  fake.time_source = vendor::RTSRC_GNSS;
  EXPECT_EQ(spectrum.acquire(1s)->header.time.source, RFBENCH_TIME_GNSS);
  fake.time_source = vendor::RTSRC_NONE;
  EXPECT_EQ(spectrum.acquire(1s)->header.time.source, RFBENCH_TIME_UNKNOWN);
}

TEST_F(Rsa, ATraceStartsAtTheTimestampOfItsFirstSample) {
  auto const instrument = open();
  auto const trace = instrument.spectrum()->acquire(1s);
  ASSERT_TRUE(trace.has_value());
  EXPECT_EQ(trace->header.time.ns, (epoch_s + 3) * 1'000'000'000);
}

TEST_F(Rsa, ConfiguringTheIqStreamSwitchesTheMode) {
  auto const instrument = open();
  EXPECT_EQ(instrument.iq()->configure(rfbench::make_iq_settings()).error().status, RFBENCH_ERROR_WRONG_MODE) << "a read in the other mode";
  ASSERT_TRUE(instrument.iq()->configure(request_iq()).has_value());
  EXPECT_TRUE(instrument.take_mode_change());
  EXPECT_EQ(instrument.identity()->active_capabilities, (std::vector<std::string>{"iq.v1", "signal_source.v1", "device_settings.v1"}));
  EXPECT_EQ(instrument.spectrum()->acquire(1s).error().status, RFBENCH_ERROR_WRONG_MODE);
  EXPECT_TRUE(called("SPECTRUM_SetEnable(false)"));
  ASSERT_TRUE(instrument.spectrum()->configure(request_spectrum()).has_value());
  EXPECT_TRUE(instrument.take_mode_change());
  EXPECT_EQ(instrument.iq()->start().error().status, RFBENCH_ERROR_WRONG_MODE);
}

TEST_F(Rsa, TheSpectrumStartRunsTheDeviceOnceAndFollowsTheMode) {
  auto const instrument = open();
  ASSERT_TRUE(instrument.spectrum()->has_start()) << "the RSA gives the engine a sweep start to time as a call of its own";
  ASSERT_TRUE(instrument.spectrum()->start().has_value());
  EXPECT_TRUE(called("SPECTRUM_SetEnable(true)"));
  EXPECT_TRUE(called("DEVICE_Run"));
  auto const calls_before = fake.calls.size();
  ASSERT_TRUE(instrument.spectrum()->start().has_value()) << "starting the sweep that runs";
  EXPECT_EQ(fake.calls.size(), calls_before) << "the second start reached the library again";
  ASSERT_TRUE(instrument.iq()->configure(request_iq()).has_value()); // the switch to IQ halts the sweep
  EXPECT_EQ(instrument.spectrum()->start().error().status, RFBENCH_ERROR_WRONG_MODE) << "the spectrum start asked in the IQ mode";
  ASSERT_TRUE(instrument.spectrum()->configure(request_spectrum()).has_value()); // the mode is back, the sweep still halted
  ASSERT_TRUE(instrument.spectrum()->start().has_value());
  EXPECT_EQ(std::ranges::count(fake.calls, std::string{"DEVICE_Run"}), 2) << "the start ran the device once per halt, not once ever";
}

TEST_F(Rsa, AModeSwitchStopsTheStreamBeforeTheSpectrumRuns) {
  auto const instrument = open();
  ASSERT_TRUE(instrument.iq()->configure(request_iq()).has_value());
  ASSERT_TRUE(instrument.iq()->start().has_value());
  ASSERT_TRUE(fake.streaming);
  ASSERT_TRUE(instrument.spectrum()->configure(request_spectrum()).has_value());
  EXPECT_FALSE(fake.streaming);
  ASSERT_TRUE(instrument.spectrum()->acquire(1s).has_value());
  EXPECT_LT(index_of("IQSTREAM_Stop"), index_of("SPECTRUM_AcquireTrace"));
}

TEST_F(Rsa, TheIqSampleRateGoesToTheLibrarysBandwidth) {
  auto const instrument = open();
  auto const applied = instrument.iq()->configure(request_iq());
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(fake.iq_bandwidth, 10e6) << "the bandwidth of the stream is 5/7 of its rate";
  EXPECT_EQ(applied->sample_rate_hz, 14e6);
  EXPECT_EQ(applied->bandwidth_hz, 10e6);
  EXPECT_EQ(applied->center_hz, 98e6);
  EXPECT_EQ(applied->reference_level_dbm, -30.0);
  EXPECT_EQ(fake.reference, -30.0);
}

TEST_F(Rsa, ARateBetweenTheLibrarysRatesBecomesTheNearestOne) {
  auto const instrument = open();
  RfbenchIqSettings request = request_iq();
  request.sample_rate_hz = 5e6;
  auto const applied = instrument.iq()->configure(request);
  ASSERT_TRUE(applied.has_value());
  EXPECT_EQ(applied->sample_rate_hz, 7e6) << "reported as applied, never silent";
}

TEST_F(Rsa, TheIqLimitsComeFromTheLibrarysBandwidths) {
  auto const instrument = open();
  auto const limits = instrument.iq()->limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_EQ(limits->bandwidth_hz.min, 40e6 / 4096.0);
  EXPECT_EQ(limits->bandwidth_hz.max, 40e6);
  EXPECT_EQ(limits->sample_rate_hz.max, 56e6);
  EXPECT_DOUBLE_EQ(limits->sample_rate_hz.min, 56e6 / 4096.0);
  EXPECT_DOUBLE_EQ(limits->usable_bandwidth_fraction, 5.0 / 7.0);
  EXPECT_EQ(limits->formats, 1U << RFBENCH_SAMPLES_CF32);
}

TEST_F(Rsa, IqValuesOutsideTheLimitsAreRefused) {
  auto const instrument = open();
  auto const iq = *instrument.iq();
  struct Case {
    char const *what;
    void (*change)(RfbenchIqSettings &);
    RfbenchStatus status;
  };
  for(Case const &refused :
      {Case{"a rate over the maximum", [](RfbenchIqSettings &s) { s.sample_rate_hz = 60e6; }, RFBENCH_ERROR_INVALID_ARGUMENT},
       Case{"a rate under the minimum", [](RfbenchIqSettings &s) { s.sample_rate_hz = 1e3; }, RFBENCH_ERROR_INVALID_ARGUMENT},
       Case{"a center over the range", [](RfbenchIqSettings &s) { s.center_hz = 8e9; }, RFBENCH_ERROR_INVALID_ARGUMENT},
       Case{"a reference level under -130 dBm", [](RfbenchIqSettings &s) { s.reference_level_dbm = -140.0; }, RFBENCH_ERROR_INVALID_ARGUMENT},
       Case{"a gain", [](RfbenchIqSettings &s) { s.fields |= RFBENCH_IQ_GAIN; }, RFBENCH_ERROR_UNSUPPORTED},
       Case{"a format other than CF32",
            [](RfbenchIqSettings &s) {
              s.fields |= RFBENCH_IQ_FORMAT;
              s.format = RFBENCH_SAMPLES_CI16;
            },
            RFBENCH_ERROR_UNSUPPORTED}}) {
    SCOPED_TRACE(refused.what);
    RfbenchIqSettings request = request_iq();
    refused.change(request);
    fake.calls.clear();
    auto const applied = iq.configure(request);
    ASSERT_FALSE(applied.has_value());
    EXPECT_EQ(applied.error().status, refused.status);
    EXPECT_FALSE(called("IQSTREAM_SetAcqBandwidth"));
  }
}

TEST_F(Rsa, ReadingBeforeTheStartIsRefused) {
  auto const instrument = open();
  ASSERT_TRUE(instrument.iq()->configure(request_iq()).has_value());
  std::vector<std::complex<float>> samples(1000);
  EXPECT_EQ(instrument.iq()->read(10ms, samples).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}

TEST_F(Rsa, TheSamplesArePeakVoltsWithTheFullScaleOfTheReferenceLevel) {
  auto const instrument = open();
  auto const iq = *instrument.iq();
  auto const applied = iq.configure(request_iq());
  ASSERT_TRUE(iq.start().has_value());
  std::vector<std::complex<float>> samples(1000);
  auto const block = iq.read(1s, samples);
  ASSERT_TRUE(block.has_value()) << block.error().message;
  EXPECT_EQ(block->count, 1000U);
  EXPECT_FLOAT_EQ(samples[3].real(), 0.003F);
  EXPECT_FLOAT_EQ(samples[3].imag(), -0.002F);
  EXPECT_DOUBLE_EQ(block->full_scale, std::sqrt(2.0 * 50.0 * 1e-3 * std::pow(10.0, -30.0 / 10.0))) << "peak volts into 50 ohm of a tone at -30 dBm";
  EXPECT_EQ(block->settings_generation, applied->settings_generation);
  EXPECT_EQ(block->calibration, RFBENCH_CALIBRATION_RELATIVE) << "an alignment is needed";
}

TEST_F(Rsa, ABlockLargerThanTheBufferComesInPiecesOfOneSequence) {
  auto const instrument = open();
  auto const iq = *instrument.iq();
  ASSERT_TRUE(iq.configure(request_iq()).has_value());
  ASSERT_TRUE(iq.start().has_value());
  std::vector<std::complex<float>> samples(40000);
  auto const first = iq.read(1s, samples);
  auto const second = iq.read(1s, samples);
  auto const third = iq.read(1s, samples);
  ASSERT_TRUE(first.has_value() && second.has_value() && third.has_value());
  EXPECT_EQ(first->count, 40000U);
  EXPECT_EQ(second->count, static_cast<std::uint32_t>(block_pairs - 40000));
  EXPECT_EQ(second->first_sample, 40000U);
  EXPECT_EQ(third->first_sample, static_cast<std::uint64_t>(block_pairs));
  EXPECT_EQ(first->flags, 0U);
}

TEST_F(Rsa, ATraceWiderThanTheFirstBlockIsKeptAndDeliveredWhole) {
  auto const instrument = open();
  auto const spectrum = *instrument.spectrum();
  RfbenchSpectrumSettings request = request_spectrum();
  request.points = 2001; // wider than the engine's first block of 1001 points: the library's trace is held and comes on the retry
  ASSERT_TRUE(spectrum.configure(request).has_value());
  auto const trace = spectrum.acquire(5s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  EXPECT_EQ(trace->data.count, 2001U);
  ASSERT_EQ(trace->levels().size(), 2001U);
  EXPECT_FLOAT_EQ(trace->levels()[10], -49.9F) << "the held trace arrives undamaged";
}

TEST_F(Rsa, TheIqLimitsTellTheBlockSizeTheStreamDelivers) {
  auto const instrument = open();
  ASSERT_TRUE(instrument.iq()->configure(request_iq()).has_value());
  auto const before = instrument.iq()->limits();
  ASSERT_TRUE(before.has_value());
  EXPECT_EQ(before->read_block_samples, 0U) << "no block is known before the stream starts";
  ASSERT_TRUE(instrument.iq()->start().has_value());
  auto const after = instrument.iq()->limits();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->read_block_samples, static_cast<std::uint64_t>(block_pairs));
}

TEST_F(Rsa, ABlockComesDirectlyIntoTheBufferOrThroughTheDriverByItsSize) {
  for(std::uint32_t const capacity : {static_cast<std::uint32_t>(block_pairs), static_cast<std::uint32_t>(block_pairs / 2)}) {
    SCOPED_TRACE(capacity);
    auto const instrument = open();
    auto const iq = *instrument.iq();
    ASSERT_TRUE(iq.configure(request_iq()).has_value());
    ASSERT_TRUE(iq.start().has_value());
    std::vector<std::complex<float>> samples(capacity);
    auto const first = iq.read(1s, samples);
    ASSERT_TRUE(first.has_value()) << first.error().message;
    EXPECT_EQ(first->count, capacity) << "the block that fits is taken whole; a small one takes its half";
    EXPECT_FLOAT_EQ(samples[3].real(), 0.003F);
    EXPECT_FLOAT_EQ(samples[3].imag(), -0.002F);
  }
}

TEST_F(Rsa, ADirectBlockWhoseTimeFailsIsDroppedAndMarksAGap) {
  auto const instrument = open();
  auto const iq = *instrument.iq();
  ASSERT_TRUE(iq.configure(request_iq()).has_value());
  ASSERT_TRUE(iq.start().has_value());
  std::vector<std::complex<float>> samples(block_pairs);
  ASSERT_TRUE(iq.read(1s, samples).has_value()); // the direct path: the buffer holds one whole library block
  fake.time_fails = true;
  auto const failed = iq.read(1s, samples);
  ASSERT_FALSE(failed.has_value()) << "the clock call failing after the in-place write is still an error";
  fake.time_fails = false;
  std::fill(samples.begin(), samples.end(), std::complex<float>{-9.0F, -9.0F});
  auto const after = iq.read(1s, samples);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  EXPECT_NE(after->flags & RFBENCH_RESULT_GAP, 0U) << "the dropped block left a gap in the stream";
  EXPECT_FLOAT_EQ(samples[3].real(), 0.003F) << "the next read delivers a fresh block, not the bytes of the dropped one";
}

TEST_F(Rsa, EachReadCarriesTheTimeOfItsFirstSample) {
  auto const instrument = open();
  auto const iq = *instrument.iq();
  ASSERT_TRUE(iq.configure(request_iq()).has_value());
  ASSERT_TRUE(iq.start().has_value());
  std::vector<std::complex<float>> samples(14000);
  auto const first = iq.read(1s, samples);
  auto const second = iq.read(1s, samples);
  ASSERT_TRUE(first.has_value() && second.has_value());
  EXPECT_EQ(first->time.source, RFBENCH_TIME_INSTRUMENT);
  EXPECT_EQ(first->time.ns, (epoch_s + 10) * 1'000'000'000) << "the fake's first block starts at the timestamp 1120000000";
  EXPECT_EQ(second->time.ns - first->time.ns, 1'000'000) << "14000 samples of 14 MS/s are 1 ms";
}

TEST_F(Rsa, ADiscontinuityMarksTheGapAndCountsTheLostSamples) {
  auto const instrument = open();
  auto const iq = *instrument.iq();
  ASSERT_TRUE(iq.configure(request_iq()).has_value());
  ASSERT_TRUE(iq.start().has_value());
  std::vector<std::complex<float>> samples(block_pairs);
  ASSERT_TRUE(iq.read(1s, samples).has_value());
  fake.block_status = vendor::IQSTRM_STATUS_XFER_DISCONTINUITY;
  fake.skipped_ticks = 8 * 1000; // 1000 samples of 14 MS/s at 112 MHz
  auto const after = iq.read(1s, samples);
  ASSERT_TRUE(after.has_value());
  EXPECT_NE(after->flags & RFBENCH_RESULT_GAP, 0U);
  EXPECT_EQ(after->first_sample, static_cast<std::uint64_t>(block_pairs) + 1000U);
}

TEST_F(Rsa, AChangeWhileStreamingRestartsTheStreamInANewGeneration) {
  auto const instrument = open();
  auto const iq = *instrument.iq();
  auto const before = iq.configure(request_iq());
  ASSERT_TRUE(iq.start().has_value());
  RfbenchIqSettings request = rfbench::make_iq_settings();
  request.fields = RFBENCH_IQ_FREQUENCY;
  request.center_hz = 99e6;
  auto const after = iq.configure(request);
  ASSERT_TRUE(after.has_value());
  EXPECT_NE(after->settings_generation, before->settings_generation);
  EXPECT_TRUE(fake.streaming) << "the driver restarts the stream itself";
  std::vector<std::complex<float>> samples(100);
  auto const block = iq.read(1s, samples);
  ASSERT_TRUE(block.has_value());
  EXPECT_EQ(block->settings_generation, after->settings_generation);
}

TEST_F(Rsa, ConfiguringWithoutChangesKeepsTheGeneration) {
  auto const instrument = open();
  auto const first = instrument.spectrum()->configure(request_spectrum());
  auto const second = instrument.spectrum()->configure(request_spectrum());
  ASSERT_TRUE(first.has_value() && second.has_value());
  EXPECT_EQ(first->settings_generation, second->settings_generation);
}

TEST_F(Rsa, TheGeneratorStaysOffAndKeepsALevelAskedForWhileOff) {
  auto const instrument = open();
  auto const applied = instrument.signal_source()->configure(request_source(-30.0, false));
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_FALSE(applied->output_on);
  EXPECT_EQ(applied->level_dbm, -30.0) << "the library takes a level only while the generator is enabled";
  EXPECT_FALSE(called("TRKGEN_SetOutputLevel"));
  EXPECT_FALSE(called("TRKGEN_SetEnable(true)"));
}

TEST_F(Rsa, TheGeneratorGoesOnAndThenGetsItsLevel) {
  auto const instrument = open();
  auto const applied = instrument.signal_source()->configure(request_source(-30.0, true));
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_TRUE(applied->output_on);
  EXPECT_EQ(fake.tg_level, -30.0);
  EXPECT_LT(index_of("TRKGEN_SetEnable(true)"), index_of("TRKGEN_SetOutputLevel"));
}

TEST_F(Rsa, TheGeneratorLevelOutsideTheRangeIsRefused) {
  auto const instrument = open();
  for(double const level : {-50.0, 0.0, quiet_nan}) {
    SCOPED_TRACE(level);
    auto const applied = instrument.signal_source()->configure(request_source(level, true));
    ASSERT_FALSE(applied.has_value());
    EXPECT_EQ(applied.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(applied.error().field, RFBENCH_SOURCE_LEVEL);
  }
  EXPECT_FALSE(called("TRKGEN_SetEnable(true)"));
}

TEST_F(Rsa, TheGeneratorDoesNotGoOnAtALevelNobodyAskedFor) {
  auto const instrument = open();
  RfbenchSignalSourceSettings request = rfbench::make_source_settings();
  request.fields = RFBENCH_SOURCE_OUTPUT;
  request.output_on = true;
  auto const applied = instrument.signal_source()->configure(request);
  ASSERT_FALSE(applied.has_value());
  EXPECT_EQ(applied.error().field, RFBENCH_SOURCE_OUTPUT);
  EXPECT_FALSE(called("TRKGEN_SetEnable(true)"));
}

TEST_F(Rsa, AFailedLevelTakesTheGeneratorOffAgain) {
  auto const instrument = open();
  fake.tg_level_status = vendor::errorFailed;
  auto const applied = instrument.signal_source()->configure(request_source(-30.0, true));
  ASSERT_FALSE(applied.has_value());
  EXPECT_FALSE(fake.tg_enabled);
  EXPECT_FALSE(instrument.signal_source()->settings()->output_on);
}

TEST_F(Rsa, TheGeneratorFollowsTheCenterFrequencyOfTheAnalyzer) {
  auto const instrument = open();
  ASSERT_TRUE(instrument.spectrum()->configure(request_spectrum()).has_value());
  auto const settings = instrument.signal_source()->settings();
  ASSERT_TRUE(settings.has_value());
  EXPECT_EQ(settings->frequency_hz, 98e6);
  RfbenchSignalSourceSettings request = rfbench::make_source_settings();
  request.fields = RFBENCH_SOURCE_FREQUENCY;
  request.frequency_hz = 100e6;
  EXPECT_EQ(instrument.signal_source()->configure(request).error().status, RFBENCH_ERROR_UNSUPPORTED);
}

TEST_F(Rsa, TheDeviceSettingsAreDescribedWithTheirFlags) {
  auto const instrument = open();
  auto const descriptors = instrument.device_settings()->describe();
  ASSERT_TRUE(descriptors.has_value());
  std::vector<std::string> names;
  for(rfbench::SettingDescriptor const &descriptor : *descriptors) {
    names.push_back(descriptor.name);
    bool const read_only =
        descriptor.name == "rsa.over_temperature" || descriptor.name == "rsa.warmed_up" || descriptor.name == "rsa.alignment_needed";
    EXPECT_EQ((descriptor.flags & RFBENCH_SETTING_READ_ONLY) != 0, read_only) << descriptor.name;
    EXPECT_EQ((descriptor.flags & RFBENCH_SETTING_OUTPUT) != 0, descriptor.name == "rsa.gnss_antenna_power") << descriptor.name;
  }
  EXPECT_EQ(names, (std::vector<std::string>{"rsa.preamp", "rsa.attenuation_auto", "rsa.attenuation_db", "rsa.frequency_reference", "rsa.window",
                                             "rsa.gnss_antenna_power", "rsa.over_temperature", "rsa.warmed_up", "rsa.alignment_needed"}));
  EXPECT_EQ(descriptors->at(3).choices, (std::vector<std::string>{"internal", "external", "gnss"}));
}

TEST_F(Rsa, AnAnalyzerWithoutGnssHasNoAntennaPowerSetting) {
  fake.gnss_installed = false;
  auto const instrument = open();
  EXPECT_EQ(instrument.device_settings()->get("rsa.gnss_antenna_power").error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_FALSE(called("GNSS_SetAntennaPower(false)"));
}

TEST_F(Rsa, ThePreampAndTheAttenuatorGoToTheLibrary) {
  auto const instrument = open();
  auto const settings = *instrument.device_settings();
  ASSERT_TRUE(settings.set("rsa.preamp", flag(true)).has_value());
  EXPECT_TRUE(fake.preamp);
  EXPECT_TRUE(settings.get("rsa.preamp")->boolean);
  rfbench::Value attenuation;
  attenuation.type = RFBENCH_VALUE_INTEGER;
  attenuation.integer = 20;
  EXPECT_EQ(settings.set("rsa.attenuation_db", attenuation).error().status, RFBENCH_ERROR_INVALID_ARGUMENT) << "the analyzer picks the attenuator";
  ASSERT_TRUE(settings.set("rsa.attenuation_auto", flag(false)).has_value());
  auto const applied = settings.set("rsa.attenuation_db", attenuation);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(fake.attenuator, -20.0) << "the library counts negative decibels";
  EXPECT_EQ(applied->integer, 20);
  attenuation.integer = 52;
  EXPECT_EQ(settings.set("rsa.attenuation_db", attenuation).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}

TEST_F(Rsa, AChangedDeviceSettingStartsANewGeneration) {
  auto const instrument = open();
  auto const before = instrument.spectrum()->configure(request_spectrum());
  ASSERT_TRUE(instrument.device_settings()->set("rsa.preamp", flag(true)).has_value());
  auto const after = instrument.spectrum()->settings();
  ASSERT_TRUE(before.has_value() && after.has_value());
  EXPECT_NE(before->settings_generation, after->settings_generation);
  ASSERT_TRUE(instrument.device_settings()->set("rsa.preamp", flag(true)).has_value());
  EXPECT_EQ(instrument.spectrum()->settings()->settings_generation, after->settings_generation) << "the same value changes nothing";
}

TEST_F(Rsa, ASettingOfTheDeviceStopsAndRestartsTheStream) {
  auto const instrument = open();
  auto const iq = *instrument.iq();
  ASSERT_TRUE(iq.configure(request_iq()).has_value());
  ASSERT_TRUE(iq.start().has_value());
  fake.calls.clear();
  ASSERT_TRUE(instrument.device_settings()->set("rsa.preamp", flag(true)).has_value());
  EXPECT_LT(index_of("IQSTREAM_Stop"), index_of("CONFIG_SetRFPreampEnable"));
  EXPECT_LT(index_of("CONFIG_SetRFPreampEnable"), index_of("IQSTREAM_Start"));
  EXPECT_TRUE(fake.streaming);
}

TEST_F(Rsa, TheWindowGoesToTheSpectrumSettings) {
  auto const instrument = open();
  ASSERT_TRUE(instrument.device_settings()->set("rsa.window", text("hann")).has_value());
  EXPECT_EQ(fake.last_set.window, vendor::SpectrumWindow_Hann);
  EXPECT_EQ(instrument.device_settings()->get("rsa.window")->text, "hann");
  EXPECT_EQ(instrument.device_settings()->set("rsa.window", text("triangle")).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}

TEST_F(Rsa, ThePowerAndAlignmentStatesAreReadOnly) {
  auto const instrument = open();
  auto const settings = *instrument.device_settings();
  fake.warmed_up = true;
  fake.over_temperature = true;
  fake.alignment_needed = false;
  EXPECT_TRUE(settings.get("rsa.warmed_up")->boolean);
  EXPECT_TRUE(settings.get("rsa.over_temperature")->boolean);
  EXPECT_FALSE(settings.get("rsa.alignment_needed")->boolean);
  EXPECT_EQ(settings.set("rsa.warmed_up", flag(false)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}

TEST_F(Rsa, AnExternalReferenceWithoutASignalLeavesTheInternalOne) {
  auto const instrument = open();
  fake.external_reference_fails = true;
  auto const applied = instrument.device_settings()->set("rsa.frequency_reference", text("external"));
  ASSERT_FALSE(applied.has_value());
  EXPECT_EQ(fake.source, vendor::FRS_INTERNAL);
  EXPECT_EQ(instrument.device_settings()->get("rsa.frequency_reference")->text, "internal");
  fake.external_reference_fails = false;
  ASSERT_TRUE(instrument.device_settings()->set("rsa.frequency_reference", text("external")).has_value());
  EXPECT_EQ(fake.source, vendor::FRS_EXTREF);
}

TEST_F(Rsa, ClosingGoesBackToTheInternalReference) {
  {
    auto const instrument = open();
    ASSERT_TRUE(instrument.device_settings()->set("rsa.frequency_reference", text("external")).has_value());
  }
  EXPECT_EQ(fake.source, vendor::FRS_INTERNAL);
}

TEST_F(Rsa, TheAntennaPowerNeedsTheReceiverAndGoesOffWithIt) {
  auto const instrument = open();
  auto const settings = *instrument.device_settings();
  ASSERT_TRUE(settings.set("rsa.gnss_antenna_power", flag(true)).has_value());
  EXPECT_LT(index_of("GNSS_SetEnable(true)"), index_of("GNSS_SetAntennaPower(true)"));
  EXPECT_TRUE(fake.gnss_power);
  EXPECT_TRUE(settings.get("rsa.gnss_antenna_power")->boolean);
  ASSERT_TRUE(settings.set("rsa.gnss_antenna_power", flag(false)).has_value());
  EXPECT_FALSE(fake.gnss_power);
  EXPECT_FALSE(fake.gnss_enabled) << "the receiver runs only for the reference or the antenna";
}
