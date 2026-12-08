// Property tests on the scenario simulator, of plan §5: random settings sequences whose invariants must hold every step —
// applied values within the reported limits, the settings generation never going back, outputs off after a release, and the
// BufferPool empty again once every result is let go. The seed is logged; a failing run is repeatable with RFBENCH_SEED.
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <future>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "control_test_support.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/instrument_control.hpp"
#include "rfbench/log.hpp"
#include "rfbench/plugins.hpp"

namespace {

using namespace std::chrono_literals;
using control_test::promised;

constexpr std::size_t sequences = 200; // random requests per run, bounded so one preset stays under a few seconds

/**
 * Reads the seed: RFBENCH_SEED when set, a fresh one otherwise.
 *
 * @return the seed, already logged
 */
[[nodiscard]] std::uint64_t make_seed() {
  char const *const from_environment = std::getenv("RFBENCH_SEED");
  std::uint64_t seed = std::random_device{}();
  try {
    if(from_environment != nullptr) {
      seed = std::stoull(from_environment); // an unparsable value keeps the fresh one
    }
  } catch(std::exception const &) {
  }
  rfbench::log(RFBENCH_LOG_INFO, "property test seed: " + std::to_string(seed) + " (set RFBENCH_SEED to repeat)");
  return seed;
}

/**
 * Waits for one queued request and says it worked.
 *
 * @param future the answer
 * @param what the request was, for the failure message
 *
 * @return the answer's value
 */
template <class T> [[nodiscard]] T wait_ok(std::future<std::expected<T, rfbench::Error>> &future, std::string_view what) {
  auto result = future.get();
  EXPECT_TRUE(result.has_value()) << what << ": " << result.error().message;
  return std::move(result).value();
}

} // namespace

TEST(SimProperties, RandomSpectrumSourceAndSettingSequencesKeepTheInvariants) {
  std::mt19937_64 random{make_seed()};
  auto instrument = rfbench::Instrument::open("sim:scenario");
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const limits = instrument->spectrum()->limits();
  ASSERT_TRUE(limits.has_value());
  auto const source_limits = instrument->signal_source()->limits();
  ASSERT_TRUE(source_limits.has_value());
  auto control = std::make_unique<rfbench::InstrumentControl>(std::move(instrument).value());

  std::uint64_t last_generation = 0;
  std::optional<std::uint64_t> owner; // the client that took control, if anyone; changes are asked as that client
  for(std::size_t step = 0; step < sequences; ++step) {
    std::uniform_real_distribution<double> frequency{limits->limits.frequency_hz.min, limits->limits.frequency_hz.max};
    std::uniform_real_distribution<double> reference{limits->limits.reference_level_dbm.min, limits->limits.reference_level_dbm.max};
    std::uniform_int_distribution<std::uint32_t> points{static_cast<std::uint32_t>(limits->limits.points.min),
                                                        static_cast<std::uint32_t>(limits->limits.points.max)};
    std::uniform_real_distribution<double> unit;
    std::uniform_int_distribution<int> choice{0, 4};
    std::uniform_int_distribution<std::uint64_t> client{0, 3};
    rfbench::ClientId const changer = owner.value_or(0);
    switch(choice(random)) {
    case 0: { // a spectrum change: the applied values must sit inside the reported limits
      auto request = rfbench::make_spectrum_settings();
      request.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS;
      request.points = points(random);
      double const center_hz = frequency(random);
      double const span_hz = 1e6 + unit(random) * (limits->limits.span_hz.max - 1e6) / 2.0;
      request.center_hz = center_hz;
      request.span_hz = std::min({span_hz, 2.0 * center_hz, 2.0 * (limits->limits.frequency_hz.max - center_hz)});
      auto [done, applied] = promised<RfbenchSpectrumSettings>();
      control->spectrum()->configure(changer, request, std::move(done));
      auto const result = wait_ok(applied, "configure");
      EXPECT_GE(result.span_hz, 1.0);
      EXPECT_GE(result.center_hz - result.span_hz / 2, limits->limits.frequency_hz.min);
      EXPECT_LE(result.center_hz + result.span_hz / 2, limits->limits.frequency_hz.max);
      EXPECT_GE(result.points, static_cast<std::uint32_t>(limits->limits.points.min));
      EXPECT_LE(result.points, static_cast<std::uint32_t>(limits->limits.points.max));
      EXPECT_GE(result.rbw_hz, limits->limits.rbw_hz.min);
      EXPECT_LE(result.rbw_hz, limits->limits.rbw_hz.max);
      EXPECT_GE(result.settings_generation, last_generation);
      last_generation = result.settings_generation;
      break;
    }
    case 1: { // a reference-level change under the same checks
      auto request = rfbench::make_spectrum_settings();
      request.fields = RFBENCH_SPECTRUM_REFERENCE_LEVEL;
      request.reference_level_dbm = reference(random);
      auto [done, applied] = promised<RfbenchSpectrumSettings>();
      control->spectrum()->configure(changer, request, std::move(done));
      auto const result = wait_ok(applied, "reference level");
      EXPECT_GE(result.reference_level_dbm, limits->limits.reference_level_dbm.min);
      EXPECT_LE(result.reference_level_dbm, limits->limits.reference_level_dbm.max);
      EXPECT_GE(result.settings_generation, last_generation);
      last_generation = result.settings_generation;
      break;
    }
    case 2: { // an output switch at a level the engine's limit allows: it may change, but never stay on after a release
      auto request = rfbench::make_source_settings();
      request.fields = RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
      std::uniform_real_distribution<double> level{source_limits->level_dbm.min, control->max_output_level()};
      request.level_dbm = level(random);
      request.output_on = unit(random) < 0.5;
      std::uint64_t const taker = client(random);
      auto const epoch = control->take(taker, false);
      auto [done, applied] = promised<RfbenchSignalSourceSettings>();
      control->signal_source()->configure(epoch.has_value() ? taker : changer, request, std::move(done));
      if(epoch.has_value()) {
        owner = taker; // from now on the changes go as this client
      }
      auto const result = wait_ok(applied, "source");
      EXPECT_GE(result.level_dbm, source_limits->level_dbm.min);
      EXPECT_LE(result.level_dbm, source_limits->level_dbm.max);
      break;
    }
    case 3: { // a device setting change reads back as the value it took
      std::string const wanted = "seed " + std::to_string(step);
      auto [done, applied] = promised<rfbench::Value>();
      control->device_settings()->set(changer, "sim.note", rfbench::Value{.type = RFBENCH_VALUE_TEXT, .text = wanted}, std::move(done));
      EXPECT_TRUE(applied.get().has_value());
      auto [read_done, read] = promised<rfbench::Value>();
      control->device_settings()->get(changer, "sim.note", std::move(read_done));
      auto const value = read.get();
      ASSERT_TRUE(value.has_value()) << value.error().message;
      EXPECT_EQ(value->text, wanted) << "the setting says what it was set to";
      break;
    }
    default: { // a trace from the pool: the generation it reports is at least the last one seen
      auto [done, trace] = promised<std::shared_ptr<rfbench::Result const>>();
      control->spectrum()->acquire(changer, 5s, std::move(done));
      auto const result = trace.get();
      if(result.has_value()) {
        EXPECT_GE((*result)->header.settings_generation, last_generation);
      }
      break;
    }
    }
  }

  // a release switches every output off, and after the last result is let go the pool holds nothing
  ASSERT_TRUE(control->take(1, true).has_value());
  owner = 1;
  auto on_request = rfbench::make_source_settings();
  on_request.fields = RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  on_request.level_dbm = -30.0;
  on_request.output_on = true;
  auto [on_done, on] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(1, on_request, std::move(on_done));
  ASSERT_TRUE(on.get().has_value());
  control->release(1);
  auto [off_done, state] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->settings(2, std::move(off_done));
  EXPECT_FALSE(wait_ok(state, "after release").output_on) << "the release switched the output off";
  EXPECT_EQ(control->pool_leased_bytes(), 0U) << "every block is back in the pool";
  control.reset();
}

TEST(SimProperties, RandomWaveformAndSensorSequencesKeepTheInvariants) {
  std::mt19937_64 random{make_seed()};
  auto const instrument = rfbench::Instrument::open("sim:scenario");
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const scope = instrument->waveform();
  auto const sensor = instrument->power_sensor();
  ASSERT_TRUE(scope.has_value());
  ASSERT_TRUE(sensor.has_value());
  auto const scope_limits = scope->limits();
  ASSERT_TRUE(scope_limits.has_value());
  auto const sensor_limits = sensor->limits();
  ASSERT_TRUE(sensor_limits.has_value());

  std::uint64_t last_scope_generation = 0;
  std::uint64_t last_sensor_generation = 0;
  for(std::size_t step = 0; step < sequences; ++step) {
    std::uniform_real_distribution<double> rate{scope_limits->sample_rate_hz.min, scope_limits->sample_rate_hz.max};
    std::uniform_real_distribution<double> position{scope_limits->position.min, scope_limits->position.max};
    std::uniform_int_distribution<std::uint64_t> record{static_cast<std::uint64_t>(scope_limits->record_samples.min),
                                                        static_cast<std::uint64_t>(scope_limits->record_samples.max)};
    std::uniform_int_distribution<std::uint32_t> segments{static_cast<std::uint32_t>(scope_limits->segments.min),
                                                          static_cast<std::uint32_t>(scope_limits->segments.max)};
    std::uniform_int_distribution<int> small{0, 5};
    if(step % 2 == 0) {
      auto request = rfbench::make_waveform_settings();
      request.fields = RFBENCH_WAVEFORM_SAMPLE_RATE | RFBENCH_WAVEFORM_RECORD | RFBENCH_WAVEFORM_SEGMENTS | RFBENCH_WAVEFORM_TRIGGER;
      request.sample_rate_hz = rate(random);
      request.record_samples = std::min<std::uint64_t>(record(random), 20000); // a small pool: the sequences must not exhaust memory
      request.segments = std::min<std::uint32_t>(segments(random), 4U);
      request.trigger.source = RFBENCH_TRIGGER_SOURCE_CHANNEL;
      request.trigger.source_index = 0;
      request.trigger.slope = RFBENCH_SLOPE_RISING;
      request.trigger.mode = RFBENCH_TRIGGER_MODE_AUTO; // a mode that always delivers, so every step is checked
      request.trigger.level = small(random) == 0 ? std::numeric_limits<double>::quiet_NaN() : 1.0;
      request.trigger.holdoff_s = 0.0;
      request.trigger.position = position(random);
      auto const applied = scope->configure(request);
      ASSERT_TRUE(applied.has_value()) << applied.error().message;
      EXPECT_GE(applied->settings.sample_rate_hz, scope_limits->sample_rate_hz.min);
      EXPECT_LE(applied->settings.sample_rate_hz, scope_limits->sample_rate_hz.max);
      EXPECT_GE(static_cast<double>(applied->settings.record_samples), scope_limits->record_samples.min);
      EXPECT_LE(static_cast<double>(applied->settings.record_samples), scope_limits->record_samples.max);
      EXPECT_GE(static_cast<double>(applied->settings.segments), scope_limits->segments.min);
      EXPECT_LE(static_cast<double>(applied->settings.segments), scope_limits->segments.max);
      EXPECT_GE(applied->settings.trigger.position, scope_limits->position.min);
      EXPECT_LE(applied->settings.trigger.position, scope_limits->position.max);
      EXPECT_GE(applied->settings.settings_generation, last_scope_generation);
      last_scope_generation = applied->settings.settings_generation;
      if(small(random) == 0) { // not every step reads: a record is a bigger call and the run stays under ten seconds
        auto const record_result = scope->acquire(5s);
        ASSERT_TRUE(record_result.has_value()) << record_result.error().message;
        EXPECT_EQ(static_cast<std::uint64_t>(record_result->data.count), applied->settings.record_samples);
        EXPECT_EQ(record_result->waveform()->segments, applied->settings.segments);
        EXPECT_EQ(record_result->waveform()->waveform_channels.size(), applied->settings.channel_count);
        EXPECT_DOUBLE_EQ(record_result->waveform()->x_increment_s, 1.0 / applied->settings.sample_rate_hz);
        EXPECT_GE(record_result->header.settings_generation, last_scope_generation);
      }
    } else {
      auto request = rfbench::make_power_sensor_settings();
      std::uniform_real_distribution<double> frequency{sensor_limits->frequency_hz.min, sensor_limits->frequency_hz.max};
      std::uniform_int_distribution<std::uint32_t> averaging{static_cast<std::uint32_t>(sensor_limits->averaging_count.min),
                                                             static_cast<std::uint32_t>(sensor_limits->averaging_count.max)};
      request.fields = RFBENCH_POWER_FREQUENCY | RFBENCH_POWER_AVERAGING | RFBENCH_POWER_UNIT;
      request.frequency_hz = frequency(random);
      request.averaging_count = averaging(random);
      request.unit = small(random) < 3 ? RFBENCH_UNIT_DBM : RFBENCH_UNIT_W;
      auto const applied = sensor->configure(request);
      ASSERT_TRUE(applied.has_value()) << applied.error().message;
      EXPECT_GE(applied->frequency_hz, sensor_limits->frequency_hz.min);
      EXPECT_LE(applied->frequency_hz, sensor_limits->frequency_hz.max);
      EXPECT_GE(applied->averaging_count, static_cast<std::uint32_t>(sensor_limits->averaging_count.min));
      EXPECT_LE(applied->averaging_count, static_cast<std::uint32_t>(sensor_limits->averaging_count.max));
      EXPECT_GE(applied->settings_generation, last_sensor_generation);
      last_sensor_generation = applied->settings_generation;
      if(small(random) == 0) {
        auto const reading = sensor->read(5s);
        ASSERT_TRUE(reading.has_value()) << reading.error().message;
        EXPECT_TRUE(std::isfinite(reading->power()->value));
        EXPECT_EQ(reading->header.unit, applied->unit);
        EXPECT_GE(reading->header.settings_generation, last_sensor_generation);
      }
    }
  }
}

TEST(SimProperties, RandomSParametersSequencesKeepTheInvariants) {
  std::mt19937_64 random{make_seed()};
  auto const instrument = rfbench::Instrument::open(R"(sim:{"capabilities":[{"class":"s_parameters.v1"}]})");
  ASSERT_TRUE(instrument.has_value()) << instrument.error().message;
  auto const vna = instrument->s_parameters();
  ASSERT_TRUE(vna.has_value());
  auto const limits = vna->limits();
  ASSERT_TRUE(limits.has_value());
  constexpr std::array<std::uint32_t, 4> bits{RFBENCH_S_PARAMETER(1, 1), RFBENCH_S_PARAMETER(2, 1), RFBENCH_S_PARAMETER(1, 2),
                                              RFBENCH_S_PARAMETER(2, 2)};

  std::uint64_t last_generation = 0;
  for(std::size_t step = 0; step < sequences; ++step) {
    std::uniform_real_distribution<double> frequency{limits->frequency_hz.min, limits->frequency_hz.max};
    std::uniform_real_distribution<double> level{limits->stimulus_level_dbm.min, limits->stimulus_level_dbm.max};
    std::uniform_int_distribution<std::uint32_t> points{static_cast<std::uint32_t>(limits->points.min), 401U}; // a small sweep per step
    std::uniform_int_distribution<std::uint32_t> mask{1U, 15U};
    std::uniform_int_distribution<int> small{0, 3};
    auto request = rfbench::make_s_parameters_settings();
    request.fields =
        RFBENCH_S_PARAMETERS_FREQUENCY | RFBENCH_S_PARAMETERS_POINTS | RFBENCH_S_PARAMETERS_STIMULUS_LEVEL | RFBENCH_S_PARAMETERS_PARAMETERS;
    double const first = frequency(random);
    double const second = frequency(random);
    request.start_hz = std::min(first, second);
    request.stop_hz = std::max(first, second) + 1.0; // a range of at least one hertz that may reach one hertz past the limit
    request.stop_hz = std::min(request.stop_hz, limits->frequency_hz.max);
    if(request.start_hz >= request.stop_hz) {
      request.start_hz = request.stop_hz - 1e6;
    }
    request.points = points(random);
    request.stimulus_level_dbm = level(random);
    request.parameters = 0;
    for(std::size_t index = 0; index < bits.size(); ++index) {
      if((mask(random) >> index & 1U) != 0) {
        request.parameters |= bits[index];
      }
    }
    if(request.parameters == 0) {
      request.parameters = bits[0];
    }
    auto const applied = vna->configure(request);
    ASSERT_TRUE(applied.has_value()) << applied.error().message;
    EXPECT_GE(applied->start_hz, limits->frequency_hz.min);
    EXPECT_LE(applied->stop_hz, limits->frequency_hz.max);
    EXPECT_LT(applied->start_hz, applied->stop_hz);
    EXPECT_GE(static_cast<double>(applied->points), limits->points.min);
    EXPECT_LE(static_cast<double>(applied->points), limits->points.max);
    EXPECT_GE(applied->stimulus_level_dbm, limits->stimulus_level_dbm.min);
    EXPECT_LE(applied->stimulus_level_dbm, limits->stimulus_level_dbm.max);
    EXPECT_EQ(applied->parameters & ~limits->parameters, 0U);
    EXPECT_GE(applied->settings_generation, last_generation);
    last_generation = applied->settings_generation;
    if(small(random) == 0) {
      auto const sweep = vna->acquire(5s);
      ASSERT_TRUE(sweep.has_value()) << sweep.error().message;
      EXPECT_EQ(sweep->data.count, applied->points);
      EXPECT_EQ(sweep->s_parameters()->parameters, applied->parameters);
      EXPECT_EQ(sweep->data.channels, static_cast<std::uint32_t>(std::popcount(applied->parameters)));
      for(std::uint32_t const bit : bits) {
        EXPECT_EQ(sweep->s_parameter(bit).size(), (applied->parameters & bit) != 0 ? applied->points : 0U);
      }
      EXPECT_EQ(sweep->header.settings_generation, last_generation);
    }
  }
}
