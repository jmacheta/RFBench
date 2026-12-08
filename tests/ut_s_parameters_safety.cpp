// The output safety of s_parameters.v1 on a fake VNA: the stimulus level is held to the engine's maximum output level like a source
// level, at the request, after the configure and at every acquire, and the rules that switch outputs off cover the VNA instance too.
#include <array>
#include <chrono>
#include <complex>
#include <cstdint>
#include <limits>
#include <memory>
#include <string_view>

#include <gtest/gtest.h>

#include "control_test_support.hpp"
#include "rfbench/driver.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/instrument_control.hpp"
#include "rfbench/plugins.hpp"

namespace {

using namespace std::chrono_literals;
using control_test::eventually;
using control_test::open;
using control_test::promised;
using rfbench::driver::fail;
using rfbench::driver::Result;

constexpr std::array<char const *, 2> fake_capabilities{RFBENCH_S_PARAMETERS_V1, nullptr};
constexpr double over_limit_dbm = 5.0; // above the engine's default limit of -10 dBm

// How the fake behaves, by address: vna:plain, vna:over, vna:left, vna:unknown, vna:hot_sweep, vna:modes, vna:modefail.
enum class Mode : std::uint8_t {
  plain,     // applies what it is asked for
  over,      // applies +5 dBm whenever it is asked for a stimulus level
  left,      // enters its VNA mode at +5 dBm, a level left from before, whatever the request says
  unknown,   // reports no stimulus level
  hot_sweep, // reports the asked level, but its sweeps are taken at +5 dBm
  modes,     // its first configure announces a mode switch, as entering the VNA mode does
  modefail,  // its first configure announces a mode switch and then fails
};

// What the test sees of the fake; one fake instrument is open at a time, and open resets these.
struct Fake {
  std::atomic<int> configures = 0; // configures that reached the driver
  std::atomic<int> acquires = 0;   // sweeps the driver took
  std::atomic<int> outputs_off_calls = 0;
  std::atomic<bool> stimulus_on = false; // the fake's stimulus, on from a configure on until outputs_off
  std::atomic<bool> off_when_closed = false;
};

Fake fake;

// An instrument with one 2-port VNA and outputs, whose behavior the address picks.
class FakeVna {
public:
  FakeVna(Mode mode, RfbenchHost const &host) : mode{mode}, host{&host} {}

  ~FakeVna() { fake.off_when_closed = !stimulus_on; } // close must switch the stimulus off before the driver object goes

  static Result identity(RfbenchIdentity &identity) {
    identity.capabilities = fake_capabilities.data();
    return {};
  }

  static std::uint32_t capability_count() noexcept { return 1; }

  static Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) {
    if(index != 0) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the fake has one capability instance");
    }
    info.index = 0;
    info.id = RFBENCH_S_PARAMETERS_V1;
    info.name = "vna";
    info.flags = RFBENCH_CAPABILITY_ACTIVE;
    return {};
  }

  RfbenchCapability capability_ops(std::uint32_t index) noexcept {
    return index == 0 ? RfbenchCapability{.self = this, .ops = &rfbench::driver::s_parameters_v1<FakeVna>} : RfbenchCapability{};
  }

  static void abort() noexcept {}

  Result outputs_off() {
    ++fake.outputs_off_calls;
    stimulus_on = false;
    fake.stimulus_on = false;
    return {};
  }

  static Result limits(RfbenchSParametersLimits &limits) {
    limits.ports = 2;
    limits.fields = 0x3F;
    limits.parameters = RFBENCH_S_PARAMETER(1, 1) | RFBENCH_S_PARAMETER(2, 1);
    limits.frequency_hz = {.min = 1e6, .max = 6e9};
    limits.points = {.min = 11.0, .max = 1001.0};
    limits.stimulus_level_dbm = {.min = -40.0, .max = 10.0}; // above the engine's default limit, so that the engine's checks are the ones tested
    limits.reference_impedance_ohm = 50.0;
    return {};
  }

  Result configure(RfbenchSParametersSettings const &requested, RfbenchSParametersSettings &applied) {
    if(requested.fields != 0 && mode == Mode::modefail && !mode_told) {
      mode_told = true;
      host->event(host->context, RFBENCH_EVENT_MODE_CHANGED, RFBENCH_S_PARAMETERS_V1, 0, "vna");
      return fail(RFBENCH_ERROR_DEVICE, "the mode switch broke the session"); // it switches modes and dies, applying nothing
    }
    if(requested.fields != 0) {
      if(mode == Mode::modes && !mode_told) {
        mode_told = true;
        host->event(host->context, RFBENCH_EVENT_MODE_CHANGED, RFBENCH_S_PARAMETERS_V1, 0, "vna");
      }
      ++fake.configures;
      if((requested.fields & RFBENCH_S_PARAMETERS_STIMULUS_LEVEL) != 0) {
        stimulus_dbm = mode == Mode::over ? over_limit_dbm : requested.stimulus_level_dbm;
      }
      if((requested.fields & RFBENCH_S_PARAMETERS_POINTS) != 0) {
        points = requested.points;
      }
      stimulus_on = true; // entering the VNA mode starts the stimulus at the level it holds
      fake.stimulus_on = true;
    }
    report(applied);
    return {};
  }

  Result acquire(std::int64_t, RfbenchSParametersSweep &sweep, RfbenchSParametersSettings &applied) {
    ++fake.acquires;
    stimulus_on = true;
    fake.stimulus_on = true;
    report(applied);
    if(mode == Mode::hot_sweep) {
      applied.stimulus_level_dbm = over_limit_dbm;
    }
    if(sweep.data.capacity_bytes < points * sizeof(std::complex<float>) * 2U) {
      sweep.points = points;
      return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, "the sweep needs more room");
    }
    auto *const first = static_cast<std::complex<float> *>(sweep.data.data);
    auto *const second = first + points;
    for(std::uint32_t point = 0; point < points; ++point) {
      first[point] = {0.1F, 0.0F};
      second[point] = {0.5F, -0.5F};
    }
    sweep.points = points;
    sweep.parameters = RFBENCH_S_PARAMETER(1, 1) | RFBENCH_S_PARAMETER(2, 1);
    sweep.data.channels = 2;
    sweep.start_hz = 1e8;
    sweep.stop_hz = 1e9;
    sweep.reference_impedance_ohm = 50.0;
    sweep.start = {.ns = 1, .fs = 0, .source = RFBENCH_TIME_HOST};
    sweep.end = {.ns = 2, .fs = 0, .source = RFBENCH_TIME_HOST};
    sweep.calibration = RFBENCH_CALIBRATION_USER;
    sweep.settings_generation = 1;
    return {};
  }

private:
  Mode mode;
  RfbenchHost const *host;
  bool mode_told = false;
  bool stimulus_on = false;
  double stimulus_dbm = -30.0;
  std::uint32_t points = 11;

  void report(RfbenchSParametersSettings &applied) const {
    applied.fields = 0x3F;
    applied.points = points;
    applied.start_hz = 1e8;
    applied.stop_hz = 1e9;
    applied.if_bandwidth_hz = 1e3;
    applied.parameters = RFBENCH_S_PARAMETER(1, 1) | RFBENCH_S_PARAMETER(2, 1);
    applied.average_count = 1;
    applied.stimulus_level_dbm = mode == Mode::left && stimulus_on ? over_limit_dbm
                                 : mode == Mode::unknown           ? std::numeric_limits<double>::quiet_NaN()
                                                                   : stimulus_dbm;
    applied.settings_generation = 1;
  }
};

RfbenchStatus fake_discover(RfbenchHost const *, RfbenchDeviceFound, void *, RfbenchError *) noexcept { return RFBENCH_OK; }

RfbenchStatus fake_open(RfbenchHost const *host, char const *address, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    std::string_view const name{address};
    Mode const mode = name == "vna:over"        ? Mode::over
                      : name == "vna:left"      ? Mode::left
                      : name == "vna:unknown"   ? Mode::unknown
                      : name == "vna:hot_sweep" ? Mode::hot_sweep
                      : name == "vna:modes"     ? Mode::modes
                      : name == "vna:modefail"  ? Mode::modefail
                                                : Mode::plain;
    fake.configures = 0;
    fake.acquires = 0;
    fake.outputs_off_calls = 0;
    fake.stimulus_on = false;
    fake.off_when_closed = false;
    instrument->self = std::make_unique<FakeVna>(mode, *host).release();
    instrument->ops = &rfbench::driver::instrument_ops<FakeVna>;
    return {};
  });
}

constexpr RfbenchDriver fake_driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "vna", .discover = fake_discover, .open = fake_open};
constexpr std::array<RfbenchDriver const *, 1> fake_drivers{&fake_driver};
constexpr RfbenchPlugin fake_plugin{.struct_size = sizeof(RfbenchPlugin),
                                    .revision = RFBENCH_PLUGIN_ABI_REVISION,
                                    .name = "vna",
                                    .version = "1",
                                    .drivers = fake_drivers.data(),
                                    .driver_count = 1,
                                    .reserved0 = 0,
                                    .shutdown = nullptr};

[[maybe_unused]] bool const fake_added = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &fake_plugin; });

/**
 * Makes a configure of the stimulus level.
 *
 * @param level_dbm the level
 *
 * @return the settings
 */
[[nodiscard]] RfbenchSParametersSettings stimulus(double level_dbm) {
  auto settings = rfbench::make_s_parameters_settings();
  settings.fields = RFBENCH_S_PARAMETERS_STIMULUS_LEVEL;
  settings.stimulus_level_dbm = level_dbm;
  return settings;
}

/**
 * Configures as the given client and waits for the answer.
 *
 * @param control the instrument
 * @param client who asks
 * @param request the settings
 *
 * @return the applied settings or the refusal
 */
[[nodiscard]] std::expected<RfbenchSParametersSettings, rfbench::Error> configure(rfbench::InstrumentControl &control, rfbench::ClientId client,
                                                                                  RfbenchSParametersSettings const &request) {
  auto [done, applied] = promised<RfbenchSParametersSettings>();
  control.s_parameters()->configure(client, request, std::move(done));
  return applied.get();
}

/**
 * Asks for one sweep and waits for the answer.
 *
 * @param control the instrument
 *
 * @return the result or the refusal
 */
[[nodiscard]] std::expected<std::shared_ptr<rfbench::Result const>, rfbench::Error> acquire(rfbench::InstrumentControl &control) {
  auto [done, result] = promised<std::shared_ptr<rfbench::Result const>>();
  control.s_parameters()->acquire(0, 5s, std::move(done));
  return result.get();
}

} // namespace

// a) a requested level above the limit, and NaN, which no comparison passes, never reaches the driver
class StimulusRefusal : public ::testing::TestWithParam<double> {};

TEST_P(StimulusRefusal, RefusesARequestedLevelAboveTheLimitBeforeTheDriver) {
  auto control = open("vna:plain");
  auto const result = configure(*control, 0, stimulus(GetParam()));
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, rfbench::safety_limit_status);
  EXPECT_EQ(result.error().field, RFBENCH_S_PARAMETERS_STIMULUS_LEVEL);
  EXPECT_EQ(fake.configures, 0);
  EXPECT_FALSE(fake.stimulus_on);
}

INSTANTIATE_TEST_SUITE_P(Levels, StimulusRefusal, ::testing::Values(over_limit_dbm, std::numeric_limits<double>::quiet_NaN()));

// b) the applied state after a configure: a level above the limit or unreadable switches the outputs off and fails the configure
class AppliedStimulus : public ::testing::TestWithParam<std::pair<char const *, RfbenchSParametersSettings>> {};

TEST_P(AppliedStimulus, AnAppliedLevelAboveTheLimitSwitchesTheOutputsOffAndFails) {
  auto control = open(GetParam().first);
  auto const result = configure(*control, 0, GetParam().second);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, rfbench::safety_limit_status);
  EXPECT_EQ(result.error().field, RFBENCH_S_PARAMETERS_STIMULUS_LEVEL);
  EXPECT_EQ(fake.configures, 1) << "the configure reached the driver, which applied the level";
  EXPECT_GE(fake.outputs_off_calls, 1);
  EXPECT_FALSE(fake.stimulus_on);
}

INSTANTIATE_TEST_SUITE_P(Drivers, AppliedStimulus,
                         ::testing::Values(std::pair{"vna:over", stimulus(-30.0)}, // applies above the ask
                                           std::pair{"vna:left",
                                                     [] { // a level left from before, with no level asked
                                                       auto settings = rfbench::make_s_parameters_settings();
                                                       settings.fields = RFBENCH_S_PARAMETERS_POINTS;
                                                       settings.points = 21;
                                                       return settings;
                                                     }()},
                                           std::pair{"vna:unknown", stimulus(-30.0)})); // reports no level

TEST(SParametersSafety, ANormalConfigureAndAcquireDeliverASweepWithItsMetadata) {
  auto control = open("vna:plain");
  auto request = stimulus(-30.0);
  request.fields |= RFBENCH_S_PARAMETERS_POINTS;
  request.points = 21;
  auto const applied = configure(*control, 0, request);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(fake.outputs_off_calls, 0);
  auto const sweep = acquire(*control);
  ASSERT_TRUE(sweep.has_value()) << sweep.error().message;
  auto const *const meta = (*sweep)->s_parameters();
  ASSERT_NE(meta, nullptr);
  EXPECT_EQ((*sweep)->header.capability_id, RFBENCH_S_PARAMETERS_V1);
  EXPECT_EQ((*sweep)->header.calibration, RFBENCH_CALIBRATION_USER);
  EXPECT_DOUBLE_EQ(meta->start_hz, 1e8);
  EXPECT_DOUBLE_EQ(meta->stop_hz, 1e9);
  EXPECT_DOUBLE_EQ(meta->reference_impedance_ohm, 50.0);
  EXPECT_EQ(meta->end.ns, 2);
  EXPECT_DOUBLE_EQ(meta->applied.stimulus_level_dbm, -30.0);
  auto const s11 = (*sweep)->s_parameter(RFBENCH_S_PARAMETER(1, 1));
  auto const s21 = (*sweep)->s_parameter(RFBENCH_S_PARAMETER(2, 1));
  ASSERT_EQ(s11.size(), 21U);
  ASSERT_EQ(s21.size(), 21U);
  EXPECT_EQ(s11.front(), (std::complex<float>{0.1F, 0.0F}));
  EXPECT_EQ(s21.back(), (std::complex<float>{0.5F, -0.5F}));
  EXPECT_TRUE((*sweep)->s_parameter(RFBENCH_S_PARAMETER(1, 2)).empty());
}

// c) an acquire after the limit was lowered below the applied level takes no sweep and switches the outputs off
TEST(SParametersSafety, RefusesAnAcquireWhenTheLimitWasLoweredBelowTheAppliedLevel) {
  auto control = open("vna:plain");
  ASSERT_TRUE(configure(*control, 0, stimulus(-15.0)).has_value());
  ASSERT_TRUE(acquire(*control).has_value()) << "-15 dBm is within the default limit of -10 dBm";
  int const sweeps_before = fake.acquires;
  control->set_max_output_level(-20.0);
  auto const refused = acquire(*control);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().status, rfbench::safety_limit_status);
  EXPECT_EQ(fake.acquires, sweeps_before) << "no sweep was taken above the limit";
  EXPECT_GE(fake.outputs_off_calls, 1);
  EXPECT_FALSE(fake.stimulus_on);
}

TEST(SParametersSafety, RefusesASweepTakenAboveTheLimitAndDropsIt) {
  auto control = open("vna:hot_sweep");
  ASSERT_TRUE(configure(*control, 0, stimulus(-30.0)).has_value());
  auto const refused = acquire(*control);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().status, rfbench::safety_limit_status);
  EXPECT_GE(fake.outputs_off_calls, 1);
  EXPECT_FALSE(fake.stimulus_on);
  EXPECT_EQ(control->pool_leased_bytes(), 0U) << "the dropped sweep's block is back in the pool";
}

TEST(SParametersSafety, RefusesAnAcquireWhoseSweepStartsTheStimulusAtALevelLeftFromBefore) {
  auto control = open("vna:left");
  auto const refused = acquire(*control); // the settings read says -30 dBm; the sweep enters the VNA mode at +5 dBm
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().status, rfbench::safety_limit_status);
  EXPECT_GE(fake.outputs_off_calls, 1);
  EXPECT_FALSE(fake.stimulus_on);
}

// d) the rules that switch outputs off cover the VNA instance
TEST(SParametersSafety, ReleaseAndCloseSwitchTheStimulusOff) {
  auto control = open("vna:plain");
  ASSERT_TRUE(control->take(1, false).has_value());
  ASSERT_TRUE(configure(*control, 1, stimulus(-30.0)).has_value());
  EXPECT_TRUE(fake.stimulus_on);
  control->release(1);
  EXPECT_TRUE(eventually([] { return fake.outputs_off_calls >= 1 && !fake.stimulus_on; })) << "the release switched the stimulus off";
  ASSERT_TRUE(configure(*control, 0, stimulus(-30.0)).has_value());
  EXPECT_TRUE(fake.stimulus_on);
  control->close();
  control.reset();
  EXPECT_TRUE(fake.off_when_closed) << "the close switched the stimulus off before the driver object died";
}

TEST(SParametersSafety, ATakeoverSwitchesTheStimulusOff) {
  auto control = open("vna:plain");
  ASSERT_TRUE(control->take(1, false).has_value());
  ASSERT_TRUE(configure(*control, 1, stimulus(-30.0)).has_value());
  EXPECT_TRUE(fake.stimulus_on);
  ASSERT_TRUE(control->take(2, true).has_value());
  EXPECT_TRUE(eventually([] { return fake.outputs_off_calls >= 1 && !fake.stimulus_on; })) << "the takeover switched the stimulus off";
}

TEST(SParametersSafety, AConfigureThatEntersTheVnaModeKeepsItsStimulus) {
  auto control = open("vna:modes");
  ASSERT_TRUE(configure(*control, 0, stimulus(-30.0)).has_value());
  EXPECT_EQ(fake.outputs_off_calls, 0) << "the mode switch of an asked, guarded and applied configure keeps its output";
  EXPECT_TRUE(fake.stimulus_on);
}

TEST(SParametersSafety, AFailedConfigureThatSwitchedModesGetsTheOutputsOff) {
  auto control = open("vna:modefail");
  ASSERT_FALSE(configure(*control, 0, stimulus(-30.0)).has_value());
  EXPECT_GE(fake.outputs_off_calls, 1);
}
