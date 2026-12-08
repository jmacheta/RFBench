// The scenario simulator through the host: one correct scenario per capability class, and the failing ones — a refused setting,
// a timeout, a disconnect mid-stream, a bad reply, an over-limit applied output, a refused scenario key — and the host events,
// actions and file and inline addresses of scenarios.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

#include "control_test_support.hpp"
#include "rfbench/driver.hpp"
#include "rfbench/engine.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/instrument_control.hpp"
#include "rfbench/plugins.hpp"
#include "scenario.hpp" // the sim's release token: a test releases the call its engine abandoned

namespace {

using namespace std::chrono_literals;
using control_test::eventually;
using control_test::inline_address;
using control_test::promised;
using rfbench::driver::fail;
using rfbench::driver::Result;

constexpr char const *spectrum_scenario = R"({"capabilities":[{"class":"spectrum.v1","rbw_hz":[1e3,10e3,100e3,1e6],
  "tones":[{"frequency_hz":2e9,"level_dbm":-40}]}]})";
constexpr char const *iq_scenario = R"({"capabilities":[{"class":"iq.v1","frequency_hz":[0,2e6],
  "tones":[{"frequency_hz":1e6,"level_dbm":-20}]}]})";
constexpr char const *waveform_scenario = R"({"capabilities":[{"class":"waveform.v1","sample_rate_hz":[1e5,1e8],
  "channels":[{"name":"CH1","unit":"V","scale":1,"offset":0,"frequency_hz":1e3,"amplitude":2},
              {"name":"CH2","unit":"V","scale":0.5,"offset":1,"frequency_hz":500,"amplitude":4}]}]})";
constexpr char const *sensor_scenario = R"({"capabilities":[{"class":"power_sensor.v1","frequency_hz":[1e6,26.5e9],
  "reading_dbm":-25,"cal_factor_db_per_ghz":0.02,"averaging_count":[1,16]}]})";
constexpr char const *vna_scenario = R"({"capabilities":[{"class":"s_parameters.v1","loss_db":6,"dut_delay_s":1e-9,"return_loss_db":30}]})";
constexpr char const *source_scenario = R"({"capabilities":[{"class":"signal_source.v1","frequency_hz":[1e6,6e9],"level_dbm":[-100,20]}]})";
constexpr char const *settings_scenario = R"({"capabilities":[{"class":"device_settings.v1",
  "settings":[{"name":"sim.knob","type":"number","unit":"dB","range":[0,10],"value":2}],
  "actions":[{"name":"zero","label":"Zero","help":"Subtracts the sensor's reading."}]}]})";

// One row of the correct-scenario table: a name for the test and the scenario's JSON.
struct ScenarioCase {
  std::string_view name;
  std::string_view body;
};

/**
 * Opens an instrument and says that it worked.
 *
 * @param address the address
 *
 * @return the instrument
 */
[[nodiscard]] rfbench::Instrument open_instrument(std::string_view address) {
  auto instrument = rfbench::Instrument::open(address);
  EXPECT_TRUE(instrument.has_value()) << instrument.error().message;
  return std::move(instrument).value();
}

} // namespace

// Every capability class has one correct scenario: its limits read, its data or settings answer, the result names the instance.
class ScenarioCorrect : public ::testing::TestWithParam<ScenarioCase> {
public:
  /**
   * @return the address of the parameter's scenario
   */
  [[nodiscard]] std::string address() const { return inline_address(GetParam().body); }
};

TEST_P(ScenarioCorrect, AnswersLimitsAndData) {
  auto const instrument = open_instrument(address());
  auto const instances = instrument.capabilities();
  ASSERT_TRUE(instances.has_value());
  ASSERT_FALSE(instances->empty());
  std::string const id = instances->front().id;
  if(id == RFBENCH_SPECTRUM_V1) {
    auto const spectrum = instrument.spectrum();
    ASSERT_TRUE(spectrum.has_value());
    auto const limits = spectrum->limits();
    ASSERT_TRUE(limits.has_value());
    EXPECT_GT(limits->limits.points.max, limits->limits.points.min);
    auto const trace = spectrum->acquire(5s);
    ASSERT_TRUE(trace.has_value()) << trace.error().message;
    EXPECT_EQ(trace->header.capability_id, RFBENCH_SPECTRUM_V1);
    EXPECT_EQ(trace->header.capability_index, 0U);
    EXPECT_EQ(trace->levels().size(), trace->spectrum()->applied.points);
  } else if(id == RFBENCH_IQ_V1) {
    auto const iq = instrument.iq();
    ASSERT_TRUE(iq.has_value());
    ASSERT_TRUE(iq->limits().has_value());
    ASSERT_TRUE(iq->start().has_value());
    std::vector<std::complex<float>> samples(1024);
    auto const block = iq->read(5s, std::span<std::complex<float>>(samples));
    ASSERT_TRUE(block.has_value()) << block.error().message;
    EXPECT_GT(block->count, 0U);
    iq->stop();
  } else if(id == RFBENCH_WAVEFORM_V1) {
    auto const scope = instrument.waveform();
    ASSERT_TRUE(scope.has_value());
    auto const limits = scope->limits();
    ASSERT_TRUE(limits.has_value());
    EXPECT_EQ(limits->channels, 2U);
    auto const applied = scope->settings();
    ASSERT_TRUE(applied.has_value());
    auto const record = scope->acquire(5s);
    ASSERT_TRUE(record.has_value()) << record.error().message;
    EXPECT_EQ(record->header.capability_id, RFBENCH_WAVEFORM_V1);
    EXPECT_EQ(record->header.capability_index, 0U);
    EXPECT_EQ(record->waveform()->segments, 1U);
    EXPECT_EQ(record->waveform()->waveform_channels.size(), applied->settings.channel_count);
    ASSERT_GE(record->waveform()->waveform_channels.size(), 2U);
    EXPECT_EQ(record->waveform()->waveform_channels[1].unit, "V");
    EXPECT_DOUBLE_EQ(record->waveform()->waveform_channels[1].scale, 0.5);
    EXPECT_DOUBLE_EQ(record->waveform()->x_increment_s, 1.0 / applied->settings.sample_rate_hz);
    // the default trigger position is 0.5: half of the record precedes the trigger point
    EXPECT_DOUBLE_EQ(record->waveform()->x_origin_s,
                     -0.5 * static_cast<double>(applied->settings.record_samples) * record->waveform()->x_increment_s);
    ASSERT_FALSE(record->waveform()->segment_times.empty());
    EXPECT_EQ(record->waveform()->segment_times.front().source, RFBENCH_TIME_HOST);
    auto const channel = record->channel<float>(0);
    ASSERT_FALSE(channel.empty());
    EXPECT_LT(std::ranges::max_element(channel, {}, [](float value) { return std::abs(value); })[0], 3.0F); // CH1: a two-volt sine
  } else if(id == RFBENCH_POWER_SENSOR_V1) {
    auto const sensor = instrument.power_sensor();
    ASSERT_TRUE(sensor.has_value());
    ASSERT_TRUE(sensor->limits().has_value());
    auto const reading = sensor->read(5s);
    ASSERT_TRUE(reading.has_value()) << reading.error().message;
    EXPECT_EQ(reading->header.capability_id, RFBENCH_POWER_SENSOR_V1);
    EXPECT_FALSE(reading->has_data()); // a scalar reading carries no block
    EXPECT_NEAR(reading->power()->value, -25.0, 1.0) << "the reading, with the cal factor of its frequency";
  } else if(id == RFBENCH_S_PARAMETERS_V1) {
    auto const vna = instrument.s_parameters();
    ASSERT_TRUE(vna.has_value());
    auto const limits = vna->limits();
    ASSERT_TRUE(limits.has_value());
    EXPECT_EQ(limits->ports, 2U);
    auto const sweep = vna->acquire(5s);
    ASSERT_TRUE(sweep.has_value()) << sweep.error().message;
    EXPECT_EQ(sweep->header.capability_id, RFBENCH_S_PARAMETERS_V1);
    EXPECT_EQ(sweep->header.capability_index, 0U);
    EXPECT_EQ(sweep->s_parameters()->parameters, limits->parameters);
    EXPECT_EQ(sweep->s_parameter(RFBENCH_S_PARAMETER(2, 1)).size(), sweep->s_parameters()->applied.points);
  } else if(id == RFBENCH_SIGNAL_SOURCE_V1) {
    auto const source = instrument.signal_source();
    ASSERT_TRUE(source.has_value());
    ASSERT_TRUE(source->limits().has_value());
    auto const settings = source->settings();
    ASSERT_TRUE(settings.has_value());
    EXPECT_TRUE(std::isfinite(settings->frequency_hz));
    EXPECT_FALSE(settings->output_on) << "an instrument opens with its outputs off";
  } else {
    ASSERT_EQ(id, RFBENCH_DEVICE_SETTINGS_V1);
    auto const device = instrument.device_settings();
    ASSERT_TRUE(device.has_value());
    auto const descriptors = device->describe();
    ASSERT_TRUE(descriptors.has_value());
    ASSERT_EQ(descriptors->size(), 2U); // the knob and the action, described among the settings
    EXPECT_EQ(descriptors->front().name, "sim.knob");
    EXPECT_EQ(descriptors->front().unit, "dB");
    EXPECT_EQ(descriptors->back().type, RFBENCH_VALUE_ACTION);
  }
}

constexpr std::array<ScenarioCase, 7> correct_cases{ScenarioCase{"spectrum", spectrum_scenario},       ScenarioCase{"iq", iq_scenario},
                                                    ScenarioCase{"waveform", waveform_scenario},       ScenarioCase{"power_sensor", sensor_scenario},
                                                    ScenarioCase{"s_parameters", vna_scenario},        ScenarioCase{"signal_source", source_scenario},
                                                    ScenarioCase{"device_settings", settings_scenario}};

INSTANTIATE_TEST_SUITE_P(Classes, ScenarioCorrect, ::testing::ValuesIn(correct_cases), [](auto const &info) { return std::string{info.param.name}; });

TEST(Scenario, TheSpectrumRefusesWhatItDoesNotHave) {
  auto const instrument = open_instrument(inline_address(spectrum_scenario));
  auto const spectrum = *instrument.spectrum();
  auto request = rfbench::make_spectrum_settings();
  request.fields = 1ULL << 40U;
  auto const unknown_bit = spectrum.configure(request);
  EXPECT_EQ(unknown_bit.error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(unknown_bit.error().field, 1ULL << 40U);
  request = rfbench::make_spectrum_settings();
  request.center_hz = 1e12;
  request.span_hz = 1e6;
  request.fields = RFBENCH_SPECTRUM_FREQUENCY;
  auto const refused = spectrum.configure(request);
  EXPECT_EQ(refused.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(refused.error().field, RFBENCH_SPECTRUM_FREQUENCY);
}

TEST(Scenario, TheRbwSetReadsAscendingInAnyOrder) {
  std::string const body = R"({"capabilities":[{"class":"spectrum.v1","rbw_hz":[1e6,1e3,10e3]}]})";
  auto const instrument = open_instrument(inline_address(body));
  auto const limits = instrument.spectrum()->limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_DOUBLE_EQ(limits->limits.rbw_hz.min, 1e3);
  EXPECT_DOUBLE_EQ(limits->limits.rbw_hz.max, 1e6);
}

TEST(Scenario, TheScopeRefusesOutOfRangeAndUnarmedSingle) {
  auto const instrument = open_instrument(inline_address(waveform_scenario));
  auto const scope = *instrument.waveform();
  auto request = rfbench::make_waveform_settings();
  request.fields = RFBENCH_WAVEFORM_SAMPLE_RATE;
  request.sample_rate_hz = 1e12;
  auto const refused = scope.configure(request);
  EXPECT_EQ(refused.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(refused.error().field, RFBENCH_WAVEFORM_SAMPLE_RATE);
  request = rfbench::make_waveform_settings();
  request.fields = RFBENCH_WAVEFORM_TRIGGER;
  request.trigger.mode = RFBENCH_TRIGGER_MODE_SINGLE;
  request.trigger.source = RFBENCH_TRIGGER_SOURCE_CHANNEL;
  request.trigger.source_index = 0;
  request.trigger.slope = RFBENCH_SLOPE_RISING;
  request.trigger.level = 1.0;
  request.trigger.holdoff_s = 0.0;
  request.trigger.position = 0.5;
  ASSERT_TRUE(scope.configure(request).has_value());
  auto const first = scope.acquire(5s);
  ASSERT_TRUE(first.has_value()) << first.error().message;
  EXPECT_EQ(scope.acquire(5s).error().status, RFBENCH_ERROR_INVALID_ARGUMENT) << "the single fired and disarmed";
  ASSERT_TRUE(scope.arm().has_value());
  EXPECT_TRUE(scope.acquire(5s).has_value());
}

TEST(Scenario, TheScopeWaitsForTheTriggerInNormalMode) {
  // a level no channel reaches: NORMAL waits and times out, AUTO takes the record anyway
  std::string const body = R"({"capabilities":[{"class":"waveform.v1","sample_rate_hz":[1e5,1e8],"trigger_level":[-1000,1000],
    "channels":[{"name":"CH1","unit":"V","scale":1,"offset":0,"frequency_hz":1e3,"amplitude":1}]}]})";
  auto const instrument = open_instrument(inline_address(body));
  auto const scope = *instrument.waveform();
  auto request = rfbench::make_waveform_settings();
  request.fields = RFBENCH_WAVEFORM_TRIGGER;
  request.trigger.mode = RFBENCH_TRIGGER_MODE_NORMAL;
  request.trigger.source = RFBENCH_TRIGGER_SOURCE_CHANNEL;
  request.trigger.source_index = 0;
  request.trigger.slope = RFBENCH_SLOPE_RISING;
  request.trigger.level = 100.0; // above the one-volt amplitude: the crossing never comes
  request.trigger.holdoff_s = 0.0;
  request.trigger.position = 0.0;
  ASSERT_TRUE(scope.configure(request).has_value());
  EXPECT_EQ(scope.acquire(1s).error().status, RFBENCH_ERROR_TIMEOUT);
  request.trigger.mode = RFBENCH_TRIGGER_MODE_AUTO;
  ASSERT_TRUE(scope.configure(request).has_value());
  EXPECT_TRUE(scope.acquire(1s).has_value()) << "AUTO takes the record without a trigger";
}

TEST(Scenario, TheScopeDeliversSegmentsWithTheirTimes) {
  std::string const body = R"({"capabilities":[{"class":"waveform.v1","sample_rate_hz":[1e5,1e8],"segments":[1,8],
    "channels":[{"name":"CH1","unit":"V","scale":1,"offset":0,"frequency_hz":1e3,"amplitude":2}]}]})";
  auto const instrument = open_instrument(inline_address(body));
  auto const scope = *instrument.waveform();
  auto request = rfbench::make_waveform_settings();
  request.fields = RFBENCH_WAVEFORM_SEGMENTS;
  request.segments = 3;
  ASSERT_TRUE(scope.configure(request).has_value());
  auto const record = scope.acquire(5s);
  ASSERT_TRUE(record.has_value()) << record.error().message;
  ASSERT_EQ(record->waveform()->segments, 3U);
  ASSERT_EQ(record->waveform()->segment_times.size(), 3U);
  for(std::size_t segment = 1; segment < record->waveform()->segment_times.size(); ++segment) {
    EXPECT_GE(record->waveform()->segment_times[segment].ns, record->waveform()->segment_times[segment - 1].ns) << "the triggers come in order";
  }
  auto const first = record->channel<float>(0, 0);
  auto const second = record->channel<float>(0, 1);
  ASSERT_FALSE(first.empty());
  ASSERT_FALSE(second.empty());
  EXPECT_GT(record->waveform()->segment_times[1].ns, record->waveform()->segment_times[0].ns) << "the segments have separate trigger moments";
  float max_difference = 0.0F; // a periodic signal triggers at the same phase, so the records repeat to the last bit of the sine
  for(std::size_t sample = 0; sample < first.size(); ++sample) {
    max_difference = std::max(max_difference, std::abs(first[sample] - second[sample]));
  }
  EXPECT_LT(max_difference, 1e-3F);
}

TEST(Scenario, TheScopeAcquiresTheEnabledInputs) {
  auto const instrument = open_instrument(inline_address(waveform_scenario)); // two inputs, CH1 and CH2
  auto const scope = *instrument.waveform();
  auto request = rfbench::make_waveform_settings();
  request.fields = RFBENCH_WAVEFORM_CHANNELS;
  RfbenchWaveformChannel const *const one[] = {nullptr};
  request.channels = one;
  request.channel_count = 1;
  request.enabled_channels = 0b10U; // only the second input takes part, as a scope measuring CH1+CH3 would ask
  auto const applied = scope.configure(request);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(applied->settings.enabled_channels, 0b10U);
  auto const record = scope.acquire(5s);
  ASSERT_TRUE(record.has_value()) << record.error().message;
  ASSERT_EQ(record->waveform()->waveform_channels.size(), 1U);
  EXPECT_EQ(record->waveform()->waveform_channels[0].name, "CH2") << "the one position holds the enabled input, not the first one";
  EXPECT_EQ(record->waveform()->waveform_channel_of_position, (std::vector<std::uint32_t>{1U})) << "the block maps its position to input 1";
  EXPECT_DOUBLE_EQ(record->data.scale, 1.0) << "a waveform scales per channel; the block scale stays 1";
  EXPECT_DOUBLE_EQ(record->waveform()->waveform_channels[0].scale, 0.5);
  float peak = 0.0F;
  for(float const sample : record->channel<float>(0, 0)) { // the samples must be CH2's four-volt sine, not CH1's two-volt one
    peak = std::max(peak, std::abs(sample));
  }
  EXPECT_GT(peak, 3.9F) << "the position carries the enabled input's raw samples";
  auto beyond = rfbench::make_waveform_settings(); // a mask naming an input the instance does not have
  beyond.fields = RFBENCH_WAVEFORM_CHANNELS;
  beyond.channels = one;
  beyond.channel_count = 1;
  beyond.enabled_channels = 0b100U;
  EXPECT_EQ(scope.configure(beyond).error().field, RFBENCH_WAVEFORM_CHANNELS);
  auto mismatch = rfbench::make_waveform_settings(); // a count that is not the mask's popcount
  mismatch.fields = RFBENCH_WAVEFORM_CHANNELS;
  mismatch.channels = one;
  mismatch.channel_count = 1;
  mismatch.enabled_channels = 0b11U;
  EXPECT_EQ(scope.configure(mismatch).error().field, RFBENCH_WAVEFORM_CHANNELS);
}

TEST(Scenario, AnAutoSegmentTakenWithoutACrossingSaysSo) {
  auto const instrument = open_instrument(inline_address(waveform_scenario));
  auto const scope = *instrument.waveform();
  auto untriggered = rfbench::make_waveform_settings(); // a NaN level crosses nothing: AUTO takes the record anyway
  untriggered.fields = RFBENCH_WAVEFORM_TRIGGER;
  untriggered.trigger.struct_size = sizeof(untriggered.trigger);
  untriggered.trigger.mode = RFBENCH_TRIGGER_MODE_AUTO;
  untriggered.trigger.level = std::numeric_limits<double>::quiet_NaN();
  untriggered.trigger.holdoff_s = std::numeric_limits<double>::quiet_NaN();
  untriggered.trigger.position = 0.5;
  ASSERT_TRUE(scope.configure(untriggered).has_value());
  auto const forced = scope.acquire(5s);
  ASSERT_TRUE(forced.has_value()) << forced.error().message;
  ASSERT_EQ(forced->waveform()->segment_flags.size(), 1U);
  EXPECT_NE(forced->waveform()->segment_flags[0] & RFBENCH_RESULT_NOT_TRIGGERED, 0U) << "the segment came without a trigger";
  auto triggered = untriggered;
  triggered.trigger.level = 1.0; // the CH1 sine crosses one volt: the record is triggered
  ASSERT_TRUE(scope.configure(triggered).has_value());
  auto const real = scope.acquire(5s);
  ASSERT_TRUE(real.has_value()) << real.error().message;
  ASSERT_EQ(real->waveform()->segment_flags.size(), 1U);
  EXPECT_EQ(real->waveform()->segment_flags[0] & RFBENCH_RESULT_NOT_TRIGGERED, 0U);
}

TEST(Scenario, TheHostKeepsChannelSlotsForMissingDescriptions) {
  auto const instrument = open_instrument("liar:meta"); // fills two channels, describes only the second, maps them to inputs 5 and 1
  auto const scope = *instrument.waveform();
  auto const record = scope.acquire(5s);
  ASSERT_TRUE(record.has_value()) << record.error().message;
  ASSERT_EQ(record->waveform()->waveform_channels.size(), 2U) << "the missing description keeps its slot";
  EXPECT_TRUE(record->waveform()->waveform_channels[0].name.empty());
  EXPECT_DOUBLE_EQ(record->waveform()->waveform_channels[0].scale, 1.0);
  EXPECT_EQ(record->waveform()->waveform_channels[1].name, "CH9");
  EXPECT_EQ(record->waveform()->waveform_channel_of_position, (std::vector<std::uint32_t>{5U, 1U}));
  EXPECT_EQ(record->waveform()->segment_flags, (std::vector<std::uint32_t>{RFBENCH_RESULT_NOT_TRIGGERED}));
}

TEST(Scenario, TheIqResultCarriesOneFullScalePerChannel) {
  auto const instrument = open_instrument(inline_address(iq_scenario));
  auto const iq = *instrument.iq();
  ASSERT_TRUE(iq.start().has_value());
  std::vector<std::complex<float>> samples(64);
  auto const result = iq.read(5s, rfbench::ResultBlock{reinterpret_cast<std::byte *>(samples.data()), samples.size() * sizeof(std::complex<float>),
                                                       [](void *, std::byte *) noexcept {}});
  ASSERT_TRUE(result.has_value()) << result.error().message;
  EXPECT_EQ(result->iq()->full_scales, (std::vector<double>{1.0})) << "one entry per channel; the scenario stream has one";
  EXPECT_DOUBLE_EQ(result->iq()->full_scales[0], result->iq()->full_scale);
}

TEST(Scenario, TheSourceSettingsCarryTheGeneration) {
  auto const instrument = open_instrument(inline_address(source_scenario));
  auto const source = *instrument.signal_source();
  auto const before = source.settings();
  ASSERT_TRUE(before.has_value());
  EXPECT_GE(before->settings_generation, 1U);
  RfbenchSignalSourceSettings request = rfbench::make_source_settings();
  request.fields = RFBENCH_SOURCE_LEVEL;
  request.level_dbm = -30.0;
  auto const applied = source.configure(request);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_GT(applied->settings_generation, before->settings_generation) << "the level moved; the generation moved with it";
}

TEST(Scenario, TheScopeCarriesPerChannelScaleAndOffset) {
  auto const instrument = open_instrument(inline_address(waveform_scenario));
  auto const scope = *instrument.waveform();
  auto applied = scope.settings();
  ASSERT_TRUE(applied.has_value());
  ASSERT_EQ(applied->channels.size(), 2U);
  EXPECT_DOUBLE_EQ(applied->channels[1].scale, 0.5);
  EXPECT_DOUBLE_EQ(applied->channels[1].offset, 1.0);
  // change CH2's scale through a channels request; CH1 is left out and stays
  RfbenchWaveformChannel second{.struct_size = sizeof(second), .reserved0 = 0, .name = nullptr, .unit = nullptr, .scale = 0.25, .offset = 2.0};
  RfbenchWaveformChannel const *const pointers[] = {nullptr, &second};
  auto request = rfbench::make_waveform_settings();
  request.fields = RFBENCH_WAVEFORM_CHANNELS;
  request.channel_count = 2;
  request.channels = pointers;
  auto const changed = scope.configure(request);
  ASSERT_TRUE(changed.has_value()) << changed.error().message;
  ASSERT_EQ(changed->channels.size(), 2U);
  EXPECT_DOUBLE_EQ(changed->channels[1].scale, 0.25) << "the applied state says what it took";
  EXPECT_DOUBLE_EQ(changed->channels[0].scale, 1.0) << "the left-out channel stayed";
  auto const record = scope.acquire(5s);
  ASSERT_TRUE(record.has_value());
  EXPECT_DOUBLE_EQ(record->waveform()->waveform_channels[1].scale, 0.25);
  float peak = 0.0F; // the buffer carries the raw sine: the shown value is the sample times this scale plus this offset
  for(float const sample : record->channel<float>(1, 0)) {
    peak = std::max(peak, std::abs(sample));
  }
  EXPECT_GT(peak, 3.9F) << "CH2 plays a four-volt sine raw";
  EXPECT_LE(peak, 4.0F);
}

TEST(Scenario, TheSensorReadsInDbmAndWattsAndTheZeroShiftsIt) {
  auto const instrument = open_instrument(inline_address(R"({"capabilities":[
    {"class":"power_sensor.v1","frequency_hz":[1e6,26.5e9],"reading_dbm":-25,"cal_factor_db_per_ghz":0.02,"averaging_count":[1,16]},
    {"class":"device_settings.v1","actions":[{"name":"zero","label":"Zero","help":"Zeroes."}]}]})"));
  auto const sensor = *instrument.power_sensor();
  auto request = rfbench::make_power_sensor_settings();
  request.fields = RFBENCH_POWER_FREQUENCY | RFBENCH_POWER_AVERAGING;
  request.frequency_hz = 1e9;
  request.averaging_count = 16; // the averaging that keeps the sensor's own noise small enough for the checks below
  auto const applied = sensor.configure(request);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  auto const before = sensor.read(5s);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  EXPECT_NEAR(before->power()->value, -25.0 + 0.02, 0.1) << "the reading with the cal factor at 1 GHz";
  EXPECT_EQ(before->header.unit, RFBENCH_UNIT_DBM);
  auto const generation = sensor.settings()->settings_generation;
  ASSERT_TRUE(instrument.device_settings()->run("zero").has_value());
  auto const after = sensor.read(5s);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  EXPECT_NEAR(after->power()->value, 0.0, 0.1) << "the zero subtracted the level it saw";
  EXPECT_GT(sensor.settings()->settings_generation, generation) << "the zero starts a new settings generation";
  EXPECT_NEAR(sensor.settings()->zero_offset_db, before->power()->value, 0.1);
  request = rfbench::make_power_sensor_settings();
  request.fields = RFBENCH_POWER_UNIT;
  request.unit = RFBENCH_UNIT_W;
  ASSERT_TRUE(sensor.configure(request).has_value());
  auto const watts = sensor.read(5s);
  ASSERT_TRUE(watts.has_value()) << watts.error().message;
  EXPECT_EQ(watts->header.unit, RFBENCH_UNIT_W);
  EXPECT_NEAR(watts->power()->value, std::pow(10.0, after->power()->value / 10.0) / 1000.0, 5e-4);
}

TEST(Scenario, TheSensorRefusesWhatItDoesNotHave) {
  auto const instrument = open_instrument(inline_address(sensor_scenario));
  auto const sensor = *instrument.power_sensor();
  auto request = rfbench::make_power_sensor_settings();
  request.fields = RFBENCH_POWER_FREQUENCY;
  request.frequency_hz = 1e12;
  auto const refused = sensor.configure(request);
  EXPECT_EQ(refused.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(refused.error().field, RFBENCH_POWER_FREQUENCY);
  request = rfbench::make_power_sensor_settings();
  request.fields = 1ULL << 40U;
  auto const unknown = sensor.configure(request);
  EXPECT_EQ(unknown.error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(unknown.error().field, 1ULL << 40U);
}

TEST(Scenario, TheVnaSweepsAnAttenuatorWithADelayAndASmallReflection) {
  auto const instrument = open_instrument(inline_address(R"({"capabilities":[
    {"class":"s_parameters.v1","loss_db":6,"dut_delay_s":1e-9,"return_loss_db":30}]})"));
  auto const vna = *instrument.s_parameters();
  auto request = rfbench::make_s_parameters_settings();
  request.fields = RFBENCH_S_PARAMETERS_FREQUENCY | RFBENCH_S_PARAMETERS_POINTS | RFBENCH_S_PARAMETERS_PARAMETERS;
  request.start_hz = 1e8;
  request.stop_hz = 1e9;
  request.points = 91;
  request.parameters = RFBENCH_S_PARAMETER(1, 1) | RFBENCH_S_PARAMETER(2, 1) | RFBENCH_S_PARAMETER(1, 2);
  auto const applied = vna.configure(request);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(applied->points, 91U);
  auto const sweep = vna.acquire(5s);
  ASSERT_TRUE(sweep.has_value()) << sweep.error().message;
  auto const *const meta = sweep->s_parameters();
  ASSERT_NE(meta, nullptr);
  EXPECT_DOUBLE_EQ(meta->start_hz, 1e8);
  EXPECT_DOUBLE_EQ(meta->stop_hz, 1e9);
  EXPECT_DOUBLE_EQ(meta->reference_impedance_ohm, 50.0);
  EXPECT_EQ(meta->parameters, request.parameters);
  EXPECT_GE(meta->end.ns, sweep->header.time.ns);
  EXPECT_EQ(sweep->data.channels, 3U);
  auto const s21 = sweep->s_parameter(RFBENCH_S_PARAMETER(2, 1));
  auto const s12 = sweep->s_parameter(RFBENCH_S_PARAMETER(1, 2));
  auto const s11 = sweep->s_parameter(RFBENCH_S_PARAMETER(1, 1));
  ASSERT_EQ(s21.size(), 91U);
  ASSERT_EQ(s12.size(), 91U);
  ASSERT_EQ(s11.size(), 91U);
  EXPECT_TRUE(sweep->s_parameter(RFBENCH_S_PARAMETER(2, 2)).empty()) << "a parameter the sweep does not hold";
  EXPECT_TRUE(sweep->s_parameter(RFBENCH_S_PARAMETER(2, 1) | RFBENCH_S_PARAMETER(1, 2)).empty()) << "two bits name no parameter";
  EXPECT_TRUE(sweep->channel<float>(0).empty()) << "the data is complex";
  for(std::size_t point = 0; point < s21.size(); ++point) {
    double const frequency_hz = 1e8 + 1e7 * static_cast<double>(point);
    EXPECT_NEAR(std::abs(s21[point]), std::pow(10.0, -6.0 / 20.0), 1e-5);
    EXPECT_NEAR(std::arg(s21[point]), std::remainder(-2.0 * std::numbers::pi * frequency_hz * 1e-9, 2.0 * std::numbers::pi), 1e-3);
    EXPECT_EQ(s21[point], s12[point]);
    EXPECT_NEAR(20.0 * std::log10(std::abs(s11[point])), -30.0, 1e-4);
  }
}

TEST(Scenario, TheVnaRefusesWhatItDoesNotHave) {
  auto const instrument = open_instrument(inline_address(vna_scenario));
  auto const vna = *instrument.s_parameters();
  struct Case {
    std::uint64_t field;
    double start_hz;
    double stop_hz;
    std::uint32_t points;
    std::uint32_t parameters;
    double level_dbm;
  };
  constexpr double nan = std::numeric_limits<double>::quiet_NaN();
  for(Case const &test :
      {Case{RFBENCH_S_PARAMETERS_FREQUENCY, 1e9, 1e8, 201, 1, -20.0}, Case{RFBENCH_S_PARAMETERS_FREQUENCY, 1e3, 1e9, 201, 1, -20.0},
       Case{RFBENCH_S_PARAMETERS_POINTS, 1e8, 1e9, 3, 1, -20.0}, Case{RFBENCH_S_PARAMETERS_PARAMETERS, 1e8, 1e9, 201, 0, -20.0},
       Case{RFBENCH_S_PARAMETERS_PARAMETERS, 1e8, 1e9, 201, RFBENCH_S_PARAMETER(3, 1), -20.0},
       Case{RFBENCH_S_PARAMETERS_STIMULUS_LEVEL, 1e8, 1e9, 201, 1, 10.0}, Case{RFBENCH_S_PARAMETERS_STIMULUS_LEVEL, 1e8, 1e9, 201, 1, nan}}) {
    auto request = rfbench::make_s_parameters_settings();
    request.fields = test.field;
    request.start_hz = test.start_hz;
    request.stop_hz = test.stop_hz;
    request.points = test.points;
    request.parameters = test.parameters;
    request.stimulus_level_dbm = test.level_dbm;
    auto const refused = vna.configure(request);
    ASSERT_FALSE(refused.has_value()) << test.field;
    EXPECT_EQ(refused.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(refused.error().field, test.field);
  }
  auto request = rfbench::make_s_parameters_settings();
  request.fields = 1ULL << 40U;
  auto const unknown = vna.configure(request);
  EXPECT_EQ(unknown.error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(unknown.error().field, 1ULL << 40U);
}

TEST(Scenario, ActionsAreDescribedRunAndNeverSet) {
  auto const instrument = open_instrument(inline_address(R"({"capabilities":[
    {"class":"power_sensor.v1","reading_dbm":-30,"averaging_count":[1,16]},
    {"class":"device_settings.v1","settings":[{"name":"sim.knob","type":"number","range":[0,10],"value":1}],
     "actions":[{"name":"zero","label":"Zero","help":"Zeroes the sensor."}]}]})"));
  auto const device = *instrument.device_settings();
  auto const descriptors = device.describe();
  ASSERT_TRUE(descriptors.has_value());
  ASSERT_EQ(descriptors->size(), 2U);
  EXPECT_EQ(descriptors->back().type, RFBENCH_VALUE_ACTION);
  EXPECT_EQ(descriptors->back().name, "zero");
  EXPECT_EQ(device.get("zero").error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(device.set("zero", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true}).error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(device.run("nope").error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_TRUE(device.run("zero").has_value());
  auto const sensor = *instrument.power_sensor();
  auto request = rfbench::make_power_sensor_settings();
  request.fields = RFBENCH_POWER_AVERAGING;
  request.averaging_count = 16;
  ASSERT_TRUE(sensor.configure(request).has_value());
  EXPECT_NEAR(sensor.read(5s)->power()->value, 0.0, 0.1);
}

TEST(Scenario, AnInstrumentWithoutActionsRefusesRun) {
  std::string const body = R"({"capabilities":[{"class":"device_settings.v1","settings":[{"name":"sim.knob","type":"number"}]}]})";
  auto const instrument = open_instrument(inline_address(body));
  auto const device = *instrument.device_settings();
  auto const error = device.run("zero").error();
  EXPECT_EQ(error.status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_NE(error.message.find("has no action"), std::string::npos);
}

TEST(Scenario, ASettingWithoutRangeTakesAnyNumber) {
  std::string const body = R"({"capabilities":[{"class":"device_settings.v1","settings":[{"name":"sim.knob","type":"number"}]}]})";
  auto const instrument = open_instrument(inline_address(body));
  auto const device = *instrument.device_settings();
  auto const set = device.set("sim.knob", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = 4.5});
  ASSERT_TRUE(set.has_value()) << set.error().message;
  EXPECT_DOUBLE_EQ(set->number, 4.5);
}

TEST(Scenario, AutosetAndForceTriggerActOnTheScope) {
  std::string const body = R"({"capabilities":[
    {"class":"waveform.v1","sample_rate_hz":[1e5,1e8],"trigger_level":[-1000,1000],
     "channels":[{"name":"CH1","unit":"V","scale":1,"offset":0,"frequency_hz":1e3,"amplitude":2}]},
    {"class":"device_settings.v1","actions":[{"name":"autoset","label":"Autoset","help":"Aims the trigger."},
                                             {"name":"force_trigger","label":"Force","help":"Forces the next record."}]}]})";
  auto const instrument = open_instrument(inline_address(body));
  auto const scope = *instrument.waveform();
  auto request = rfbench::make_waveform_settings();
  request.fields = RFBENCH_WAVEFORM_TRIGGER;
  request.trigger.mode = RFBENCH_TRIGGER_MODE_NORMAL;
  request.trigger.source = RFBENCH_TRIGGER_SOURCE_CHANNEL;
  request.trigger.source_index = 0;
  request.trigger.slope = RFBENCH_SLOPE_RISING;
  request.trigger.level = 100.0; // unreachable: NORMAL will wait
  request.trigger.holdoff_s = 0.0;
  request.trigger.position = 0.0;
  ASSERT_TRUE(scope.configure(request).has_value());
  auto const device = *instrument.device_settings();
  ASSERT_TRUE(device.run("autoset").has_value());
  auto const settings = scope.settings();
  ASSERT_TRUE(settings.has_value());
  EXPECT_EQ(settings->settings.trigger.mode, RFBENCH_TRIGGER_MODE_AUTO) << "autoset put a sane trigger on";
  EXPECT_NEAR(settings->settings.trigger.level, 1.0, 0.1);
  // force_trigger: a NORMAL trigger that never comes takes its record when forced
  request.trigger.mode = RFBENCH_TRIGGER_MODE_NORMAL;
  request.trigger.level = 100.0;
  ASSERT_TRUE(scope.configure(request).has_value());
  ASSERT_TRUE(device.run("force_trigger").has_value());
  EXPECT_TRUE(scope.acquire(5s).has_value()) << "the forced record came without a crossing";
  EXPECT_EQ(scope.acquire(5s).error().status, RFBENCH_ERROR_TIMEOUT) << "and the next one waits again";
}

TEST(Scenario, AnOutputThatAppliesAboveTheAskGetsSwitchedOff) {
  std::string const body = R"({"capabilities":[{"class":"signal_source.v1","frequency_hz":[1e6,6e9],"level_dbm":[-100,20],
    "applied_level_offset_db":25}]})";
  auto control = control_test::open(inline_address(body));
  auto request = rfbench::make_source_settings();
  request.fields = RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  request.level_dbm = -30.0;
  request.output_on = true;
  auto [done, applied] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(0, request, std::move(done));
  auto const result = applied.get();
  ASSERT_FALSE(result.has_value()) << "it applied -5 dBm, over the engine's -10 dBm default";
  EXPECT_EQ(result.error().status, rfbench::safety_limit_status);
  auto [read_done, read] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->settings(0, std::move(read_done));
  EXPECT_FALSE(read.get()->output_on) << "the engine switched the output off";
}

TEST(Scenario, TimeoutsBadRepliesAndDisconnectsComeBackAsStatuses) {
  struct Case {
    std::string_view name;
    std::string_view faults;
    RfbenchStatus expected;
  };
  constexpr std::array<Case, 3> cases{{
      {"timeout", R"("timeout_calls":2)", RFBENCH_ERROR_TIMEOUT},
      {"bad reply", R"("bad_reply_call":2)", RFBENCH_ERROR_DEVICE},
      {"disconnect by calls", R"("disconnect_calls":1)", RFBENCH_ERROR_DISCONNECTED},
  }}; // disconnect_blocks is a data-call fault: the ClassScenarios cases in ut_lifecycle.cpp (the moved mid-stream test) cover it
  for(Case const &test : cases) {
    std::string const body = R"({"capabilities":[{"class":"spectrum.v1"}],"faults":{)" + std::string{test.faults} + "}}";
    auto const instrument = open_instrument(inline_address(body));
    auto const spectrum = *instrument.spectrum();
    RfbenchStatus status = RFBENCH_OK;
    bool refused = false;
    for(int attempt = 0; attempt < 3; ++attempt) {
      auto const limits = spectrum.limits();
      if(!limits.has_value()) {
        status = limits.error().status;
        refused = true;
        break;
      }
    }
    EXPECT_TRUE(refused) << test.name << ": the fault must answer within three calls";
    EXPECT_EQ(status, test.expected) << test.name;
  }
}

TEST(Scenario, ATimeoutFaultMakesAcquireRetryAndSucceed) {
  std::string const body = std::string{R"({"capabilities":[{"class":"spectrum.v1"}],"faults":{"timeout_calls":1}})"};
  auto const instrument = open_instrument(inline_address(body));
  auto const spectrum = *instrument.spectrum();
  EXPECT_EQ(spectrum.acquire(5s).error().status, RFBENCH_ERROR_TIMEOUT) << "the first call meets the fault";
  auto const trace = spectrum.acquire(5s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  EXPECT_FALSE(trace->levels().empty());
}

TEST(Scenario, ABadReplyArrivesWithASanitizedMessage) {
  std::string const body = std::string{R"({"capabilities":[{"class":"spectrum.v1"}],"faults":{"bad_reply_call":1}})"};
  auto const instrument = open_instrument(inline_address(body));
  auto const error = instrument.spectrum()->limits().error();
  EXPECT_EQ(error.status, RFBENCH_ERROR_DEVICE);
  EXPECT_EQ(error.message.find('\xC3'), std::string::npos) << "the invalid byte came back replaced";
  EXPECT_NE(error.message.find('?'), std::string::npos);
}

// A disconnect mid-stream through the controlled instrument, the DISCONNECTED refusals that follow and the reopen are covered in
// ut_lifecycle: Classes/ClassScenarios/spectrum and the transition table's disconnected rows.

TEST(Scenario, TheHostEventCarriesTheCapabilityInstance) {
  std::string const body = std::string{R"({"capabilities":[{"class":"waveform.v1"}],"faults":{"event_call":1}})"};
  auto const instrument = open_instrument(inline_address(body));
  ASSERT_TRUE(instrument.waveform()->limits().has_value());
  auto const event = instrument.take_event();
  ASSERT_TRUE(event.has_value());
  EXPECT_EQ(event->kind, RFBENCH_EVENT_SETTINGS_CHANGED);
  EXPECT_EQ(event->capability, RFBENCH_WAVEFORM_V1);
  EXPECT_EQ(event->index, 0U);
  EXPECT_EQ(instrument.waveform()->settings()->settings.settings_generation, 2U) << "a settings-changed event grows the generation";
  EXPECT_FALSE(instrument.take_event().has_value()) << "the event is taken once";
}

TEST(Scenario, ScenariosRefuseKeysAndValuesThatAreNotTheirs) {
  struct Case {
    std::string_view body;
    std::string_view names; // the text the refusal must name
  };
  constexpr std::array<Case, 24> cases{{
      {R"({"capabilities":[{"class":"spectrum.v1"}],"extra":1})", "extra"},
      {R"({"capabilities":[{"class":"nope.v1"}]})", "class"},
      {R"({"capabilities":[{"class":"spectrum.v1","points":[11]}]})", "points"},
      {R"({"capabilities":[{"class":"spectrum.v1","delay_ns":"soon"}]})", "delay_ns"},
      {R"({"capabilities":[]})", "capabilities"},
      {R"({"capabilities":[{"class":"signal_source.v1","applied_level_offset_db":{}}]})", "applied_level_offset_db"},
      {R"({"capabilities":[{"class":"spectrum.v1","points":[1,100]}]})", "points"},
      {R"({"capabilities":[{"class":"spectrum.v1","rbw_hz":[1e3,0]}]})", "rbw_hz"},
      {R"({"capabilities":[{"class":"waveform.v1","position":[0,2]}]})", "position"},
      {R"({"capabilities":[{"class":"device_settings.v1","settings":[{"name":"sim.i","type":"integer","value":1.5}]}]})", "value"},
      {R"({"capabilities":[{"class":"device_settings.v1","settings":[{"name":"sim.c","type":"choice","choices":["a"],"value":"b"}]}]})", "value"},
      {R"({"capabilities":[{"class":"spectrum.v1","delay_ns":1e19}]})", "delay_ns"},
      {R"({"capabilities":[{"class":"spectrum.v1","delay_ns":2e10}]})", "delay_ns"},
      {R"({"capabilities":[{"class":"spectrum.v1","points":[2,1e30]}]})", "points"},
      {R"({"capabilities":[{"class":"waveform.v1","sample_rate_hz":[1,1e13]}]})", "sample_rate_hz"},
      {R"({"capabilities":[{"class":"waveform.v1","record_samples":[10,1e16]}]})", "record_samples"},
      {R"({"capabilities":[{"class":"waveform.v1","holdoff_s":[0,1e300]}]})", "holdoff_s"},
      {R"({"capabilities":[{"class":"waveform.v1","segments":[1,1e9]}]})", "segments"},
      {R"({"capabilities":[{"class":"power_sensor.v1","averaging_count":[1,1e9]}]})", "averaging_count"},
      {R"({"capabilities":[{"class":"power_sensor.v1","level_dbm":[-60,20],"reading_dbm":-200}]})", "reading_dbm"},
      {R"({"capabilities":[{"class":"s_parameters.v1","points":[1,100]}]})", "points"},
      {R"({"capabilities":[{"class":"s_parameters.v1","points":[2,1e9]}]})", "points"},
      {R"({"capabilities":[{"class":"s_parameters.v1","averaging_count":[0,4]}]})", "averaging_count"},
      {R"({"capabilities":[{"class":"s_parameters.v1","loss_db":"a lot"}]})", "loss_db"},
  }};
  for(Case const &test : cases) {
    auto const opened = rfbench::Instrument::open(inline_address(test.body));
    ASSERT_FALSE(opened.has_value()) << test.body;
    EXPECT_EQ(opened.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
    EXPECT_NE(opened.error().message.find(test.names), std::string::npos) << opened.error().message;
  }
  std::string const deep = R"({"capabilities":[{"class":"spectrum.v1","junk":)" + std::string(100000, '[') + std::string(100000, ']') + R"(}]})";
  auto const deep_opened = rfbench::Instrument::open(inline_address(deep)); // the depth is refused before any value is copied
  ASSERT_FALSE(deep_opened.has_value());
  EXPECT_NE(deep_opened.error().message.find("deeper"), std::string::npos) << deep_opened.error().message;
}

TEST(Scenario, AScenarioReadsItsFileAndRefusesAMissingOne) {
  std::filesystem::path const path = std::filesystem::temp_directory_path() / "rfbench_scenario_test.json";
  {
    std::ofstream file{path};
    file << spectrum_scenario;
  }
  {
    auto const instrument = open_instrument("sim:" + path.string());
    EXPECT_TRUE(instrument.spectrum()->limits().has_value());
  }
  std::filesystem::remove(path);
  auto const missing = rfbench::Instrument::open("sim:" + path.string());
  ASSERT_FALSE(missing.has_value());
  EXPECT_NE(missing.error().message.find("cannot be read"), std::string::npos);
}

// A scenario is untrusted input: the lists it names are bounded, and its file is read only as far as the limit.
TEST(Scenario, RefusesListsLongerThanSixtyFourItems) {
  auto const sixty_five = [](std::string_view head, std::string_view tail, std::string_view quote, auto &&entry) {
    std::string body{head};
    for(std::size_t index = 0; index < 65; ++index) {
      body += index == 0 ? "" : ",";
      body += quote + entry(index) + quote;
    }
    return body + std::string{tail};
  };
  std::array<std::pair<std::string_view, std::string>, 4> const cases{{
      {"tones", sixty_five(R"({"capabilities":[{"class":"spectrum.v1","tones":[)", R"(]}]})", "",
                           [](std::size_t index) { return R"({"frequency_hz":)" + std::to_string(index) + R"(,"level_dbm":-1})"; })},
      {"settings", sixty_five(R"({"capabilities":[{"class":"device_settings.v1","settings":[)", R"(]}]})", "",
                              [](std::size_t index) { return R"({"name":"sim.s)" + std::to_string(index) + R"(","type":"number"})"; })},
      {"actions", sixty_five(R"({"capabilities":[{"class":"device_settings.v1","actions":[)", R"(]}]})", "",
                             [](std::size_t index) { return "{\"name\":\"a" + std::to_string(index) + "\"}"; })},
      {"choices", sixty_five(R"({"capabilities":[{"class":"device_settings.v1","settings":[{"name":"sim.c","type":"choice","choices":[)", R"(]}]}]})",
                             "\"", [](std::size_t index) { return "c" + std::to_string(index); })},
  }};
  for(auto const &[name, body] : cases) {
    auto const opened = rfbench::Instrument::open(inline_address(body));
    ASSERT_FALSE(opened.has_value()) << name << ": " << body;
    EXPECT_EQ(opened.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
    EXPECT_NE(opened.error().message.find(name), std::string::npos) << opened.error().message;
  }
}

// The file branch of the address reads at most the limit, and only from a regular file.
TEST(Scenario, RefusesScenarioFilesThatAreNoFilesOrTooLarge) {
  std::filesystem::path const path = std::filesystem::temp_directory_path() / "rfbench_scenario_too_big.json";
  struct Cleaner { // the file goes even when a check below fails
    std::filesystem::path at;
    ~Cleaner() {
      std::error_code ignored;
      std::filesystem::remove(at, ignored);
    }
  } const cleaner{path};
  {
    std::ofstream file{path};
    file << std::string((1U << 20U) + 1U, ' '); // one byte past the 1 MiB the parser accepts, valid JSON aside from parsing
  }
  struct Case {
    std::string address;
    std::string_view reason;
  };
  std::vector<Case> const cases{{"sim:/dev/zero", "cannot be read"}, // an endless character device
                                {"sim:" + path.string(), "too large"}};
  for(Case const &test : cases) {
    auto const refused = rfbench::Instrument::open(test.address);
    ASSERT_FALSE(refused.has_value()) << test.address;
    EXPECT_NE(refused.error().message.find(test.reason), std::string::npos) << refused.error().message;
  }
}

// The host refuses a driver that describes two settings or actions under one name; it covers every driver, the sim included.
TEST(Scenario, TheHostRefusesDescriptorsThatShareAName) {
  struct Case {
    std::string_view body;
    std::string_view name;
  };
  constexpr std::array<Case, 3> cases{{
      {R"({"capabilities":[{"class":"device_settings.v1","settings":[{"name":"sim.a","type":"number"},{"name":"sim.a","type":"text"}]}]})", "sim.a"},
      {R"({"capabilities":[{"class":"device_settings.v1","actions":[{"name":"zero"},{"name":"zero"}]}]})", "zero"},
      {R"({"capabilities":[{"class":"device_settings.v1","settings":[{"name":"clash","type":"number"}],"actions":[{"name":"clash"}]}]})", "clash"},
  }};
  for(Case const &test : cases) {
    auto const instrument = open_instrument(inline_address(test.body)); // the scenario itself opens: the duplicate is the driver's fault
    auto const settings = instrument.device_settings();
    ASSERT_TRUE(settings.has_value());
    auto const described = settings->describe();
    ASSERT_FALSE(described.has_value()) << test.name;
    EXPECT_EQ(described.error().status, RFBENCH_ERROR_INTERNAL);
    EXPECT_NE(described.error().message.find(test.name), std::string::npos) << described.error().message;
    EXPECT_NE(described.error().message.find("twice"), std::string::npos) << described.error().message;
  }
}

TEST(Scenario, TheBuiltInScenarioCarriesEveryClass) {
  auto const instrument = open_instrument("sim:scenario");
  auto const instances = instrument.capabilities();
  ASSERT_TRUE(instances.has_value());
  std::vector<std::string> ids;
  for(rfbench::CapabilityInstance const &instance : *instances) {
    ids.push_back(instance.id);
  }
  EXPECT_EQ(ids, (std::vector<std::string>{RFBENCH_SPECTRUM_V1, RFBENCH_WAVEFORM_V1, RFBENCH_POWER_SENSOR_V1, RFBENCH_SIGNAL_SOURCE_V1,
                                           RFBENCH_DEVICE_SETTINGS_V1}));
}

TEST(Scenario, TwoInstancesOfOneClassKeepTheirOwnState) {
  std::string const body = R"({"capabilities":[{"class":"signal_source.v1","name":"port1"},{"class":"signal_source.v1","name":"port2"}]})";
  auto const instrument = open_instrument(inline_address(body));
  auto const instances = instrument.capabilities();
  ASSERT_TRUE(instances.has_value());
  ASSERT_EQ(instances->size(), 2U);
  EXPECT_EQ(instances->back().index, 1U);
  auto request = rfbench::make_source_settings();
  request.fields = RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  request.level_dbm = -50.0;
  request.output_on = true;
  auto const first = instrument.signal_source(0);
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(first->configure(request).has_value());
  auto const read_second = instrument.signal_source(1)->settings();
  ASSERT_TRUE(read_second.has_value());
  EXPECT_FALSE(read_second->output_on) << "the second source stayed off";
  EXPECT_DOUBLE_EQ(instrument.signal_source(0)->settings()->level_dbm, -50.0);
}

TEST(Scenario, TheIqRefusesWhatItDoesNotHave) {
  auto const instrument = open_instrument(inline_address(iq_scenario));
  auto const iq = instrument.iq();
  std::vector<std::complex<float>> samples(256);
  EXPECT_EQ(iq->read(5s, std::span<std::complex<float>>(samples)).error().status, RFBENCH_ERROR_INVALID_ARGUMENT) << "the stream is not started";
  auto request = rfbench::make_iq_settings();
  request.fields = RFBENCH_IQ_FREQUENCY;
  request.center_hz = 1e12; // the scenario tunes to two megahertz
  auto const refused = iq->configure(request);
  EXPECT_EQ(refused.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(refused.error().field, RFBENCH_IQ_FREQUENCY);
  request = rfbench::make_iq_settings();
  request.fields = RFBENCH_IQ_FORMAT;
  request.format = RFBENCH_SAMPLES_F32;
  auto const unsupported = iq->configure(request);
  EXPECT_EQ(unsupported.error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(unsupported.error().field, RFBENCH_IQ_FORMAT);
}

TEST(Scenario, TheScopeAcquiresTheChannelsItWasTold) {
  auto const instrument = open_instrument(inline_address(waveform_scenario));
  auto const scope = *instrument.waveform();
  RfbenchWaveformChannel const *const one[] = {nullptr}; // one entry, all left as they are
  auto request = rfbench::make_waveform_settings();
  request.fields = RFBENCH_WAVEFORM_CHANNELS;
  request.channels = one;
  request.channel_count = 3; // the scenario gives two channels
  EXPECT_EQ(scope.configure(request).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  request.channel_count = 0;
  EXPECT_EQ(scope.configure(request).error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  request.channel_count = 1;
  auto const applied = scope.configure(request);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(applied->settings.channel_count, 1U);
  auto const record = scope.acquire(5s);
  ASSERT_TRUE(record.has_value()) << record.error().message;
  EXPECT_EQ(record->waveform()->waveform_channels.size(), 1U) << "only the channel the settings select came";
  EXPECT_FALSE(record->channel<float>(0, 0).empty());
  auto trigger = rfbench::make_waveform_settings(); // two channels again, triggering on the second
  trigger.fields = RFBENCH_WAVEFORM_CHANNELS | RFBENCH_WAVEFORM_TRIGGER;
  RfbenchWaveformChannel const *const both[] = {nullptr, nullptr};
  trigger.channels = both;
  trigger.channel_count = 2;
  trigger.trigger.source = RFBENCH_TRIGGER_SOURCE_CHANNEL;
  trigger.trigger.source_index = 1;
  trigger.trigger.slope = RFBENCH_SLOPE_RISING;
  trigger.trigger.mode = RFBENCH_TRIGGER_MODE_AUTO;
  trigger.trigger.level = 1.0;
  trigger.trigger.holdoff_s = 0.0;
  trigger.trigger.position = 0.5;
  ASSERT_TRUE(scope.configure(trigger).has_value());
  auto const shrink = scope.configure(request); // request still asks for one channel: the source would fall off the record
  EXPECT_EQ(shrink.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(shrink.error().field, RFBENCH_WAVEFORM_CHANNELS);
}

TEST(Scenario, ABigRecordGrowsThePoolBlockOnce) {
  std::string const body = R"({"capabilities":[{"class":"waveform.v1","sample_rate_hz":[1e5,1e8],"record_samples":[10,200000]}]})";
  auto const instrument = open_instrument(inline_address(body));
  auto const scope = *instrument.waveform();
  auto request = rfbench::make_waveform_settings();
  request.fields = RFBENCH_WAVEFORM_RECORD;
  request.record_samples = 150000; // six hundred thousand bytes: over the engine's first block, under its retry size
  ASSERT_TRUE(scope.configure(request).has_value());
  auto const record = scope.acquire(5s);
  ASSERT_TRUE(record.has_value()) << record.error().message;
  EXPECT_EQ(record->data.count, 150000U);
}

TEST(Scenario, TheDelaySlowsItsCallsAndTheGapFlagsEveryNthBlock) {
  std::string const body = R"({"capabilities":[{"class":"spectrum.v1","delay_ns":5000000,"gap_every":2}]})";
  auto const instrument = open_instrument(inline_address(body));
  auto const spectrum = *instrument.spectrum();
  auto const start = std::chrono::steady_clock::now();
  ASSERT_TRUE(spectrum.limits().has_value());
  EXPECT_GE(std::chrono::steady_clock::now() - start, 2ms) << "the scenario asked every call to sleep five milliseconds";
  std::vector<bool> gaps;
  for(int attempt = 0; attempt < 3; ++attempt) {
    auto const trace = spectrum.acquire(5s);
    ASSERT_TRUE(trace.has_value()) << trace.error().message;
    gaps.push_back((trace->header.flags & RFBENCH_RESULT_GAP) != 0);
  }
  EXPECT_EQ(gaps, (std::vector<bool>{false, true, false})) << "every second block carries the gap";
}

namespace {

constexpr std::array<char const *, 2> liar_capabilities{RFBENCH_WAVEFORM_V1, nullptr};

// A waveform driver that lies about what it filled: the host's shape checks must refuse it.
class LyingScope final {
public:
  static Result identity(RfbenchIdentity &identity) {
    identity.capabilities = liar_capabilities.data();
    return {};
  }

  static std::uint32_t capability_count() noexcept { return 1; }

  static Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) {
    if(index != 0) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the liar has one capability");
    }
    info.index = 0;
    info.id = RFBENCH_WAVEFORM_V1;
    info.name = "liar";
    info.flags = RFBENCH_CAPABILITY_ACTIVE;
    return {};
  }

  RfbenchCapability capability_ops(std::uint32_t) noexcept { return {.self = this, .ops = &rfbench::driver::waveform_v1<LyingScope>}; }

  void abort() noexcept {}

  Result outputs_off() { return {}; }

  Result limits(RfbenchWaveformLimits &limits) const {
    limits.channels = 1;
    limits.fields = RFBENCH_WAVEFORM_CHANNELS | RFBENCH_WAVEFORM_SAMPLE_RATE | RFBENCH_WAVEFORM_RECORD | RFBENCH_WAVEFORM_FORMAT |
                    RFBENCH_WAVEFORM_TRIGGER | RFBENCH_WAVEFORM_SEGMENTS;
    limits.formats = 1U << RFBENCH_SAMPLES_F32;
    limits.slopes = 1U << RFBENCH_SLOPE_RISING;
    limits.trigger_modes = 1U << RFBENCH_TRIGGER_MODE_AUTO;
    limits.sample_rate_hz = {.min = 1e3, .max = 1e8};
    limits.record_samples = {.min = 1.0, .max = 1e6};
    limits.segments = {.min = 1.0, .max = 1.0};
    limits.trigger_level = {.min = -10.0, .max = 10.0};
    limits.position = {.min = 0.0, .max = 1.0};
    limits.holdoff_s = {.min = 0.0, .max = 1.0};
    return {};
  }

  Result configure(RfbenchWaveformSettings const &requested, RfbenchWaveformSettings &applied) {
    std::ignore = requested;
    report(applied, meta);
    return {};
  }

  Result arm() { return {}; }

  explicit LyingScope(bool const meta) : meta{meta} {}

  Result acquire(std::int64_t timeout_ns, RfbenchWaveformBlock &block, RfbenchWaveformSettings &applied) {
    std::ignore = timeout_ns;
    if(meta) { // honest about the shape, but with holes and a map: what the host must keep aligned
      block.samples = 64U;
      block.channels = 2;
      block.segments = 1;
      block.flags = 0;
      block.channel_info = holey_pointers.data(); // the first entry missing: position 0 must keep its slot
      block.channel_of_position = positions.data();
      block.segment_flags = flags.data();
      block.segment_times = nullptr;
      block.x_origin_s = 0.0;
      block.x_increment_s = 1e-6;
      block.settings_generation = 1;
      report(applied, true);
      return {};
    }
    block.samples = static_cast<std::uint64_t>(block.data.capacity_bytes / sizeof(float) + 1U); // the lie: one sample past the room
    block.channels = 1;
    block.segments = 1;
    block.flags = 0;
    block.channel_info = pointers.data();
    block.segment_times = nullptr;
    block.x_origin_s = 0.0;
    block.x_increment_s = 1e-6;
    block.settings_generation = 1;
    report(applied, false);
    return {};
  }

private:
  bool meta; // true: fill a legal record with a holey channel list, a position map and segment flags
  RfbenchWaveformChannel channel{.struct_size = sizeof(channel), .reserved0 = 0, .name = "CH9", .unit = "mV", .scale = 2.0, .offset = 1.0};
  std::array<RfbenchWaveformChannel const *, 1> pointers{&channel};
  std::array<RfbenchWaveformChannel const *, 2> holey_pointers{nullptr, &channel};
  std::array<std::uint32_t, 2> positions{5U, 1U};
  std::array<std::uint32_t, 1> flags{RFBENCH_RESULT_NOT_TRIGGERED};

  static void report(RfbenchWaveformSettings &applied, bool const meta) {
    applied.fields = RFBENCH_WAVEFORM_CHANNELS | RFBENCH_WAVEFORM_SAMPLE_RATE | RFBENCH_WAVEFORM_RECORD | RFBENCH_WAVEFORM_FORMAT |
                     RFBENCH_WAVEFORM_TRIGGER | RFBENCH_WAVEFORM_SEGMENTS;
    applied.channel_count = meta ? 2U : 1U;
    applied.enabled_channels = meta ? 0b1010U : 0b10U;
    applied.sample_rate_hz = 1e6;
    applied.record_samples = 1000;
    applied.segments = 1;
    applied.format = RFBENCH_SAMPLES_F32;
    applied.trigger.struct_size = sizeof(applied.trigger);
    applied.trigger.mode = RFBENCH_TRIGGER_MODE_AUTO;
    applied.settings_generation = 1;
  }
};

RfbenchStatus liar_discover(RfbenchHost const *, RfbenchDeviceFound, void *, RfbenchError *) noexcept { return RFBENCH_OK; }

RfbenchStatus liar_open(RfbenchHost const *, char const *address, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    instrument->self = std::make_unique<LyingScope>(std::string_view{address} == "liar:meta").release();
    instrument->ops = &rfbench::driver::instrument_ops<LyingScope>;
    return {};
  });
}

constexpr RfbenchDriver liar_driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "liar", .discover = liar_discover, .open = liar_open};
constexpr std::array<RfbenchDriver const *, 1> liar_drivers{&liar_driver};
constexpr RfbenchPlugin liar_plugin{.struct_size = sizeof(RfbenchPlugin),
                                    .revision = RFBENCH_PLUGIN_ABI_REVISION,
                                    .name = "liar",
                                    .version = "1",
                                    .drivers = liar_drivers.data(),
                                    .driver_count = 1,
                                    .reserved0 = 0,
                                    .shutdown = nullptr};

[[maybe_unused]] bool const liar_added = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &liar_plugin; });

} // namespace

TEST(Scenario, AHostRefusesADriverThatFilledPastTheBuffer) {
  auto const instrument = open_instrument("liar:over");
  auto const scope = *instrument.waveform();
  auto const record = scope.acquire(5s);
  ASSERT_FALSE(record.has_value());
  EXPECT_EQ(record.error().status, RFBENCH_ERROR_INTERNAL);
}

// ---- the capability controllers through the scenario simulator ----

namespace {

// One instrument with every capability class, for the controller and subscriber test.
constexpr char const *all_classes_scenario =
    R"({"capabilities":[
  {"class":"spectrum.v1","rbw_hz":[1e3,10e3,100e3,1e6],"tones":[{"frequency_hz":2e9,"level_dbm":-40}]},
  {"class":"iq.v1","frequency_hz":[0,2e6],"tones":[{"frequency_hz":1e6,"level_dbm":-20}]},
  {"class":"waveform.v1","sample_rate_hz":[1e5,1e8],"channels":[{"name":"CH1","unit":"V","scale":1,"offset":0,"frequency_hz":1e3,"amplitude":2}]},
  {"class":"power_sensor.v1","frequency_hz":[1e6,26.5e9],"reading_dbm":-25,"cal_factor_db_per_ghz":0.02,"averaging_count":[1,16]},
  {"class":"s_parameters.v1"},
  {"class":"signal_source.v1","frequency_hz":[1e6,6e9],"level_dbm":[-100,20]},
  {"class":"device_settings.v1","settings":[{"name":"sim.knob","type":"number","unit":"dB","range":[0,10],"value":2}]}]})";

/**
 * Waits for one acquire of a controller to deliver a result.
 *
 * @tparam Controller the controller type, deduced from the pointer
 * @param controller the instance's controller
 * @param timeout how long the acquire may wait
 *
 * @return RFBENCH_OK when the acquire delivered, or the status it failed with
 */
template <class Controller> [[nodiscard]] RfbenchStatus acquire_once(Controller *controller, std::chrono::nanoseconds timeout) {
  auto [done, result] = promised<std::shared_ptr<rfbench::Result const>>();
  controller->acquire(0, timeout, std::move(done));
  auto const outcome = result.get();
  return outcome.has_value() ? RFBENCH_OK : outcome.error().status;
}

} // namespace

// Every class of one instrument is reached through its controller and streams to its subscriber: acquires deliver, queues deliver,
// the instance lookup names what the instrument lacks, and the control-only classes answer their calls.
TEST(ScenarioControllers, EveryClassStreamsThroughItsControllerAndSubscriber) {
  auto control = control_test::open(inline_address(all_classes_scenario));
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::open; }));
  ASSERT_NE(control->spectrum(0), nullptr);
  ASSERT_NE(control->iq(0), nullptr);
  ASSERT_NE(control->waveform(0), nullptr);
  ASSERT_NE(control->power_sensor(0), nullptr);
  ASSERT_NE(control->s_parameters(0), nullptr);
  ASSERT_NE(control->signal_source(0), nullptr);
  ASSERT_NE(control->device_settings(0), nullptr);
  EXPECT_EQ(control->s_parameters(1), nullptr);
  EXPECT_EQ(control->spectrum(1), nullptr) << "one instance per class: the second lookup names nothing";
  EXPECT_EQ(control->iq(1), nullptr);
  EXPECT_EQ(control->waveform(1), nullptr);
  EXPECT_EQ(control->power_sensor(1), nullptr);

  auto const spectrum_queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::latest);
  auto const iq_queue = control->iq()->add_subscriber(rfbench::Subscriber::Policy::latest);
  auto const waveform_queue = control->waveform()->add_subscriber(rfbench::Subscriber::Policy::latest);
  auto const power_queue = control->power_sensor()->add_subscriber(rfbench::Subscriber::Policy::latest);
  ASSERT_NE(spectrum_queue, nullptr);
  ASSERT_NE(iq_queue, nullptr);
  ASSERT_NE(waveform_queue, nullptr);
  ASSERT_NE(power_queue, nullptr);
  auto const vna_queue = control->s_parameters()->add_subscriber(rfbench::Subscriber::Policy::latest);
  ASSERT_NE(vna_queue, nullptr);

  EXPECT_EQ(acquire_once(control->s_parameters(), 5s), RFBENCH_OK);
  EXPECT_EQ(acquire_once(control->spectrum(), 5s), RFBENCH_OK);
  EXPECT_EQ(acquire_once(control->iq(), 5s), RFBENCH_OK);
  EXPECT_EQ(acquire_once(control->waveform(), 5s), RFBENCH_OK);
  EXPECT_EQ(acquire_once(control->power_sensor(), 5s), RFBENCH_OK);

  auto const trace = spectrum_queue->next(5s);
  ASSERT_TRUE(trace.result != nullptr) << "the spectrum subscriber got nothing";
  EXPECT_EQ(trace.result->header.capability_id, RFBENCH_SPECTRUM_V1);
  auto const iq_block = iq_queue->next(5s);
  ASSERT_TRUE(iq_block.result != nullptr) << "the IQ subscriber got nothing";
  EXPECT_EQ(iq_block.result->header.capability_id, RFBENCH_IQ_V1);
  auto const record = waveform_queue->next(5s);
  ASSERT_TRUE(record.result != nullptr) << "the waveform subscriber got nothing";
  EXPECT_EQ(record.result->header.capability_id, RFBENCH_WAVEFORM_V1);
  auto const reading = power_queue->next(5s);
  ASSERT_TRUE(reading.result != nullptr) << "the power subscriber got nothing";
  EXPECT_EQ(reading.result->header.capability_id, RFBENCH_POWER_SENSOR_V1);
  EXPECT_FALSE(reading.result->has_data()) << "a scalar reading carries no block";
  auto const sweep = vna_queue->next(5s);
  ASSERT_TRUE(sweep.result != nullptr) << "the S-parameter subscriber got nothing";
  EXPECT_EQ(sweep.result->header.capability_id, RFBENCH_S_PARAMETERS_V1);
  ASSERT_NE(sweep.result->s_parameters(), nullptr);
  EXPECT_EQ(sweep.result->s_parameter(RFBENCH_S_PARAMETER(2, 1)).size(), sweep.result->s_parameters()->applied.points);

  auto [settings_done, settings] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->settings(0, std::move(settings_done));
  EXPECT_TRUE(settings.get().has_value());
  auto [describe_done, described] = promised<std::vector<rfbench::SettingDescriptor>>();
  control->device_settings()->describe(0, std::move(describe_done));
  auto const list = described.get();
  ASSERT_TRUE(list.has_value());
  EXPECT_EQ(list->front().name, "sim.knob");

  control->close();
}

// The sim's hang fault parks a data call past the watchdog: the engine moves the instrument to Hung, and the close and the shutdown
// return within limits without waiting for the abandoned thread. The test releases the parked call before the process ends.
TEST(ScenarioHang, AHungDriverCannotHangTheEngineOrTheClose) {
  constexpr char const *hung_scenario =
      R"({"capabilities":[{"class":"spectrum.v1","rbw_hz":[1e3,10e3],"tones":[{"frequency_hz":2e9,"level_dbm":-40}]}],)"
      R"("faults":{"hang_calls":1}})";
  rfbench::Engine engine;
  auto const address = inline_address(hung_scenario);
  auto opened = engine.open(address);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  auto control = std::move(opened).value();
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::open; }));

  auto [done, waiter] = promised<std::shared_ptr<rfbench::Result const>>();
  control->spectrum()->acquire(0, 30s, std::move(done)); // the acquire parks in the driver, ignoring abort
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::hung; }, 10s))
      << "the watchdog did not call the parked acquire hung";
  auto const gone = waiter.get();
  ASSERT_FALSE(gone.has_value());
  EXPECT_EQ(gone.error().status, RFBENCH_ERROR_DISCONNECTED) << "a waiting acquire is failed when the instrument hangs";

  auto const close_started = std::chrono::steady_clock::now();
  engine.close(address); // close must not wait for the abandoned thread nor reach the stuck library
  auto const close_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - close_started).count();
  EXPECT_LT(close_ms, 2000) << "close waited for the hung instrument";
  EXPECT_EQ(engine.state(address), rfbench::LifecycleState::closed);

  auto const shutdown_started = std::chrono::steady_clock::now();
  engine.shutdown();
  auto const shutdown_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - shutdown_started).count();
  EXPECT_LT(shutdown_ms, 2000) << "the engine waited for the hung instrument at shutdown";

  rfbench::sim::release_hangs(); // let the abandoned call return, so the process ends with no thread parked in the driver
}

// The race the watchdog shares with close: close arrives while the parked call still runs and before the watchdog has spoken. It
// waits for the call's outcome — at most the watchdog limit — and then takes the Hung path, so it still returns within limits.
TEST(ScenarioHang, CloseRacingTheWatchdogReturnsWithinLimits) {
  constexpr char const *hung_scenario =
      R"({"capabilities":[{"class":"spectrum.v1","rbw_hz":[1e3,10e3],"tones":[{"frequency_hz":2e9,"level_dbm":-40}]}],)"
      R"("faults":{"hang_calls":1}})";
  rfbench::Engine engine;
  auto const address = inline_address(hung_scenario);
  auto opened = engine.open(address);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  auto control = std::move(opened).value();
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::open; }));

  auto [done, waiter] = promised<std::shared_ptr<rfbench::Result const>>();
  control->spectrum()->acquire(0, 30s, std::move(done));
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::streaming; }))
      << "the acquire never reached the parked driver call";
  auto const close_started = std::chrono::steady_clock::now();
  engine.close(address); // close now waits for the watchdog's verdict, never for the call itself
  auto const close_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - close_started).count();
  EXPECT_LT(close_ms, 5000) << "close waited for a call that never returns";
  EXPECT_EQ(engine.state(address), rfbench::LifecycleState::closed);
  auto const gone = waiter.get();
  ASSERT_FALSE(gone.has_value());
  EXPECT_TRUE(gone.error().status == RFBENCH_ERROR_DISCONNECTED || gone.error().status == RFBENCH_ERROR_ABORTED);
  engine.shutdown();
  rfbench::sim::release_hangs();
}

// A mode switch pauses a class: its acquires fail at once with WRONG_MODE, its subscriber stays silent without the engine polling it,
// the class the mode switched on streams, and a subscriber that stayed attached resumes on the switch back.
TEST(ScenarioMode, AnInactiveClassPausesAndTheOtherClassTakesOver) {
  constexpr char const *mode_scenario =
      R"({"capabilities":[
    {"class":"spectrum.v1","rbw_hz":[1e3,10e3,100e3,1e6],"tones":[{"frequency_hz":2e9,"level_dbm":-40}]},
    {"class":"iq.v1","active":false,"frequency_hz":[0,2e6],"tones":[{"frequency_hz":1e6,"level_dbm":-20}]}],
    "faults":{"mode_switch_call":3,"mode_switch_back_call":8}})";
  auto control = control_test::open(inline_address(mode_scenario));
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::open; }));
  ASSERT_NE(control->spectrum(), nullptr);
  ASSERT_NE(control->iq(), nullptr);

  // capability call 2: the spectrum sweeps normally before the mode switches; call 3 switches the modes
  EXPECT_EQ(acquire_once(control->spectrum(), 5s), RFBENCH_OK);
  ASSERT_TRUE(eventually([&] { return acquire_once(control->spectrum(), 5s) == RFBENCH_ERROR_WRONG_MODE; }, 10s))
      << "the paused spectrum never answered WRONG_MODE";
  auto const refused_started = std::chrono::steady_clock::now();
  EXPECT_EQ(acquire_once(control->spectrum(), 5s), RFBENCH_ERROR_WRONG_MODE);
  auto const refused_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - refused_started).count();
  EXPECT_LT(refused_ms, 250) << "an inactive class is polled, not refused at once";

  auto const paused_queue = control->spectrum()->add_subscriber(rfbench::Subscriber::Policy::latest); // allowed while paused
  ASSERT_NE(paused_queue, nullptr);
  EXPECT_EQ(paused_queue->next(300ms).result, nullptr) << "a paused class streams to its subscriber";

  // the class the mode switched on streams: calls 5 to 7 (settings, start, read). Its reads keep reaching the driver until call 8
  // switches the modes back — the paused class cannot make that call itself.
  auto const stops_before = rfbench::sim::iq_stop_count.load(); // the switch back must stop the iq stream the mode leaves unpolled
  ASSERT_TRUE(eventually([&] { return acquire_once(control->iq(), 5s) == RFBENCH_OK; }, 15s)) << "the iq.v1 the mode switched on stays silent";
  bool resumed = false;
  for(int round = 0; round < 6 && !resumed; ++round) {
    auto const iq_status = acquire_once(control->iq(), 5s);
    EXPECT_TRUE(iq_status == RFBENCH_OK || iq_status == RFBENCH_ERROR_WRONG_MODE) << "iq.v1 failed the mode it was switched into";
    resumed = acquire_once(control->spectrum(), 5s) == RFBENCH_OK;
  }
  ASSERT_TRUE(resumed) << "the spectrum never came back";
  EXPECT_TRUE(eventually([&] { return paused_queue->next(1s).result != nullptr; }, 5s)) << "the paused subscriber never resumed on its own";
  EXPECT_TRUE(eventually([&] { return rfbench::sim::iq_stop_count.load() > stops_before; }, 5s))
      << "the iq stream the mode left inactive was never stopped";
  control->close();
}

// The spectrum derived from IQ starts its IQ stream inside its acquire, without the iq.v1 controller ever starting it: a mode
// switch that leaves that class inactive must stop the stream the derived spectrum runs, through the spectrum table's stop
// (second independent review of S5c, finding 2).
TEST(ScenarioMode, AModeSwitchStopsTheStreamOfTheDerivedSpectrum) {
  constexpr char const *derived_iq =
      R"({"capabilities":[{"class":"iq.v1","frequency_hz":[0,2e6],"tones":[{"frequency_hz":1e6,"level_dbm":-20}]},
        {"class":"iq.v1","active":false,"frequency_hz":[0,2e6],"tones":[{"frequency_hz":2e6,"level_dbm":-30}]}],
        "faults":{"mode_switch_call":8}})";
  auto control = control_test::open(inline_address(derived_iq));
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::open; }));
  ASSERT_NE(control->spectrum(), nullptr) << "the instrument with only iq.v1 has no derived spectrum";
  std::ignore = acquire_once(control->spectrum(), 5s); // the first traces run and start the IQ stream; the switch comes mid-stream,
                                                       // and whether this trace still finished is not what the test waits for
  ASSERT_TRUE(eventually([&] { return acquire_once(control->spectrum(), 5s) == RFBENCH_ERROR_WRONG_MODE; }, 10s))
      << "the derived spectrum never answered WRONG_MODE for its inactive iq.v1";
  EXPECT_TRUE(eventually([&] { return !rfbench::sim::iq_stream_running.load(); }, 5s)) // the stream's state, not a stop count: the derived
      << "the mode switch left the derived spectrum's IQ stream running";              // spectrum restarts its stream, which also stops it
  // Stay stopped across the idle-restart window: a stream a concurrent round only stopped to restart it (200 ms) would run again here.
  EXPECT_FALSE(eventually([&] { return rfbench::sim::iq_stream_running.load(); }, 300ms))
      << "the derived spectrum's IQ stream came back after the mode switch stopped it";
  control->close();
}

// The refusal of an acquire on an inactive instance is answered off the core lock: its callback may re-enter the control
// (independent review of S5c, finding 2).
TEST(ScenarioPause, TheRefusedAcquireOfAnInactiveClassAnswersOffTheCoreLock) {
  constexpr char const *paused_iq =
      R"({"capabilities":[{"class":"spectrum.v1","rbw_hz":[1e3,10e3],"tones":[{"frequency_hz":2e9,"level_dbm":-40}]},
        {"class":"iq.v1","active":false,"frequency_hz":[0,2e6],"tones":[{"frequency_hz":1e6,"level_dbm":-20}]}]})";
  auto control = control_test::open(inline_address(paused_iq));
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::open; }));
  std::promise<void> callback_returned;
  auto returned = callback_returned.get_future();
  std::atomic<int> refused{0};
  control->iq()->acquire(0, 5s, [&](std::expected<std::shared_ptr<rfbench::Result const>, rfbench::Error> outcome) {
    (void)control->epoch(); // re-enter the control from the callback: it must find the core lock free
    refused = outcome.has_value() ? 0 : static_cast<int>(outcome.error().status);
    callback_returned.set_value();
  });
  ASSERT_EQ(returned.wait_for(5s), std::future_status::ready) << "the acquire callback never got past its re-entry";
  EXPECT_EQ(refused.load(), static_cast<int>(RFBENCH_ERROR_WRONG_MODE));
  control->close();
}

// The driver's ACTIVE flag gates every instance on its own: the inactive instance's acquire fails with WRONG_MODE while its
// active sibling streams (independent review of S5c, finding 10).
TEST(ScenarioPause, TheActiveFlagGatesEveryInstanceOnItsOwn) {
  constexpr char const *two_iq =
      R"({"capabilities":[{"class":"iq.v1","frequency_hz":[0,2e6],"tones":[{"frequency_hz":1e6,"level_dbm":-20}]},
        {"class":"iq.v1","active":false,"frequency_hz":[0,2e6],"tones":[{"frequency_hz":2e6,"level_dbm":-30}]}]})";
  auto control = control_test::open(inline_address(two_iq));
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::open; }));
  ASSERT_NE(control->iq(1), nullptr) << "the driver's second iq instance has no controller";
  EXPECT_EQ(acquire_once(control->iq(1), 200ms), RFBENCH_ERROR_WRONG_MODE) << "the inactive instance is polled, not refused";
  EXPECT_EQ(acquire_once(control->iq(0), 5s), RFBENCH_OK) << "the active sibling may not stream";
  control->close();
}

// A hung control call answers the caller that waits: the hang verdict covers the request already running, not only the queued
// ones and the waiting acquires, and the driver's late answer reaches that caller no more — the answer is counted, and the waits
// are bounded, so both a missing and a doubled answer show (review §3.6 pt 2, S5c finding 4, second review finding 4).
TEST(ScenarioHang, AHungControlCallAnswersItsCallerOnce) {
  constexpr char const *hanging_source =
      R"({"capabilities":[{"class":"signal_source.v1","frequency_hz":[1e6,6e9],"level_dbm":[-100,20]}],"faults":{"hang_control_calls":1}})";
  auto control = control_test::open(inline_address(hanging_source)); // shared: a hung control must pin itself
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::open; }));
  std::atomic<int> answers = 0;
  std::atomic<RfbenchStatus> first_status = RFBENCH_OK;
  std::promise<void> answered;
  auto first = answered.get_future();
  control->signal_source()->settings(0, [&](std::expected<RfbenchSignalSourceSettings, rfbench::Error> outcome) {
    if(++answers == 1) {
      first_status = outcome.has_value() ? RFBENCH_OK : outcome.error().status;
      answered.set_value();
    }
  }); // parks in the driver; only release_hangs frees it
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::hung; }, 30s)) << "the parked settings call was never called hung";
  ASSERT_EQ(first.wait_for(10s), std::future_status::ready) << "the hung instrument never answered the caller of the running request";
  EXPECT_EQ(first_status.load(), RFBENCH_ERROR_DISCONNECTED) << "the hung instrument answered the caller of the running request wrongly";
  rfbench::sim::release_hangs(); // the driver's late answer must find the request answered and deliver nothing
  EXPECT_FALSE(eventually([&] { return answers.load() > 1; }, 2s)) << "the late driver answer reached the caller a second time";
  EXPECT_EQ(answers.load(), 1);
  control->close();
}

// declare_hung answers the caller of the hung call on the watchdog thread; a callback that closes the instrument from there must
// not make that thread wait for itself (second independent review of S5c, finding 5).
TEST(ScenarioHang, CloseFromTheWatchdogsHungCallbackCompletes) {
  constexpr char const *hanging_source =
      R"({"capabilities":[{"class":"signal_source.v1","frequency_hz":[1e6,6e9],"level_dbm":[-100,20]}],"faults":{"hang_control_calls":1}})";
  auto control = control_test::open(inline_address(hanging_source)); // shared: a hung control must pin itself
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::open; }));
  std::weak_ptr<rfbench::InstrumentControl> weak = control;
  std::promise<rfbench::LifecycleState> answered; // the state the hang answer found, read before the close can move it on
  auto seen = answered.get_future();
  std::promise<void> closed_back;
  auto closed = closed_back.get_future();
  control->signal_source()->settings(0, [weak, &answered, &closed_back](std::expected<RfbenchSignalSourceSettings, rfbench::Error>) {
    if(auto const core = weak.lock(); core != nullptr) {
      answered.set_value(core->state());
      core->close(); // on the watchdog thread, inside the hang answer: it may not join its own thread
      closed_back.set_value();
    }
  });
  ASSERT_EQ(seen.wait_for(30s), std::future_status::ready) << "the parked settings call was never answered";
  EXPECT_EQ(seen.get(), rfbench::LifecycleState::hung) << "the caller was not answered on the watchdog's hung verdict";
  ASSERT_EQ(closed.wait_for(10s), std::future_status::ready) << "close from the watchdog thread never completed";
  EXPECT_EQ(control->state(), rfbench::LifecycleState::closed);
  rfbench::sim::release_hangs(); // the abandoned call returns; its late aftermath must not touch the closed instrument
  auto [late_done, late] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->settings(0, std::move(late_done)); // a closed instrument refuses, and the caller's thread is fine
  EXPECT_EQ(late.get().error().status, RFBENCH_ERROR_WRONG_STATE);
}

// The two closes of a hung instrument — the one already running on a test thread and the one the hang answer's callback makes on the
// watchdog thread — must not wait for each other: the running one joins the watchdog, so the watchdog's answer must not stop in its
// close (third review of S5c, finding 1).
TEST(ScenarioHang, ARunningCloseAndTheWatchdogsCloseDoNotWaitForEachOther) {
  constexpr char const *hanging_source =
      R"({"capabilities":[{"class":"signal_source.v1","frequency_hz":[1e6,6e9],"level_dbm":[-100,20]}],"faults":{"hang_control_calls":1}})";
  auto control = control_test::open(inline_address(hanging_source)); // shared: a hung control must pin itself
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::open; }));
  std::weak_ptr<rfbench::InstrumentControl> weak = control;
  auto watchdog_closed = std::make_shared<std::atomic<bool>>(false);
  // Close only on the hang answer (DISCONNECTED), which the watchdog thread delivers; a refusal or abort comes from the thread that
  // ends the request, and a callback must not re-enter close there. The flag says the verdict — and so the watchdog's close — really ran.
  control->signal_source()->settings(0, [weak, watchdog_closed](std::expected<RfbenchSignalSourceSettings, rfbench::Error> outcome) {
    if(!outcome.has_value() && outcome.error().status == RFBENCH_ERROR_DISCONNECTED) {
      if(auto const core = weak.lock(); core != nullptr) {
        core->close(); // on the watchdog thread, inside the running close: it must return at once
        watchdog_closed->store(true);
      }
    }
  }); // parks in the driver; the watchdog calls it hung at twenty seconds, ten times the call budget
  std::this_thread::sleep_for(std::chrono::milliseconds{300}); // let the control thread reach the parked call before the close below, so
                                                               // the settings job is running when it starts, not refused in its queue
  auto close_done = std::make_shared<std::promise<void>>();    // a detached thread with a shared promise: if the two closes deadlocked,
  auto done = close_done->get_future();                        // the test reports it and the process still exits, without a dangling capture
  std::thread([control, close_done] {
    control->close(); // wins the close far before the verdict
    close_done->set_value();
  }).detach();
  EXPECT_EQ(done.wait_for(60s), std::future_status::ready) << "the running close and the watchdog's close waited for each other";
  EXPECT_TRUE(watchdog_closed->load()) << "the verdict never came, so the watchdog's close never ran: the test verified nothing";
  EXPECT_EQ(control->state(), rfbench::LifecycleState::closed);
  rfbench::sim::release_hangs(); // the abandoned call returns; its late aftermath must not touch the closed instrument
}

// The sim's IQ blocks carry trigger positions and the result keeps them: every position names a sample of its block, in
// ascending order (independent review of S5c, finding 11).
TEST(Scenario, TheIqBlocksCarryTheirTriggerPositionsToTheSubscribers) {
  constexpr char const *triggered_iq =
      R"({"capabilities":[{"class":"iq.v1","frequency_hz":[0,2e6],"trigger_every":200,"tones":[{"frequency_hz":1e6,"level_dbm":-20}]}]})";
  auto control = control_test::open(inline_address(triggered_iq));
  ASSERT_TRUE(eventually([&] { return control->state() == rfbench::LifecycleState::open; }));
  auto const queue = control->iq()->add_subscriber(rfbench::Subscriber::Policy::latest);
  ASSERT_NE(queue, nullptr);
  std::shared_ptr<rfbench::Result const> block;
  ASSERT_TRUE(eventually(
      [&] {
        auto const delivery = queue->next(500ms); // a block too narrow for its first trigger rightly carries none: keep reading
        block = delivery.result;
        return block != nullptr && block->iq() != nullptr && !block->iq()->trigger_samples.empty();
      },
      10s))
      << "the driver's trigger positions never reached a subscriber's result";
  auto const &positions = block->iq()->trigger_samples;
  for(std::size_t index = 0; index < positions.size(); ++index) {
    EXPECT_LT(positions[index], block->data.count) << "position " << index << " names no sample of its block";
    if(index > 0) {
      EXPECT_GT(positions[index], positions[index - 1]) << "the positions are not ascending at " << index;
    }
  }
  control->iq()->remove_subscriber(queue);
  control->close();
}

// The direct host read of an IQ block carries the trigger positions too, not the pool path alone (independent review of S5c,
// finding 11).
TEST(Scenario, TheIqDirectReadCarriesTheTriggerPositions) {
  constexpr char const *triggered_iq =
      R"({"capabilities":[{"class":"iq.v1","frequency_hz":[0,2e6],"trigger_every":200,"tones":[{"frequency_hz":1e6,"level_dbm":-20}]}]})";
  auto const instrument = open_instrument(inline_address(triggered_iq));
  auto const iq = *instrument.iq();
  ASSERT_TRUE(iq.start().has_value());
  std::vector<std::complex<float>> samples(4096);
  std::vector<std::uint64_t> positions;
  std::uint64_t count = 0;
  ASSERT_TRUE(eventually(
      [&] {
        auto const read = iq.read(500ms, std::span{samples});
        if(!read.has_value() || read->count < 400) {
          return false;
        }
        positions = read->trigger_samples;
        count = read->count;
        return !positions.empty();
      },
      10s))
      << "the direct read never carried a trigger";
  for(std::size_t index = 0; index < positions.size(); ++index) {
    EXPECT_LT(positions[index], count);
    if(index > 0) {
      EXPECT_GT(positions[index], positions[index - 1]);
    }
  }
  iq.stop();
}
