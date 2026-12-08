// The FSH driver on recorded SCPI sessions: the settings and a trace of the FSH20, the refusals before any command, an instrument that is no
// FSH, an FSH found in another mode, and an error the FSH reports.
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/instrument.hpp"

namespace {

[[nodiscard]] std::string replay(std::string const &name) { return "fsh:replay=" RFBENCH_TEST_DATA_DIR "/" + name; }

// The request of the recorded session tests/data/fsh_spectrum.jsonl, made by the hardware test AppliesEverySettingAndReadsItBack.
[[nodiscard]] RfbenchSpectrumSettings recorded_request() {
  RfbenchSpectrumSettings settings = rfbench::make_spectrum_settings();
  settings.center_hz = 433.92e6;
  settings.span_hz = 2e6;
  settings.rbw_hz = 30e3;
  settings.vbw_hz = 10e3;
  settings.detector = RFBENCH_DETECTOR_PEAK;
  settings.trace_mode = RFBENCH_TRACE_AVERAGE;
  settings.average_count = 4;
  settings.reference_level_dbm = -30;
  settings.reference_level_offset_db = 0;
  settings.attenuation_db = 10;
  settings.preamp = false;
  settings.sweep_time_auto = true;
  settings.input_impedance_ohm = 50;
  settings.frequency_reference = RFBENCH_REFERENCE_INTERNAL;
  settings.points = 631;
  settings.trigger.position = 0;
  settings.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_VBW | RFBENCH_SPECTRUM_DETECTOR |
                    RFBENCH_SPECTRUM_TRACE_MODE | RFBENCH_SPECTRUM_REFERENCE_LEVEL | RFBENCH_SPECTRUM_ATTENUATION | RFBENCH_SPECTRUM_PREAMP |
                    RFBENCH_SPECTRUM_SWEEP_TIME | RFBENCH_SPECTRUM_REFERENCE_LEVEL_OFFSET | RFBENCH_SPECTRUM_INPUT_IMPEDANCE |
                    RFBENCH_SPECTRUM_FREQUENCY_REFERENCE | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_TRIGGER;
  return settings;
}

} // namespace

TEST(Fsh, AppliesTheSettingsAndDeliversATrace) {
  auto const instrument = rfbench::Instrument::open(replay("fsh_spectrum.jsonl"));
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const identity = instrument->identity();
  EXPECT_EQ(identity->vendor, "Rohde & Schwarz");
  EXPECT_EQ(identity->model, "FSH20");
  EXPECT_EQ(identity->serial, "120655/030");
  EXPECT_EQ(identity->firmware, "V3.50");
  EXPECT_EQ(identity->options, "K40,K42,K43,K15,K16");
  auto const spectrum = *instrument->spectrum();
  auto const limits = spectrum.limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_EQ(limits->limits.frequency_hz.max, 20e9);
  EXPECT_EQ(limits->rbw_values.size(), 16U);
  EXPECT_EQ(limits->limits.attenuation_step_db, 5.0);
  auto const before = spectrum.settings();
  ASSERT_TRUE(before.has_value());
  EXPECT_EQ(before->center_hz, 101e6);
  EXPECT_TRUE(before->rbw_auto);
  auto const applied = spectrum.configure(recorded_request());
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(applied->center_hz, 433.92e6);
  EXPECT_EQ(applied->rbw_hz, 30e3);
  EXPECT_FALSE(applied->rbw_auto);
  EXPECT_EQ(applied->trace_mode, RFBENCH_TRACE_AVERAGE);
  EXPECT_EQ(applied->average_count, 4U);
  EXPECT_EQ(applied->attenuation_db, 10.0);
  EXPECT_EQ(applied->trigger.source, RFBENCH_TRIGGER_SOURCE_CHANNEL);
  EXPECT_EQ(applied->trigger.mode, RFBENCH_TRIGGER_MODE_AUTO);
  EXPECT_GT(applied->settings_generation, before->settings_generation);
  auto const trace = spectrum.acquire(std::chrono::seconds{30});
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  EXPECT_EQ(trace->levels().size(), 631U);
  EXPECT_EQ(trace->spectrum()->start_hz, 432.92e6);
  EXPECT_EQ(trace->spectrum()->stop_hz, 434.92e6);
  EXPECT_EQ(trace->header.flags, 0U);
  EXPECT_EQ(trace->header.unit, RFBENCH_UNIT_DBM);
  EXPECT_EQ(trace->header.time.source, RFBENCH_TIME_HOST);
  EXPECT_GT(trace->spectrum()->end.ns, trace->header.time.ns);
  EXPECT_EQ(trace->header.settings_generation, applied->settings_generation);
  EXPECT_LT(trace->levels()[315], -80.0F);
  RfbenchSpectrumSettings automatic = rfbench::make_spectrum_settings();
  automatic.rbw_auto = automatic.vbw_auto = automatic.attenuation_auto = true;
  automatic.trace_mode = RFBENCH_TRACE_CLEAR_WRITE;
  automatic.average_count = 1;
  automatic.fields = RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_VBW | RFBENCH_SPECTRUM_ATTENUATION | RFBENCH_SPECTRUM_TRACE_MODE;
  auto const coupled = spectrum.configure(automatic);
  ASSERT_TRUE(coupled.has_value()) << coupled.error().message;
  EXPECT_TRUE(coupled->rbw_auto);
  EXPECT_TRUE(coupled->attenuation_auto);
  EXPECT_EQ(coupled->trace_mode, RFBENCH_TRACE_CLEAR_WRITE);
}

// A refused request names its field and sends nothing: the replay holds no command for it.
struct Refusal {
  char const *name;
  void (*change)(RfbenchSpectrumSettings &);
  RfbenchStatus status;
  std::uint64_t field;
};

class FshRefusal : public testing::TestWithParam<Refusal> {};

TEST_P(FshRefusal, NamesTheFieldAndSendsNothing) {
  auto const instrument = rfbench::Instrument::open(replay("fsh_spectrum.jsonl"));
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  RfbenchSpectrumSettings request = recorded_request();
  GetParam().change(request);
  auto const result = instrument->spectrum()->configure(request);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, GetParam().status) << result.error().message;
  EXPECT_EQ(result.error().field, GetParam().field) << result.error().message;
}

INSTANTIATE_TEST_SUITE_P(
    Settings, FshRefusal,
    testing::Values(
        Refusal{"CenterAboveTheRange", [](RfbenchSpectrumSettings &r) { r.center_hz = 25e9; }, RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_SPECTRUM_FREQUENCY},
        Refusal{"RangeBelowZero", [](RfbenchSpectrumSettings &r) { r.center_hz = 1e6; r.span_hz = 3e6; }, RFBENCH_ERROR_INVALID_ARGUMENT,
                RFBENCH_SPECTRUM_FREQUENCY},
        Refusal{"SpanBelow10Hz", [](RfbenchSpectrumSettings &r) { r.span_hz = 5; }, RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_SPECTRUM_FREQUENCY},
        Refusal{"NanCenter", [](RfbenchSpectrumSettings &r) { r.center_hz = std::nan(""); }, RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_SPECTRUM_FREQUENCY},
        Refusal{"Points", [](RfbenchSpectrumSettings &r) { r.points = 1001; }, RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_SPECTRUM_POINTS},
        Refusal{"RbwBetweenSteps", [](RfbenchSpectrumSettings &r) { r.rbw_hz = 7e3; }, RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_SPECTRUM_RBW},
        Refusal{"VbwAboveTheSteps", [](RfbenchSpectrumSettings &r) { r.vbw_hz = 5e6; }, RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_SPECTRUM_VBW},
        Refusal{"QuasiPeak", [](RfbenchSpectrumSettings &r) { r.detector = RFBENCH_DETECTOR_QUASI_PEAK; }, RFBENCH_ERROR_UNSUPPORTED,
                RFBENCH_SPECTRUM_DETECTOR},
        Refusal{"AverageOf1000", [](RfbenchSpectrumSettings &r) { r.average_count = 1000; }, RFBENCH_ERROR_INVALID_ARGUMENT,
                RFBENCH_SPECTRUM_TRACE_MODE},
        Refusal{"ReferenceLevel", [](RfbenchSpectrumSettings &r) { r.reference_level_dbm = 40; }, RFBENCH_ERROR_INVALID_ARGUMENT,
                RFBENCH_SPECTRUM_REFERENCE_LEVEL},
        Refusal{"AttenuationBetweenSteps", [](RfbenchSpectrumSettings &r) { r.attenuation_db = 7; }, RFBENCH_ERROR_INVALID_ARGUMENT,
                RFBENCH_SPECTRUM_ATTENUATION},
        Refusal{"SweepTimeTooShort", [](RfbenchSpectrumSettings &r) { r.sweep_time_s = 1e-3; r.sweep_time_auto = false; }, RFBENCH_ERROR_INVALID_ARGUMENT,
                RFBENCH_SPECTRUM_SWEEP_TIME},
        Refusal{"VideoTrigger", [](RfbenchSpectrumSettings &r) { r.trigger.source = RFBENCH_TRIGGER_SOURCE_VIDEO; }, RFBENCH_ERROR_UNSUPPORTED,
                RFBENCH_SPECTRUM_TRIGGER},
        Refusal{"Impedance", [](RfbenchSpectrumSettings &r) { r.input_impedance_ohm = 60; }, RFBENCH_ERROR_INVALID_ARGUMENT,
                RFBENCH_SPECTRUM_INPUT_IMPEDANCE},
        Refusal{"External5MHz", [](RfbenchSpectrumSettings &r) { r.frequency_reference = RFBENCH_REFERENCE_EXTERNAL; r.external_reference_hz = 5e6; },
                RFBENCH_ERROR_UNSUPPORTED, RFBENCH_SPECTRUM_FREQUENCY_REFERENCE},
        Refusal{"UnknownField", [](RfbenchSpectrumSettings &r) { r.fields |= 1ULL << 40U; }, RFBENCH_ERROR_UNSUPPORTED, 1ULL << 40U}),
    [](auto const &info) { return std::string{info.param.name}; });

TEST(Fsh, RefusesAnInstrumentThatIsNoFsh) {
  auto const instrument = rfbench::Instrument::open(replay("fsh_not_an_fsh.jsonl"));
  ASSERT_FALSE(instrument.has_value());
  EXPECT_EQ(instrument.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_NE(instrument.error().message.find("N9320B"), std::string::npos) << instrument.error().message;
}

TEST(Fsh, LeavesAnotherModeForTheSpectrumAnalyzerAtOpen) {
  auto const instrument = rfbench::Instrument::open(replay("fsh_open_in_network_mode.jsonl")); // the replay holds INST SAN
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  EXPECT_EQ(instrument->spectrum()->settings()->center_hz, 101e6);
}

TEST(Fsh, ReportsTheErrorTheFshGivesAndTheSettingsItKept) {
  auto const instrument = rfbench::Instrument::open(replay("fsh_device_error.jsonl"));
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const result = instrument->spectrum()->configure(recorded_request());
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, RFBENCH_ERROR_DEVICE);
  EXPECT_NE(result.error().message.find("-222"), std::string::npos) << result.error().message;
  EXPECT_EQ(instrument->spectrum()->settings()->center_hz, 101e6); // read back after the refusal
}

TEST(Fsh, RefusesAnAddressWithoutAHostOrWithABadPort) {
  for(char const *address : {"fsh:", "fsh:host:99999", "fsh:host:12x", "fsh:host?other=1"}) {
    auto const instrument = rfbench::Instrument::open(address);
    ASSERT_FALSE(instrument.has_value()) << address;
    EXPECT_EQ(instrument.error().status, RFBENCH_ERROR_INVALID_ARGUMENT) << address << ": " << instrument.error().message;
  }
}
