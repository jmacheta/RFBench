// The fixed set of safety regressions of plan §2.4: the level limit for a source and for settings flagged as outputs, the outputs at
// release, takeover, close and mode switch, and the takeover race.
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <string_view>
#include <thread>
#include <utility>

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
using rfbench::ClientId;
using rfbench::InstrumentControl;
using rfbench::driver::fail;
using rfbench::driver::Result;

constexpr std::array<char const *, 4> fake_capabilities{RFBENCH_SPECTRUM_V1, RFBENCH_SIGNAL_SOURCE_V1, RFBENCH_DEVICE_SETTINGS_V1, nullptr};

// How the fake behaves, by address: safety:plain, safety:gate, safety:over, safety:unknown, safety:hot, safety:rises, safety:modes.
enum class Mode : std::uint8_t {
  plain,    // applies what it is asked for
  gate,     // the first source change waits until the test opens the gate
  over,     // applies +5 dBm, over the engine's limit, whenever it is asked for a level
  unknown,  // cannot read its level back
  hot,      // its level reads back +5 dBm, over the engine's limit, always
  rises,    // its level is -40 dBm until the output switch is set on, and +5 dBm from then on
  modes,    // its first output change, by source configure or by setting, announces a mode switch, as a generator mode entry does
  modefail, // its source configure announces a mode switch and then fails, applying nothing
};

// What the test sees of the fake; one fake instrument is open at a time, and open resets these.
struct Fake {
  std::atomic<int> source_configures = 0; // source changes that reached the driver
  std::atomic<int> settings_sets = 0;     // device setting changes that reached the driver
  std::atomic<int> outputs_off_calls = 0;
  std::atomic<bool> in_gate = false; // the blocked change waits in the driver
  std::atomic<bool> gate_open = false;
  std::atomic<bool> output_on = false;       // the fake's output state
  std::atomic<bool> off_when_closed = false; // whether the output was off when the driver object died
};

Fake fake;

// An instrument with a signal source, device settings and outputs, whose behavior the address picks.
class FakeInstrument {
public:
  FakeInstrument(Mode mode, RfbenchHost const &host) : mode{mode}, host{&host} {}

  ~FakeInstrument() { fake.off_when_closed = !output_on; } // close must switch the outputs off before the driver object goes

  static Result identity(RfbenchIdentity &identity) {
    identity.capabilities = fake_capabilities.data();
    return {};
  }

  static std::uint32_t capability_count() noexcept { return 3; }

  static Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) {
    if(index >= 3) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the fake has three capability instances");
    }
    info.index = 0;
    info.id = index == 0 ? RFBENCH_SPECTRUM_V1 : index == 1 ? RFBENCH_SIGNAL_SOURCE_V1 : RFBENCH_DEVICE_SETTINGS_V1;
    info.name = index == 0 ? "analyzer" : index == 1 ? "output" : "settings";
    info.flags = RFBENCH_CAPABILITY_ACTIVE;
    return {};
  }

  RfbenchCapability capability_ops(std::uint32_t index) noexcept {
    switch(index) {
    case 0:
      return {.self = this, .ops = &rfbench::driver::spectrum_v1<FakeInstrument>};
    case 1:
      return {.self = this, .ops = &rfbench::driver::signal_source_v1<FakeInstrument>};
    case 2:
      return {.self = this, .ops = &rfbench::driver::device_settings_v1<FakeInstrument>};
    default:
      return {};
    }
  }

  /** The device settings: a switch and a level flagged as outputs, a plain flag, and a knob that raises a mode switch. */
  std::uint32_t describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) const {
    struct Entry {
      char const *name;
      RfbenchValueType type;
      std::uint32_t flags;
    };
    constexpr std::array<Entry, 4> entries{{
        {"safety.output", RFBENCH_VALUE_BOOL, RFBENCH_SETTING_OUTPUT},
        {"safety.output_level_dbm", RFBENCH_VALUE_NUMBER, RFBENCH_SETTING_OUTPUT},
        {"safety.plain", RFBENCH_VALUE_BOOL, 0},
        {"safety.mode_switch", RFBENCH_VALUE_BOOL, 0},
    }};
    if(descriptor != nullptr && index < entries.size()) {
      descriptor->type = entries[index].type;
      descriptor->name = entries[index].name;
      descriptor->label = entries[index].name;
      descriptor->range = {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
      descriptor->flags = entries[index].flags;
    }
    return static_cast<std::uint32_t>(entries.size());
  }

  Result get(std::string_view name, RfbenchValue &value) const {
    if(name == "safety.output") {
      value = rfbench::driver::bool_value(output_on);
      return {};
    }
    if(name == "safety.output_level_dbm") {
      value = rfbench::driver::number_value(output_level_dbm);
      return {};
    }
    if(name == "safety.plain") {
      value = rfbench::driver::bool_value(plain);
      return {};
    }
    if(name == "safety.mode_switch") {
      value = rfbench::driver::bool_value(false);
      return {};
    }
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the fake has no setting " + std::string{name});
  }

  Result set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied) {
    ++fake.settings_sets;
    if(name == "safety.output") {
      if(mode == Mode::modes && !mode_told && requested.boolean) {
        mode_told = true; // switching the output on is done by entering the generator mode: the device says the mode switched
        host->event(host->context, RFBENCH_EVENT_MODE_CHANGED, RFBENCH_SIGNAL_SOURCE_V1, 0, "generator");
      }
      output_on = requested.boolean;
      fake.output_on = output_on;
      applied = rfbench::driver::bool_value(output_on);
      return {};
    }
    if(name == "safety.output_level_dbm") {
      output_level_dbm = requested.number;
      applied = rfbench::driver::number_value(output_level_dbm);
      return {};
    }
    if(name == "safety.plain") {
      plain = requested.boolean;
      applied = rfbench::driver::bool_value(plain);
      return {};
    }
    if(name == "safety.mode_switch") {
      host->event(host->context, RFBENCH_EVENT_MODE_CHANGED, nullptr, 0, "the fake switched modes"); // the driver says: a mode switch happened
      applied = rfbench::driver::bool_value(false);                                                  // the knob springs back
      return {};
    }
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the fake has no setting " + std::string{name});
  }

  void abort() noexcept { gate.abort(); }

  Result outputs_off() {
    ++fake.outputs_off_calls;
    fake.output_on = false;
    output_on = false;
    return {};
  }

  static Result limits(RfbenchSpectrumLimits &) { return {}; }

  Result configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied) {
    rfbench::driver::AbortGate::Call const call{gate};
    std::ignore = requested;
    report(applied);
    return {};
  }

  Result acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied) {
    rfbench::driver::AbortGate::Call const call{gate};
    std::ignore = timeout_ns;
    std::ignore = trace;
    report(applied);
    return fail(RFBENCH_ERROR_TIMEOUT, "the fake never sweeps");
  }

  static Result limits(RfbenchSignalSourceLimits &limits) {
    limits.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
    limits.frequency_hz = {.min = 1e6, .max = 6e9};
    limits.level_dbm = {.min = -100.0, .max = 20.0}; // above the engine's default limit, so that the engine's checks are the ones tested
    return {};
  }

  Result configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied) {
    rfbench::driver::AbortGate::Call const call{gate};
    if(mode == Mode::gate && requested.fields != 0 && !gate_used) {
      gate_used = true;
      fake.in_gate = true;
      while(!fake.gate_open && !gate.aborted()) {
        std::this_thread::sleep_for(1ms);
      }
      if(gate.aborted()) {
        return fail(RFBENCH_ERROR_ABORTED, "aborted");
      }
    }
    if(requested.fields == 0) {
      if(mode == Mode::unknown) {
        return fail(RFBENCH_ERROR_DEVICE, "the level cannot be read");
      }
    } else if(mode == Mode::modefail) {
      host->event(host->context, RFBENCH_EVENT_MODE_CHANGED, RFBENCH_SIGNAL_SOURCE_V1, 0,
                  "generator"); // it switches modes and dies, applying nothing
      return fail(RFBENCH_ERROR_DEVICE, "the mode switch broke the session");
    } else {
      if(mode == Mode::modes && !mode_told) {
        mode_told = true; // entering the generator mode to apply the change: the device says the mode switched
        host->event(host->context, RFBENCH_EVENT_MODE_CHANGED, RFBENCH_SIGNAL_SOURCE_V1, 0, "generator");
      }
      ++fake.source_configures;
      if((requested.fields & RFBENCH_SOURCE_LEVEL) != 0) {
        level_dbm = mode == Mode::over ? 5.0 : requested.level_dbm;
      }
      if((requested.fields & RFBENCH_SOURCE_OUTPUT) != 0) {
        output_on = requested.output_on;
        fake.output_on = output_on;
      }
    }
    report(applied);
    return {};
  }

private:
  Mode mode;
  RfbenchHost const *host; // the engine's services, for raising the mode-switch event
  rfbench::driver::AbortGate gate;
  bool gate_used = false;          // the gate blocks only the first change, so that later ones run
  bool mode_told = false;          // the modes fake announces its mode switch once, at the first change
  bool output_on = false;          // the fake's output state, also visible in fake.output_on
  bool plain = false;              // the plain setting, to show the safety rules leave unflagged settings alone
  double output_level_dbm = -40.0; // the number flagged as an output, kept by the device setting
  double level_dbm = -40.0;        // the fake's source level, control thread only

  static void report(RfbenchSpectrumSettings &applied) {
    applied.fields = RFBENCH_SPECTRUM_FREQUENCY;
    applied.center_hz = 1e9;
    applied.span_hz = 2e6;
    applied.settings_generation = 1;
  }

  void report(RfbenchSignalSourceSettings &applied) const {
    applied.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
    applied.frequency_hz = 1e9;
    // the level a read of the settings answers with: +5 dBm always in hot, +5 dBm once the output switch is on in rises
    double const shown = mode == Mode::hot ? 5.0 : mode == Mode::rises && output_on ? 5.0 : level_dbm;
    applied.level_dbm = shown;
    applied.output_on = output_on;
  }
};

RfbenchStatus fake_discover(RfbenchHost const *, RfbenchDeviceFound, void *, RfbenchError *) noexcept { return RFBENCH_OK; }

RfbenchStatus fake_open(RfbenchHost const *host, char const *address, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    std::string_view const name{address};
    Mode const mode = name == "safety:gate"       ? Mode::gate
                      : name == "safety:over"     ? Mode::over
                      : name == "safety:unknown"  ? Mode::unknown
                      : name == "safety:hot"      ? Mode::hot
                      : name == "safety:rises"    ? Mode::rises
                      : name == "safety:modes"    ? Mode::modes
                      : name == "safety:modefail" ? Mode::modefail
                                                  : Mode::plain;
    fake.source_configures = 0;
    fake.settings_sets = 0;
    fake.outputs_off_calls = 0;
    fake.in_gate = false;
    fake.gate_open = false;
    fake.output_on = false;
    fake.off_when_closed = false;
    instrument->self = std::make_unique<FakeInstrument>(mode, *host).release();
    instrument->ops = &rfbench::driver::instrument_ops<FakeInstrument>;
    return {};
  });
}

constexpr RfbenchDriver fake_driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "safety", .discover = fake_discover, .open = fake_open};
constexpr std::array<RfbenchDriver const *, 1> fake_drivers{&fake_driver};
constexpr RfbenchPlugin fake_plugin{.struct_size = sizeof(RfbenchPlugin),
                                    .revision = RFBENCH_PLUGIN_ABI_REVISION,
                                    .name = "safety",
                                    .version = "1",
                                    .drivers = fake_drivers.data(),
                                    .driver_count = 1,
                                    .reserved0 = 0,
                                    .shutdown = nullptr};

[[maybe_unused]] bool const fake_added = rfbench::add_builtin_plugin([](RfbenchHost const *) -> RfbenchPlugin const * { return &fake_plugin; });

/**
 * Makes a source change of a level and the output.
 *
 * @param level_dbm the level
 * @param output_on the output state
 *
 * @return the settings
 */
[[nodiscard]] RfbenchSignalSourceSettings source(double level_dbm, bool output_on) {
  auto settings = rfbench::make_source_settings();
  settings.fields = RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  settings.level_dbm = level_dbm;
  settings.output_on = output_on;
  return settings;
}

/**
 * Reads how often the simulated outputs were switched off.
 *
 * @param control the simulated instrument
 *
 * @return sim.outputs_off_count
 */
[[nodiscard]] std::int64_t sim_outputs_off(InstrumentControl &control) {
  auto [done, value] = promised<rfbench::Value>();
  control.device_settings()->get(0, "sim.outputs_off_count", std::move(done));
  auto const read = value.get();
  EXPECT_TRUE(read.has_value()) << read.error().message;
  return read.has_value() ? read->integer : 0;
}

/**
 * Switches the simulated output on as the controller.
 *
 * @param control the simulated instrument
 * @param client the controller
 */
void switch_sim_output_on(InstrumentControl &control, ClientId client) {
  auto [done, applied] = promised<RfbenchSignalSourceSettings>();
  control.signal_source()->configure(client, source(-30.0, true), std::move(done));
  auto const result = applied.get();
  ASSERT_TRUE(result.has_value()) << result.error().message;
}

} // namespace

// The level the request wants when it switches the output on.
class SafetyLimitRefusal : public ::testing::TestWithParam<double> {};

TEST_P(SafetyLimitRefusal, RefusesSwitchingTheOutputOnAboveTheLimit) {
  auto control = open("sim:spectrum");
  auto [done, applied] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(0, source(GetParam(), true), std::move(done));
  auto const result = applied.get();
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, rfbench::safety_limit_status);
  EXPECT_EQ(result.error().field, RFBENCH_SOURCE_LEVEL);
  auto [read_done, read] = promised<rfbench::Value>();
  control->device_settings()->get(0, "sim.output_on", std::move(read_done));
  EXPECT_FALSE(read.get()->boolean) << "the driver never saw the change";
}

// a level above the engine's -10 dBm default, and NaN, which no comparison passes
INSTANTIATE_TEST_SUITE_P(Levels, SafetyLimitRefusal, ::testing::Values(5.0, std::numeric_limits<double>::quiet_NaN()));

TEST(Safety, RefusesSwitchingTheOutputOnAtAnUnreadableLevel) {
  auto control = open("safety:unknown");
  auto request = rfbench::make_source_settings();
  request.fields = RFBENCH_SOURCE_OUTPUT;
  request.output_on = true;
  auto [done, applied] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(0, request, std::move(done));
  auto const result = applied.get();
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, rfbench::safety_limit_status);
  EXPECT_EQ(fake.source_configures, 0);
}

TEST(Safety, AnAppliedLevelAboveTheLimitSwitchesTheOutputOffAndFails) {
  auto control = open("safety:over");
  auto [done, applied] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(0, source(-30.0, true), std::move(done));
  auto const result = applied.get();
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, rfbench::safety_limit_status);
  EXPECT_EQ(fake.source_configures, 1);
  EXPECT_GE(fake.outputs_off_calls, 1);
  EXPECT_FALSE(fake.output_on);
}

/**
 * Queues a device setting change and waits for the answer.
 *
 * @param control the instrument
 * @param name the setting's name
 * @param value the new value
 *
 * @return the value the device took, or the refusal
 */
[[nodiscard]] std::expected<rfbench::Value, rfbench::Error> set_via_control(InstrumentControl &control, std::string name, rfbench::Value value) {
  auto [done, applied] = promised<rfbench::Value>();
  control.device_settings()->set(0, std::move(name), std::move(value), std::move(done));
  return applied.get();
}

TEST(Safety, RefusesSwitchingAnOutputSettingOnAtAnOverLimitLevel) {
  auto control = open("safety:hot");
  auto const result = set_via_control(*control, "safety.output", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, rfbench::safety_limit_status);
  EXPECT_EQ(fake.settings_sets, 0) << "the refusal does not reach the driver";
}

TEST(Safety, RefusesSwitchingAnOutputSettingOnAtAnUnreadableLevel) {
  auto control = open("safety:unknown");
  auto const result = set_via_control(*control, "safety.output", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, rfbench::safety_limit_status);
  EXPECT_EQ(fake.settings_sets, 0);
}

TEST(Safety, SwitchingAnOutputSettingOffNeedsNoLevel) {
  auto control = open("safety:unknown");
  auto const result = set_via_control(*control, "safety.output", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = false});
  EXPECT_TRUE(result.has_value()) << result.error().message;
  EXPECT_EQ(fake.settings_sets, 1);
}

// The value of an OUTPUT number setting above the engine's -10 dBm limit, and NaN, which no comparison passes.
class SafetyLimitSetting : public ::testing::TestWithParam<double> {};

TEST_P(SafetyLimitSetting, RefusesAnOutputLevelSettingAboveTheLimit) {
  auto control = open("safety:plain");
  auto const result = set_via_control(*control, "safety.output_level_dbm", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = GetParam()});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, rfbench::safety_limit_status);
  EXPECT_EQ(fake.settings_sets, 0) << "the driver never saw the change";
}

// the number a level may not be, above the limit and unknown
INSTANTIATE_TEST_SUITE_P(Values, SafetyLimitSetting, ::testing::Values(5.0, std::numeric_limits<double>::quiet_NaN()));

TEST(Safety, AnAppliedOutputSettingOverTheLimitSwitchesTheOutputsOff) {
  auto control = open("safety:rises");
  auto const result = set_via_control(*control, "safety.output", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, rfbench::safety_limit_status);
  EXPECT_EQ(fake.settings_sets, 1) << "the driver took the switch, its over-limit level is what failed the request";
  EXPECT_GE(fake.outputs_off_calls, 1);
  EXPECT_FALSE(fake.output_on);
}

TEST(Safety, AnUnflaggedSettingChangesAtAnUnreadableLevel) {
  auto control = open("safety:unknown");
  auto const result = set_via_control(*control, "safety.plain", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true});
  EXPECT_TRUE(result.has_value()) << "the safety rules touch only settings flagged as outputs";
}

TEST(Safety, OutputsGoOffAtAModeSwitch) {
  auto control = open("safety:plain");
  auto [done, applied] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(0, source(-30.0, true), std::move(done));
  ASSERT_TRUE(applied.get().has_value());
  ASSERT_TRUE(fake.output_on.load());
  int const before = fake.outputs_off_calls;
  auto const switched = set_via_control(*control, "safety.mode_switch", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true});
  EXPECT_TRUE(switched.has_value()) << switched.error().message;
  EXPECT_GT(fake.outputs_off_calls, before) << "the engine switched the outputs off when the driver reported the mode switch";
  auto [check_done, state] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->settings(0, std::move(check_done));
  EXPECT_FALSE(state.get()->output_on);
}

TEST(Safety, AConfigureThatSwitchesModesAndSwitchesTheOutputOnKeepsItOn) {
  auto control = open("safety:modes");
  auto [done, applied] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(0, source(-30.0, true), std::move(done));
  auto const result = applied.get();
  ASSERT_TRUE(result.has_value()) << result.error().message;
  EXPECT_TRUE(fake.output_on) << "the mode switch of the configure that asked the output on at a safe level keeps it";
  EXPECT_EQ(fake.outputs_off_calls, 0) << "the engine switched nothing off during that configure";
}

TEST(Safety, AFailedAskForTheOutputAtAModeSwitchStillSwitchesTheOutputsOff) {
  auto control = open("safety:modefail");
  auto [done, applied] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(0, source(-30.0, true), std::move(done));
  auto const result = applied.get();
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, RFBENCH_ERROR_DEVICE);
  EXPECT_GE(fake.outputs_off_calls, 1) << "the mode switch of a failed call verified nothing and takes the outputs with it";
  EXPECT_FALSE(fake.output_on);
}

TEST(Safety, AOutputAskedOnByASettingSurvivesItsModeSwitch) {
  auto control = open("safety:modes");
  auto const result = set_via_control(*control, "safety.output", rfbench::Value{.type = RFBENCH_VALUE_BOOL, .boolean = true});
  EXPECT_TRUE(result.has_value()) << result.error().message;
  EXPECT_TRUE(fake.output_on);
  EXPECT_EQ(fake.outputs_off_calls, 0);
}

TEST(Safety, OnlyTheControllerMayChangeTheInstrument) {
  auto control = open("safety:plain");
  ASSERT_TRUE(control->take(1, false).has_value());
  auto [done, applied] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(2, source(-30.0, true), std::move(done));
  auto const result = applied.get();
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().status, rfbench::not_controller_status);
  EXPECT_EQ(fake.source_configures, 0) << "the refusal does not reach the driver";
}

TEST(Safety, TakeIsExclusiveAndAForcedTakeoverRaisesTheEpoch) {
  auto control = open("safety:plain");
  auto const first = control->take(1, false);
  ASSERT_TRUE(first.has_value()) << first.error().message;
  auto const again = control->take(1, false);
  ASSERT_TRUE(again.has_value()) << again.error().message;
  EXPECT_EQ(*again, *first) << "the owner re-taking changes nothing";
  auto const refused = control->take(2, false);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().status, RFBENCH_ERROR_IN_USE);
  auto const second = control->take(2, true);
  ASSERT_TRUE(second.has_value()) << second.error().message;
  EXPECT_GT(*second, *first);
  EXPECT_EQ(control->epoch(), *second);
}

TEST(Safety, ReleaseLeavesTheInstrumentToTheNextClient) {
  auto control = open("safety:plain");
  ASSERT_TRUE(control->take(1, false).has_value());
  control->release(1);
  auto [done, applied] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(2, source(-30.0, true), std::move(done));
  auto const result = applied.get();
  ASSERT_TRUE(result.has_value()) << result.error().message;
  EXPECT_EQ(fake.source_configures, 1);
}

TEST(Safety, OutputsGoOffAtRelease) {
  auto control = open("sim:spectrum");
  ASSERT_TRUE(control->take(1, false).has_value());
  switch_sim_output_on(*control, 1);
  std::int64_t const before = sim_outputs_off(*control);
  control->release(1);
  EXPECT_GT(sim_outputs_off(*control), before);
}

TEST(Safety, OutputsGoOffAtTakeover) {
  auto control = open("sim:spectrum");
  ASSERT_TRUE(control->take(1, false).has_value());
  switch_sim_output_on(*control, 1);
  std::int64_t const before = sim_outputs_off(*control);
  ASSERT_TRUE(control->take(2, true).has_value());
  EXPECT_GT(sim_outputs_off(*control), before);
}

TEST(Safety, OutputsGoOffAtClose) {
  auto control = open("safety:plain");
  ASSERT_TRUE(control->take(1, false).has_value());
  auto [done, applied] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(1, source(-30.0, true), std::move(done));
  ASSERT_TRUE(applied.get().has_value());
  ASSERT_TRUE(fake.output_on.load()) << "the output is on before close";
  control.reset();
  EXPECT_TRUE(fake.off_when_closed.load()) << "close switched the outputs off before the driver closed the instrument";
}

TEST(Safety, AReleaseFailsAQueuedChangeWithoutTouchingTheDriver) {
  auto control = open("safety:gate");
  ASSERT_TRUE(control->take(1, false).has_value());
  auto [first_done, first] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(1, source(-30.0, true), std::move(first_done)); // it blocks in the driver
  ASSERT_TRUE(eventually([&] { return fake.in_gate.load(); }));
  auto [second_done, second] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(1, source(-40.0, false), std::move(second_done)); // it queues behind the blocked change
  control->release(1);                                                                  // it raises the epoch under the queued change
  fake.gate_open = true;
  EXPECT_TRUE(first.get().has_value());
  auto const queued = second.get();
  ASSERT_FALSE(queued.has_value());
  EXPECT_EQ(queued.error().status, rfbench::not_controller_status);
  EXPECT_EQ(fake.source_configures, 1) << "the refused change never reaches the driver";
}

TEST(Safety, AForcedTakeoverFailsAQueuedChangeWithoutTouchingTheDriver) {
  auto control = open("safety:gate");
  auto const old_epoch = control->take(1, false);
  ASSERT_TRUE(old_epoch.has_value()) << old_epoch.error().message;
  auto [first_done, first] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(1, source(-30.0, true), std::move(first_done)); // it blocks in the driver
  ASSERT_TRUE(eventually([&] { return fake.in_gate.load(); }));
  auto [second_done, second] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->configure(1, source(-40.0, false), std::move(second_done)); // it queues behind the blocked change
  auto const taken = control->take(2, true);
  ASSERT_TRUE(taken.has_value()) << taken.error().message;
  fake.gate_open = true;
  auto const running = first.get();
  ASSERT_TRUE(running.has_value()) << running.error().message;
  auto const queued = second.get();
  ASSERT_FALSE(queued.has_value());
  EXPECT_EQ(queued.error().status, rfbench::not_controller_status) << "the old controller's queued change never runs";
  EXPECT_EQ(fake.source_configures, 1) << "the refused change never reaches the driver";
  auto [check_done, check] = promised<RfbenchSignalSourceSettings>();
  control->signal_source()->settings(2, std::move(check_done)); // it queues behind the outputs-off of the takeover, so its answer shows the end state
  auto const state = check.get();
  ASSERT_TRUE(state.has_value()) << state.error().message;
  EXPECT_GE(fake.outputs_off_calls, 1);
  EXPECT_FALSE(state->output_on) << "the outputs went off before any request of the new epoch";
}
