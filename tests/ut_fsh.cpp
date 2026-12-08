// The FSH driver on recorded SCPI sessions: the settings and a trace of the FSH20, its device settings, two vector network analyzer sweeps, the
// refusals before any command, an instrument that is no FSH, an FSH found in another mode, and an error the FSH reports.
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <span>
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

// The request of the recorded session tests/data/fsh_vna.jsonl, made by the hardware test TheVnaMeasuresTheThroughOfThePadAndLeavesTheGeneratorOff.
[[nodiscard]] RfbenchSParametersSettings recorded_vna_request(double stimulus_dbm) {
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
  return sum / static_cast<double>(values.size());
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
  EXPECT_EQ(identity->active_capabilities, (std::vector<std::string>{"spectrum.v1", "device_settings.v1"}));
  auto const spectrum = *instrument->spectrum();
  auto const limits = spectrum.limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_EQ(limits->limits.frequency_hz.max, 20e9);
  EXPECT_EQ(limits->rbw_values.size(), 16U);
  EXPECT_EQ(limits->limits.attenuation_step_db, 5.0);
  auto const before = spectrum.settings();
  ASSERT_TRUE(before.has_value());
  EXPECT_EQ(before->center_hz, 1e9);
  EXPECT_FALSE(before->rbw_auto);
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
        Refusal{"CenterAboveTheRange", [](RfbenchSpectrumSettings &r) { r.center_hz = 25e9; }, RFBENCH_ERROR_INVALID_ARGUMENT,
                RFBENCH_SPECTRUM_FREQUENCY},
        Refusal{"RangeBelowZero",
                [](RfbenchSpectrumSettings &r) {
                  r.center_hz = 1e6;
                  r.span_hz = 3e6;
                },
                RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_SPECTRUM_FREQUENCY},
        Refusal{"SpanBelow10Hz", [](RfbenchSpectrumSettings &r) { r.span_hz = 5; }, RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_SPECTRUM_FREQUENCY},
        Refusal{"NanCenter", [](RfbenchSpectrumSettings &r) { r.center_hz = std::nan(""); }, RFBENCH_ERROR_INVALID_ARGUMENT,
                RFBENCH_SPECTRUM_FREQUENCY},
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
        Refusal{"SweepTimeTooShort",
                [](RfbenchSpectrumSettings &r) {
                  r.sweep_time_s = 1e-3;
                  r.sweep_time_auto = false;
                },
                RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_SPECTRUM_SWEEP_TIME},
        Refusal{"VideoTrigger", [](RfbenchSpectrumSettings &r) { r.trigger.source = RFBENCH_TRIGGER_SOURCE_VIDEO; }, RFBENCH_ERROR_UNSUPPORTED,
                RFBENCH_SPECTRUM_TRIGGER},
        Refusal{"Impedance", [](RfbenchSpectrumSettings &r) { r.input_impedance_ohm = 60; }, RFBENCH_ERROR_INVALID_ARGUMENT,
                RFBENCH_SPECTRUM_INPUT_IMPEDANCE},
        Refusal{"External5MHz",
                [](RfbenchSpectrumSettings &r) {
                  r.frequency_reference = RFBENCH_REFERENCE_EXTERNAL;
                  r.external_reference_hz = 5e6;
                },
                RFBENCH_ERROR_UNSUPPORTED, RFBENCH_SPECTRUM_FREQUENCY_REFERENCE},
        Refusal{"UnknownField", [](RfbenchSpectrumSettings &r) { r.fields |= 1ULL << 40U; }, RFBENCH_ERROR_UNSUPPORTED, 1ULL << 40U}),
    [](auto const &info) { return std::string{info.param.name}; });

// The FSH enters its network analyzer mode for the configure, measures S12 and S22 one after the other into one sweep, and leaves the
// mode with the generator at its lowest level at close: the replay holds SOUR:TG:POW -40 before INST SAN.
TEST(Fsh, MeasuresS12AndS22InTheNetworkAnalyzerMode) {
  auto const instrument = rfbench::Instrument::open(replay("fsh_vna.jsonl"));
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const vna = instrument->s_parameters();
  ASSERT_TRUE(vna.has_value());
  EXPECT_EQ(vna->settings().error().status, RFBENCH_ERROR_WRONG_MODE); // a spectrum analyzer until a configure
  auto const limits = vna->limits();
  ASSERT_TRUE(limits.has_value()) << limits.error().message;
  EXPECT_EQ(limits->ports, 2U);
  EXPECT_EQ(limits->parameters, RFBENCH_S_PARAMETER(1, 2) | RFBENCH_S_PARAMETER(2, 2));
  EXPECT_EQ(limits->frequency_hz.min, 100e3);
  EXPECT_EQ(limits->frequency_hz.max, 8e9);
  EXPECT_EQ(limits->stimulus_level_dbm.min, -40.0);
  EXPECT_EQ(limits->stimulus_level_dbm.max, 0.0);
  auto const applied = vna->configure(recorded_vna_request(-20.0));
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(applied->start_hz, 100e6);
  EXPECT_EQ(applied->stop_hz, 3e9);
  EXPECT_EQ(applied->if_bandwidth_hz, 10e3);
  EXPECT_EQ(applied->stimulus_level_dbm, -20.0);
  EXPECT_EQ(applied->points, 631U);
  EXPECT_EQ(applied->parameters, RFBENCH_S_PARAMETER(1, 2) | RFBENCH_S_PARAMETER(2, 2));
  EXPECT_EQ(instrument->identity()->active_capabilities, (std::vector<std::string>{"s_parameters.v1", "device_settings.v1"}));
  EXPECT_EQ(instrument->spectrum()->acquire(std::chrono::seconds{1}).error().status, RFBENCH_ERROR_WRONG_MODE);
  auto const sweep = vna->acquire(std::chrono::seconds{60});
  ASSERT_TRUE(sweep.has_value()) << sweep.error().message;
  EXPECT_EQ(sweep->header.calibration, RFBENCH_CALIBRATION_INSTRUMENT);
  EXPECT_EQ(sweep->header.flags & RFBENCH_RESULT_UNCALIBRATED, 0U);
  EXPECT_DOUBLE_EQ(sweep->s_parameters()->start_hz, 100e6);
  EXPECT_DOUBLE_EQ(sweep->s_parameters()->stop_hz, 3e9);
  EXPECT_DOUBLE_EQ(sweep->s_parameters()->reference_impedance_ohm, 50.0);
  auto const s12 = sweep->s_parameter(RFBENCH_S_PARAMETER(1, 2));
  auto const s22 = sweep->s_parameter(RFBENCH_S_PARAMETER(2, 2));
  ASSERT_EQ(s12.size(), 631U);
  ASSERT_EQ(s22.size(), 631U);
  EXPECT_TRUE(sweep->s_parameter(RFBENCH_S_PARAMETER(1, 1)).empty());
  EXPECT_NEAR(mean_db(s12), -10.0, 1.5); // the 10 dB attenuator between the ports
  EXPECT_LT(mean_db(s22), -3.0);
  auto const quieter = vna->configure(recorded_vna_request(-30.0));
  ASSERT_TRUE(quieter.has_value()) << quieter.error().message;
  EXPECT_EQ(quieter->stimulus_level_dbm, -30.0);
  auto const again = vna->acquire(std::chrono::seconds{60});
  ASSERT_TRUE(again.has_value()) << again.error().message;
  EXPECT_EQ(again->s_parameters()->applied.stimulus_level_dbm, -30.0);
  EXPECT_NEAR(mean_db(again->s_parameter(RFBENCH_S_PARAMETER(1, 2))), mean_db(s12), 0.5);
}

// A refused network analyzer request names its field and sends nothing: the FSH stays a spectrum analyzer.
struct VnaRefusal {
  char const *name;
  void (*change)(RfbenchSParametersSettings &);
  RfbenchStatus status;
  std::uint64_t field;
};

class FshVnaRefusal : public testing::TestWithParam<VnaRefusal> {};

TEST_P(FshVnaRefusal, NamesTheFieldAndSendsNothing) {
  auto const instrument = rfbench::Instrument::open(replay("fsh_vna.jsonl"));
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  RfbenchSParametersSettings request = recorded_vna_request(-20.0);
  GetParam().change(request);
  auto const result = instrument->s_parameters()->configure(request);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, GetParam().status) << result.error().message;
  EXPECT_EQ(result.error().field, GetParam().field) << result.error().message;
  EXPECT_EQ(instrument->identity()->active_capabilities, (std::vector<std::string>{"spectrum.v1", "device_settings.v1"}));
}

INSTANTIATE_TEST_SUITE_P(Settings, FshVnaRefusal,
                         testing::Values(VnaRefusal{"StartBelowTheRange", [](RfbenchSParametersSettings &r) { r.start_hz = 50e3; },
                                                    RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_S_PARAMETERS_FREQUENCY},
                                         VnaRefusal{"StopAbove8GHz", [](RfbenchSParametersSettings &r) { r.stop_hz = 9e9; },
                                                    RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_S_PARAMETERS_FREQUENCY},
                                         VnaRefusal{"Falling",
                                                    [](RfbenchSParametersSettings &r) {
                                                      r.start_hz = 2e9;
                                                      r.stop_hz = 1e9;
                                                    },
                                                    RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_S_PARAMETERS_FREQUENCY},
                                         VnaRefusal{"Points",
                                                    [](RfbenchSParametersSettings &r) {
                                                      r.points = 201;
                                                      r.fields |= RFBENCH_S_PARAMETERS_POINTS;
                                                    },
                                                    RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_S_PARAMETERS_POINTS},
                                         VnaRefusal{"IfBandwidthBetweenSteps", [](RfbenchSParametersSettings &r) { r.if_bandwidth_hz = 20e3; },
                                                    RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_S_PARAMETERS_IF_BANDWIDTH},
                                         VnaRefusal{"StimulusAbove0dBm", [](RfbenchSParametersSettings &r) { r.stimulus_level_dbm = 1; },
                                                    RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_S_PARAMETERS_STIMULUS_LEVEL},
                                         VnaRefusal{"StimulusBetweenSteps", [](RfbenchSParametersSettings &r) { r.stimulus_level_dbm = -20.5; },
                                                    RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_S_PARAMETERS_STIMULUS_LEVEL},
                                         VnaRefusal{"NanStimulus", [](RfbenchSParametersSettings &r) { r.stimulus_level_dbm = std::nan(""); },
                                                    RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_S_PARAMETERS_STIMULUS_LEVEL},
                                         VnaRefusal{"S11", [](RfbenchSParametersSettings &r) { r.parameters = RFBENCH_S_PARAMETER(1, 1); },
                                                    RFBENCH_ERROR_UNSUPPORTED, RFBENCH_S_PARAMETERS_PARAMETERS},
                                         VnaRefusal{"NoParameter", [](RfbenchSParametersSettings &r) { r.parameters = 0; }, RFBENCH_ERROR_UNSUPPORTED,
                                                    RFBENCH_S_PARAMETERS_PARAMETERS},
                                         VnaRefusal{"AverageOf1000", [](RfbenchSParametersSettings &r) { r.average_count = 1000; },
                                                    RFBENCH_ERROR_INVALID_ARGUMENT, RFBENCH_S_PARAMETERS_AVERAGING},
                                         VnaRefusal{"UnknownField", [](RfbenchSParametersSettings &r) { r.fields |= 1ULL << 40U; },
                                                    RFBENCH_ERROR_UNSUPPORTED, 1ULL << 40U}),
                         [](auto const &info) { return std::string{info.param.name}; });

TEST(Fsh, ReadsItsPowerSourceAndABatteryLevelItDoesNotReport) {
  auto const instrument = rfbench::Instrument::open(replay("fsh_settings.jsonl")); // on its power supply: SYST:POW:STAT? is 9.91e37
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const settings = *instrument->device_settings();
  auto const descriptors = settings.describe();
  ASSERT_TRUE(descriptors.has_value());
  ASSERT_EQ(descriptors->size(), 2U);
  EXPECT_EQ((*descriptors)[1].name, "fsh.battery_percent");
  EXPECT_NE((*descriptors)[1].flags & RFBENCH_SETTING_READ_ONLY, 0U);
  EXPECT_EQ(settings.get("fsh.power_source")->text, "mains");
  auto const battery = settings.get("fsh.battery_percent");
  ASSERT_TRUE(battery.has_value()) << battery.error().message;
  EXPECT_TRUE(std::isnan(battery->number));
  EXPECT_EQ(settings.set("fsh.power_source", rfbench::Value{.type = RFBENCH_VALUE_CHOICE, .text = "battery"}).error().status,
            RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(settings.get("fsh.brightness").error().status, RFBENCH_ERROR_UNSUPPORTED);
}

TEST(Fsh, RefusesAnInstrumentThatIsNoFsh) {
  auto const instrument = rfbench::Instrument::open(replay("fsh_not_an_fsh.jsonl"));
  ASSERT_FALSE(instrument.has_value());
  EXPECT_EQ(instrument.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_NE(instrument.error().message.find("N9320B"), std::string::npos) << instrument.error().message;
}

TEST(Fsh, LeavesAnotherModeForTheSpectrumAnalyzerAtOpen) {
  // the replay holds the generator's lowest level before INST SAN, and the FSH answering NAN twice while it switches
  auto const instrument = rfbench::Instrument::open(replay("fsh_open_in_network_mode.jsonl"));
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const identity = instrument->identity();
  EXPECT_EQ(identity->capabilities, (std::vector<std::string>{"spectrum.v1", "device_settings.v1", "s_parameters.v1"}));
  EXPECT_EQ(identity->active_capabilities, (std::vector<std::string>{"spectrum.v1", "device_settings.v1"}));
  EXPECT_EQ(instrument->spectrum()->settings()->center_hz, 1e9);
}

TEST(Fsh, ReportsTheErrorTheFshGivesAndTheSettingsItKept) {
  auto const instrument = rfbench::Instrument::open(replay("fsh_device_error.jsonl"));
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const result = instrument->spectrum()->configure(recorded_request());
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, RFBENCH_ERROR_DEVICE);
  EXPECT_NE(result.error().message.find("-222"), std::string::npos) << result.error().message;
  EXPECT_EQ(instrument->spectrum()->settings()->center_hz, 1e9); // read back after the refusal
}

TEST(Fsh, RefusesAnAddressWithoutAHostOrWithABadPort) {
  for(char const *address : {"fsh:", "fsh:host:99999", "fsh:host:12x", "fsh:host?other=1"}) {
    auto const instrument = rfbench::Instrument::open(address);
    ASSERT_FALSE(instrument.has_value()) << address;
    EXPECT_EQ(instrument.error().status, RFBENCH_ERROR_INVALID_ARGUMENT) << address << ": " << instrument.error().message;
  }
}
