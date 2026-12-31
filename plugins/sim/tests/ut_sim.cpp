#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "sim_test.hpp"

#include "rfbench/device/clock.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/plugins/sim/sim_device.hpp"
#include "rfbench/test_support/quiet_host.hpp"
#include "rfbench/test_support/runner_recorder.hpp"

namespace {

using namespace sim_test;

Call<Values> post_read(DeviceRunner &runner, std::vector<Id> ids) {
  return Call<Values>{
      [&](auto done) { runner.read(std::move(ids), [done = std::move(done)](Result<Values> result) mutable { done(std::move(result)); }); }};
}

std::optional<std::string> id_in(Schema const &schema, std::string_view id) {
  for(auto const &parameter : schema.parameters) {
    if(parameter.id == id) {
      return parameter.id;
    }
  }
  return std::nullopt;
}

TEST_F(Sim, ASimAnalyzerCoercesRbwToTheNearestAllowedValue) {
  // The simulator takes the nearest value on a log scale.
  struct RbwCase {
    double wanted;
    double expected;
  };
  static constexpr std::array<RbwCase, 6> cases = {
      RbwCase{.wanted = 4000, .expected = 3000}, RbwCase{.wanted = 6000, .expected = 10000}, RbwCase{.wanted = 700, .expected = 1000},
      RbwCase{.wanted = 2000, .expected = 3000}, RbwCase{.wanted = 1, .expected = 10},       RbwCase{.wanted = 1e9, .expected = 3e6},
  };
  for(std::size_t index = 0; index < std::size(cases); ++index) {
    SCOPED_TRACE("request " + std::to_string(cases[index].wanted));
    auto write = post_write(*runner, {{Id{"rbw"}, Value{cases[index].wanted}}});
    auto const result = write.finish();
    ASSERT_TRUE(result.has_value());
    ASSERT_TRUE(result->has_value());
    ASSERT_EQ((*result)->results.size(), 1U);
    EXPECT_EQ((*result)->results[0].outcome, Outcome::coerced);
    EXPECT_DOUBLE_EQ(real_value((*result)->results[0].value), cases[index].expected);
    EXPECT_EQ((*result)->settings_sequence, index + 2); // every shaping change moves the sequence once
    if(index == 0) {                                    // only the first write also flips the auto switch
      auto const changed_auto = value_of((*result)->changed, "rbw.auto");
      ASSERT_TRUE(changed_auto.has_value());
      EXPECT_FALSE(bool_value(*changed_auto));
    }
    auto read = post_read(*runner, {Id{"rbw"}});
    auto const back = read.finish();
    ASSERT_TRUE(back.has_value() && back->has_value());
    ASSERT_EQ(back->value().size(), 1U);
    EXPECT_DOUBLE_EQ(real_value(back->value()[0].second), cases[index].expected);
  }
  auto auto_read = post_read(*runner, {Id{"rbw.auto"}});
  auto const auto_back = auto_read.finish();
  ASSERT_TRUE(auto_back.has_value() && auto_back->has_value());
  ASSERT_EQ(auto_back->value().size(), 1U);
  EXPECT_FALSE(bool_value(auto_back->value()[0].second));
}

TEST_F(Sim, AWriteOfSweepTimeTurnsItsAutoSwitchOff) {
  auto write = post_write(*runner, {{Id{"sweep_time"}, Value{3.0}}});
  ASSERT_TRUE(post_ok(write.finish(), "set the sweep time"));
  auto read = post_read(*runner, {Id{"sweep_time.auto"}});
  auto const back = read.finish();
  ASSERT_TRUE(back.has_value() && back->has_value());
  ASSERT_EQ(back->value().size(), 1U);
  EXPECT_FALSE(bool_value(back->value()[0].second));
}

TEST_F(Sim, ASimRefusesAnActionItDoesNotHaveAsAnInvalidArgument) {
  auto const refused = [&](char const *action) {
    auto call = post_run(*runner, action, {});
    auto const answer = call.finish();
    return answer.has_value() && !answer.value().has_value() && answer.value().error().code == Code::invalid_argument;
  };
  EXPECT_TRUE(refused("banana"));
  auto write = post_write(*runner, {{Id{"mode"}, Value{std::string{"generator"}}}});
  ASSERT_TRUE(post_ok(write.finish(), "generator mode"));
  EXPECT_TRUE(refused("single_sweep"));
}

TEST_F(Sim, ASimModeChangeChangesTheSchema) {
  auto write = post_write(*runner, {{Id{"mode"}, Value{std::string{"generator"}}}});
  auto const result = write.finish();
  ASSERT_TRUE(result.has_value() && result->has_value());
  EXPECT_TRUE((*result)->schema_changed);
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("schema") >= 2; }));
  auto const generator_schema = recorder.of("schema")[1].schema.value();
  EXPECT_TRUE(generator_schema.streams.empty()); // the generator has no stream
  EXPECT_TRUE(id_in(generator_schema, "generator.frequency").has_value());
  EXPECT_FALSE(id_in(generator_schema, "sweep.start").has_value());
  EXPECT_LT(recorder.index_of("schema", 1), recorder.index_of("values", 0)); // the schema event comes before the values
  auto write_iq = post_write(*runner, {{Id{"mode"}, Value{std::string{"iq"}}}});
  ASSERT_TRUE(post_ok(write_iq.finish(), "change to iq"));
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("schema") >= 3; }));
  auto const iq_schema = recorder.of("schema")[2].schema.value();
  ASSERT_EQ(iq_schema.streams.size(), 1U);
  EXPECT_EQ(iq_schema.streams[0].id, "rx");
  EXPECT_EQ(iq_schema.streams[0].kind, StreamKind::iq);
  ASSERT_EQ(iq_schema.streams[0].channels.size(), 1U);
  EXPECT_EQ(iq_schema.streams[0].channels[0], "rx[1]");
  EXPECT_TRUE(id_in(iq_schema, "iq.center").has_value());
  EXPECT_FALSE(id_in(iq_schema, "generator.frequency").has_value());
}

TEST_F(Sim, ASimWriteRejectsNonFiniteValues) {
  double const inf = std::numeric_limits<double>::infinity();
  double const nan = std::numeric_limits<double>::quiet_NaN();
  auto write = post_write(*runner, {{Id{"sweep.start"}, Value{nan}},   // real path
                                    {Id{"sweep.points"}, Value{inf}},  // integer path (a double that is not finite)
                                    {Id{"rbw"}, Value{inf}},           // real with coercion
                                    {Id{"tone.level"}, Value{-inf}}}); // real, unbounded
  auto const result = write.finish();
  ASSERT_TRUE(result.has_value() && result->has_value());
  ASSERT_EQ((*result)->results.size(), 4U);
  for(auto const &entry : (*result)->results) {
    EXPECT_EQ(entry.outcome, Outcome::rejected) << entry.id;
  }
  EXPECT_EQ((*result)->changed.size(), 0U);
  EXPECT_EQ((*result)->settings_sequence, 1U);
}

TEST(SimDriverTest, ADriverDiscoversTheAnalyzerWithItsIdentityAndInUseFlag) {
  SimDriver driver;
  EXPECT_EQ(driver.name(), "sim");
  DiscoveryContext context;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 3U);
  EXPECT_EQ(found[0].address, "sim:analyzer");
  EXPECT_EQ(found[0].label, "Simulated analyzer");
  EXPECT_EQ(found[0].serial, "sim-1");
  EXPECT_FALSE(found[0].in_use);
  EXPECT_EQ(found[1].address, "sim:vna");
  EXPECT_EQ(found[1].label, "Simulated network analyzer");
  EXPECT_EQ(found[1].serial, "sim-vna-1");
  EXPECT_FALSE(found[1].in_use);
  EXPECT_EQ(found[2].address, "sim:receiver");
  context.open = {std::string{"sim:analyzer?speed=5"}}; // the address is open with options: still the same device
  auto const again = driver.discover(context);
  ASSERT_EQ(again.size(), 3U);
  EXPECT_TRUE(again[0].in_use);
  EXPECT_FALSE(again[1].in_use);
}

TEST(SimDriverTest, ADriverOpenReadsTheAddressOptionsAndRejectsBadOnes) {
  SimDriver driver;
  rfbench::test_support::QuietHost host{{}};
  rfbench::device::SilentProgress progress;
  EXPECT_TRUE(driver.open("sim:analyzer", host, progress).has_value());
  EXPECT_TRUE(driver.open("sim:analyzer?speed=1000&seed=3&disconnect_after=5&fail_open=1", host, progress).has_value());
  auto const reject = [&](std::string_view address) {
    auto const result = driver.open(address, host, progress);
    ASSERT_FALSE(result.has_value()) << address;
    EXPECT_EQ(result.error().code, Code::invalid_argument) << address;
  };
  reject("sim:not_the_analyzer");
  reject("sim:analyzer?speed=abc");
  reject("sim:analyzer?speed=0");
  reject("sim:analyzer?fail_open=2");
  reject("sim:analyzer?seed=x");
  reject("sim:analyzer?disconnect_after=x");
  reject("sim:analyzer?sped=1000"); // a typo in an option name is refused, not ignored
  EXPECT_TRUE(driver.open("sim:vna?calibrated=1&speed=10", host, progress).has_value());
  reject("sim:vna?calibrated=2");
  reject("sim:analyzer?speed=nan");
  reject("sim:analyzer?speed=1e-300");
  reject("sim:analyzer?cable=yes");
  reject("sim:vna?rx_channels=2"); // another device's
  reject("sim:vna?ecal=15");
  reject("sim:ecal?line=true");
}

TEST_F(Sim, ASimModuleKeepsThroughsInPairsAndKnowsItsIds) {
  auto const module = make_sim_ecal({});
  rfbench::device::SilentProgress progress;
  auto const standards = [&] {
    auto const values = module->read(std::vector<Id>{"port[1].standard", "port[2].standard", "port[3].standard", "port[4].standard"}, progress);
    std::vector<std::string> out;
    for(auto const &[id, value] : values.value_or(Values{})) {
      out.push_back(std::get<std::string>(value));
    }
    return out;
  };
  ASSERT_TRUE(module->write({{"port[2].standard", Value{std::string{"through3"}}}}, progress).has_value());
  EXPECT_EQ(standards(), (std::vector<std::string>{"none", "through3", "through2", "none"}));
  auto const report =
      module->write({{"port[1].standard", Value{std::string{"through3"}}}, {"port[4].standard", Value{std::string{"none"}}}}, progress);
  EXPECT_EQ(standards(), (std::vector<std::string>{"through3", "none", "through1", "none"}));
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report->changed.size(), 3U) << "port 4 did not change";
  EXPECT_FALSE(module->read(std::vector<Id>{"nothing"}, progress).has_value());
  auto const refused = module->write({{"nothing", Value{1.0}}}, progress);
  ASSERT_TRUE(refused.has_value());
  EXPECT_TRUE(std::holds_alternative<std::monostate>(refused->results.at(0).value));
  ASSERT_TRUE(module->write({{"port[1].standard", Value{std::string{"none"}}}}, progress).has_value());
}

TEST(SimDriverTest, ADriverFailOpenMakesOnlyTheFirstReadFail) {
  SimDriver driver;
  rfbench::test_support::QuietHost host{{}};
  rfbench::device::SilentProgress progress;
  auto const device = driver.open("sim:analyzer?fail_open=1", host, progress);
  ASSERT_TRUE(device.has_value());
  auto const first = (*device)->read({}, progress);
  ASSERT_FALSE(first.has_value());
  EXPECT_EQ(first.error().code, Code::io_error);
  auto const second = (*device)->read({}, progress);
  EXPECT_TRUE(second.has_value()); // only the first read fails
  EXPECT_EQ(second->size(), 29U);  // the analyzer's readable values
}

TEST(SimDriverTest, ACabledGeneratorAtZeroHertzIsNotHeard) {
  ManualClock clock;
  SimOptions options;
  options.cable = true;
  auto generator = make_sim_analyzer(clock, options);
  auto receiver = make_sim_analyzer(clock, options);
  rfbench::device::SilentProgress progress;
  ASSERT_TRUE(generator->write({{Id{"mode"}, Value{std::string{"generator"}}}}, progress).has_value());
  ASSERT_TRUE(generator->write({{Id{"generator.frequency"}, Value{0.0}}, {Id{"generator.output"}, Value{true}}}, progress).has_value());
  ASSERT_TRUE(receiver->write({{Id{"mode"}, Value{std::string{"iq"}}}}, progress).has_value());
  StopOnFirstFrameSink sink;
  bool overload = true;
  sink.on_frame = [&](Frame const &frame) { overload = frame.overload; };
  std::thread advancer([&] {
    std::this_thread::sleep_for(30ms);
    clock.advance(1s);
  });
  auto const acquired = receiver->acquire(sink);
  advancer.join();
  ASSERT_TRUE(acquired.has_value());
  EXPECT_FALSE(overload);
}

TEST_F(Sim, ASimAutoSweepTimeFollowsSpanAndRbw) {
  auto const start_values = recorder.of("schema")[0].values;
  EXPECT_NEAR(real_value(value_of(start_values, "sweep_time").value()), 2.0 * 20e6 / (30e3 * 30e3), 1e-9); // the default window

  auto write = post_write(
      *runner, {{Id{"continuous"}, Value{false}}, {Id{"rbw"}, Value{1000.0}}, {Id{"sweep.start"}, Value{0.0}}, {Id{"sweep.stop"}, Value{1e6}}});
  ASSERT_TRUE(post_ok(write.finish(), "fix 1 kHz RBW over a 1 MHz span"));
  auto read = post_read(*runner, {Id{"sweep_time"}});
  auto const value = read.finish();
  ASSERT_TRUE(value.has_value() && value->has_value());
  EXPECT_NEAR(real_value(value->value()[0].second), 2.0, 1e-9); // 2 * 1e6 / 1000^2 = 2 s

  auto widen = post_write(*runner, {{Id{"sweep.stop"}, Value{1e9}}}); // 1 GHz span at RBW 1 kHz wants 2000 s
  ASSERT_TRUE(post_ok(widen.finish(), "widen the span to 1 GHz"));
  auto read2 = post_read(*runner, {Id{"sweep_time"}});
  auto const value2 = read2.finish();
  ASSERT_TRUE(value2.has_value() && value2->has_value());
  EXPECT_NEAR(real_value(value2->value()[0].second), 600.0, 1e-9);
}

TEST_F(Sim, ASimWriteOfRbwReportsTheNoiseFloorItMoves) {
  // -174 + 10 log10(RBW * ENBW) + 10 dB noise figure
  auto const floor_at = [](double rbw_hz) { return -174.0 + (10.0 * std::log10(rbw_hz * 1.065)) + 10.0; };
  // The default RBW is 30 kHz (auto: the 20 MHz span over 500).
  auto write = post_write(*runner, {{Id{"rbw"}, Value{1000.0}}});
  auto const result = write.finish();
  ASSERT_TRUE(result.has_value() && result->has_value());
  auto const floor = value_of((*result)->changed, "noise_floor");
  ASSERT_TRUE(floor.has_value()) << "the RBW write did not report the noise floor it moved";
  EXPECT_NEAR(real_value(*floor), floor_at(1000.0), 1e-9);
  EXPECT_NE(real_value(*floor), floor_at(30e3)) << "the reported floor is the one the old RBW gave";
}

TEST_F(Sim, ASimWriteThatClampsTheWindowReportsTheReadBackValue) {
  // With the default 20 MHz span the stop would be at 6.01 GHz, past the tuning range.
  auto write = post_write(*runner, {{Id{"sweep.center"}, Value{6e9}}});
  auto const result = write.finish();
  ASSERT_TRUE(result.has_value() && result->has_value());
  ASSERT_EQ((*result)->results.size(), 1U);
  EXPECT_EQ((*result)->results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real_value((*result)->results[0].value), 5.99e9);
  auto const back_center = value_of((*result)->changed, "sweep.center");
  ASSERT_TRUE(back_center.has_value());
  EXPECT_DOUBLE_EQ(real_value(*back_center), 5.99e9);
  auto within = post_write(*runner, {{Id{"sweep.center"}, Value{1e9}}});
  auto const applied = within.finish();
  ASSERT_TRUE(applied.has_value() && applied->has_value());
  EXPECT_EQ((*applied)->results[0].outcome, Outcome::applied);
}

TEST_F(Sim, ARejectedEntryCarriesTheHeldValueAndTheSharedReason) {
  auto write = post_write(*runner, {{Id{"noise_floor"}, Value{0.0}}, {Id{"no.such"}, Value{true}}, {Id{"sweep.points"}, Value{201.0}}});
  auto const result = write.finish();
  ASSERT_TRUE(post_ok(result, "three refused entries"));
  auto const &results = result.value().value().results;
  ASSERT_EQ(results.size(), 3U);
  EXPECT_EQ(results[0].message, "read-only");
  EXPECT_LT(real_value(results[0].value), 0) << "the noise floor the device holds";
  EXPECT_EQ(results[1].message, "unknown parameter");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(results[1].value));
  EXPECT_EQ(results[2].message, "an integer is required");
  EXPECT_EQ(std::get<std::int64_t>(results[2].value), 1001) << "the points the device holds";
}

TEST_F(Sim, ASimWindowWithStartAboveStopIsCoerced) {
  auto zero = post_write(*runner, {{Id{"sweep.start"}, Value{100e6}}, {Id{"sweep.stop"}, Value{100e6}}});
  auto const zero_result = zero.finish();
  ASSERT_TRUE(post_ok(zero_result, "the zero-span window"));
  for(auto const &res : zero_result.value().value().results) {
    EXPECT_EQ(res.outcome, Outcome::applied) << res.id;
  }

  // The written edge wins, the other moves to it; the sim's smallest span is 0.
  auto write = post_write(*runner, {{Id{"sweep.start"}, Value{200e6}}, {Id{"sweep.stop"}, Value{100e6}}});
  auto const result = write.finish();
  ASSERT_TRUE(post_ok(result, "the start-above-stop window"));
  ASSERT_EQ(result.value().value().results.size(), 2U);
  for(auto const &res : result.value().value().results) {
    EXPECT_EQ(res.outcome, Outcome::coerced) << res.id;
    EXPECT_FALSE(res.message.empty()) << res.id;
    EXPECT_DOUBLE_EQ(real_value(res.value), 100e6) << res.id;
  }
  auto read = post_read(*runner, {Id{"sweep.start"}, Id{"sweep.stop"}});
  auto const back = read.finish();
  ASSERT_TRUE(post_ok(back, "read the window"));
  EXPECT_DOUBLE_EQ(real_value(back.value().value()[0].second), 100e6);
  EXPECT_DOUBLE_EQ(real_value(back.value().value()[1].second), 100e6);

  auto stop_below = post_write(*runner, {{Id{"sweep.stop"}, Value{80e6}}});
  auto const stop_result = stop_below.finish();
  ASSERT_TRUE(post_ok(stop_result, "the stop-below-start window"));
  EXPECT_EQ(stop_result.value().value().results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real_value(stop_result.value().value().results[0].value), 80e6);
  auto final_read = post_read(*runner, {Id{"sweep.start"}, Id{"sweep.stop"}});
  auto const final_back = final_read.finish();
  ASSERT_TRUE(post_ok(final_back, "read the collapsed window"));
  EXPECT_DOUBLE_EQ(real_value(final_back.value().value()[0].second), 80e6);
  EXPECT_DOUBLE_EQ(real_value(final_back.value().value()[1].second), 80e6);

  // The start collapses the window for a moment, the stop lands as written, both apply.
  auto moved = post_write(*runner, {{Id{"sweep.start"}, Value{300e6}}, {Id{"sweep.stop"}, Value{400e6}}});
  auto const moved_result = moved.finish();
  ASSERT_TRUE(post_ok(moved_result, "the moved window"));
  for(auto const &res : moved_result.value().value().results) {
    EXPECT_EQ(res.outcome, Outcome::applied) << res.id;
  }
}

TEST_F(Sim, ASimNegativeSpanRejectsEveryWindowEntry) {
  // There is no written edge to keep: every window entry of the write is rejected.
  auto alone = post_write(*runner, {{Id{"sweep.span"}, Value{-2e6}}});
  auto const alone_result = alone.finish();
  ASSERT_TRUE(post_ok(alone_result, "the negative span"));
  ASSERT_EQ(alone_result.value().value().results.size(), 1U);
  EXPECT_EQ(alone_result.value().value().results[0].outcome, Outcome::rejected);
  EXPECT_EQ(alone_result.value().value().results[0].message, "the window must end above its start");

  auto mixed = post_write(*runner, {{Id{"sweep.start"}, Value{100e6}}, {Id{"sweep.span"}, Value{-2e6}}});
  auto const mixed_result = mixed.finish();
  ASSERT_TRUE(post_ok(mixed_result, "the edge and the negative span"));
  ASSERT_EQ(mixed_result.value().value().results.size(), 2U);
  for(auto const &res : mixed_result.value().value().results) {
    EXPECT_EQ(res.outcome, Outcome::rejected) << res.id;
    EXPECT_EQ(res.message, "the window must end above its start") << res.id;
  }
  EXPECT_TRUE(mixed_result.value().value().changed.empty()) << "nothing moved";
  auto read = post_read(*runner, {Id{"sweep.start"}, Id{"sweep.stop"}});
  auto const back = read.finish();
  ASSERT_TRUE(post_ok(back, "read the window"));
  EXPECT_DOUBLE_EQ(real_value(back.value().value()[0].second), 88e6);
  EXPECT_DOUBLE_EQ(real_value(back.value().value()[1].second), 108e6);
}

TEST_F(Sim, ASimEdgeWrittenTwiceAboveTheStopLeavesNoInvertedWindow) {
  auto write = post_write(*runner, {{Id{"sweep.start"}, Value{2e9}}, {Id{"sweep.start"}, Value{1e9}}});
  ASSERT_TRUE(post_ok(write.finish(), "both edges"));
  auto read = post_read(*runner, {Id{"sweep.start"}, Id{"sweep.stop"}});
  auto const back = read.finish();
  ASSERT_TRUE(post_ok(back, "read the window"));
  EXPECT_DOUBLE_EQ(real_value(back.value().value()[0].second), 1e9);
  EXPECT_DOUBLE_EQ(real_value(back.value().value()[1].second), 2e9);
}

TEST_F(Sim, ASimRefLevelAndDisplayRangeArePluginSideValues) {
  auto read = post_read(*runner, {Id{"ref_level"}, Id{"display.range"}});
  auto const defaults = read.finish();
  ASSERT_TRUE(post_ok(defaults, "read the display values"));
  EXPECT_DOUBLE_EQ(real_value(defaults.value().value()[0].second), -20);
  EXPECT_DOUBLE_EQ(real_value(defaults.value().value()[1].second), 100);

  auto write = post_write(*runner, {{Id{"ref_level"}, Value{0.0}}, {Id{"display.range"}, Value{150.0}}});
  auto const result = write.finish();
  ASSERT_TRUE(post_ok(result, "the display values"));
  for(auto const &res : result.value().value().results) {
    EXPECT_EQ(res.outcome, Outcome::applied) << res.id;
  }
  EXPECT_EQ(result.value().value().settings_sequence, 2U); // ref_level is in the frames, display.range is not
  auto back = post_read(*runner, {Id{"ref_level"}, Id{"display.range"}});
  auto const values = back.finish();
  ASSERT_TRUE(post_ok(values, "read the display values back"));
  EXPECT_DOUBLE_EQ(real_value(values.value().value()[0].second), 0);
  EXPECT_DOUBLE_EQ(real_value(values.value().value()[1].second), 150);

  auto outside = post_write(*runner, {{Id{"display.range"}, Value{201.0}}});
  auto const outside_result = outside.finish();
  ASSERT_TRUE(post_ok(outside_result, "the display.range outside the range"));
  EXPECT_EQ(outside_result.value().value().results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real_value(outside_result.value().value().results[0].value), 200.0);
  auto range_back = post_read(*runner, {Id{"display.range"}});
  auto const range_values = range_back.finish();
  ASSERT_TRUE(post_ok(range_values, "read the display.range back"));
  EXPECT_DOUBLE_EQ(real_value(range_values.value().value()[0].second), 200.0);
  auto any_number = post_write(*runner, {{Id{"ref_level"}, Value{-137.5}}});
  auto const any_result = any_number.finish();
  ASSERT_TRUE(post_ok(any_result, "any reference level"));
  EXPECT_EQ(any_result.value().value().results[0].outcome, Outcome::applied);
}

TEST_F(Sim, ASimCoercesNumbersOutsideTheirRanges) {
  auto sweep_time = post_write(*runner, {{Id{"sweep_time"}, Value{700.0}}});
  auto const st_result = sweep_time.finish();
  ASSERT_TRUE(post_ok(st_result, "the sweep_time outside the range"));
  EXPECT_EQ(st_result.value().value().results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real_value(st_result.value().value().results[0].value), 600.0);

  auto points = post_write(*runner, {{Id{"sweep.points"}, Value{std::int64_t{20000}}}});
  auto const pt_result = points.finish();
  ASSERT_TRUE(post_ok(pt_result, "the sweep.points outside the range"));
  EXPECT_EQ(pt_result.value().value().results[0].outcome, Outcome::coerced);
  EXPECT_EQ(std::get<std::int64_t>(pt_result.value().value().results[0].value), 10001);

  auto tone = post_write(*runner, {{Id{"tone.frequency"}, Value{7e9}}});
  auto const tone_result = tone.finish();
  ASSERT_TRUE(post_ok(tone_result, "the tone.frequency outside the range"));
  EXPECT_EQ(tone_result.value().value().results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real_value(tone_result.value().value().results[0].value), 6e9);

  // The clamped edge also inverts the window, so it collapses onto it.
  auto start = post_write(*runner, {{Id{"sweep.start"}, Value{7e9}}});
  auto const start_result = start.finish();
  ASSERT_TRUE(post_ok(start_result, "the sweep.start outside the range"));
  EXPECT_EQ(start_result.value().value().results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real_value(start_result.value().value().results[0].value), 6e9);

  auto back = post_read(*runner, {Id{"sweep_time"}, Id{"sweep.points"}, Id{"tone.frequency"}, Id{"sweep.start"}, Id{"sweep.stop"}});
  auto const values = back.finish();
  ASSERT_TRUE(post_ok(values, "read the coerced values back"));
  EXPECT_DOUBLE_EQ(real_value(value_of(values.value().value(), "sweep_time").value()), 600.0);
  EXPECT_EQ(std::get<std::int64_t>(value_of(values.value().value(), "sweep.points").value()), 10001);
  EXPECT_DOUBLE_EQ(real_value(value_of(values.value().value(), "tone.frequency").value()), 6e9);
  EXPECT_DOUBLE_EQ(real_value(value_of(values.value().value(), "sweep.start").value()), 6e9);
  EXPECT_DOUBLE_EQ(real_value(value_of(values.value().value(), "sweep.stop").value()), 6e9);
}

TEST_F(Sim, ASimUnitWriteChangesTheSchemaAndTheFrameUnit) {
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto const first = *frames()[0].frame;
  EXPECT_EQ(first.channels[0].unit, "dBm");
  EXPECT_EQ(string_value(value_of(first.provenance, "unit.power").value()), "dBm");
  auto const first_median = [&] {
    auto sorted = real_channel(first, 0);
    std::ranges::sort(sorted);
    return static_cast<double>(sorted[sorted.size() / 2]);
  }();

  auto write = post_write(*runner, {{Id{"unit.power"}, Value{std::string{"dBµV"}}}});
  auto const result = write.finish();
  ASSERT_TRUE(post_ok(result, "the unit write"));
  EXPECT_EQ(result.value().value().results[0].outcome, Outcome::applied);
  EXPECT_EQ(string_value(result.value().value().results[0].value), "dBµV");
  EXPECT_TRUE(result.value().value().schema_changed) << "a unit write is a schema change";
  auto const changed_unit = value_of(result.value().value().changed, "unit.power");
  ASSERT_TRUE(changed_unit.has_value());
  EXPECT_EQ(string_value(*changed_unit), "dBµV");
  auto const changed_ref = value_of(result.value().value().changed, "ref_level");
  ASSERT_TRUE(changed_ref.has_value()) << "the reference level converts with the unit";
  EXPECT_DOUBLE_EQ(real_value(*changed_ref), 86.99); // −20 dBm + 106.99
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("schema") >= 2; }));
  auto const schema = recorder.of("schema")[1].schema.value();
  for(auto const &parameter : schema.parameters) {
    if(parameter.id == "ref_level") {
      EXPECT_EQ(parameter.unit, "dBµV");
    } else if(parameter.id == "unit.power") {
      EXPECT_EQ(parameter.tag, "spectrum.level_unit");
      EXPECT_EQ(parameter.choices.size(), 5U);
    }
  }

  ASSERT_TRUE(collect_frames(2));
  auto const second = *frames()[1].frame;
  EXPECT_EQ(second.channels[0].unit, "dBµV");
  EXPECT_EQ(string_value(value_of(second.provenance, "unit.power").value()), "dBµV");
  EXPECT_GE(second.settings_sequence, 2U); // unit.power is shapes_data: the sequence rose with the write
  auto sorted = real_channel(second, 0);
  std::ranges::sort(sorted);
  EXPECT_NEAR(static_cast<double>(sorted[sorted.size() / 2]), first_median + 106.99, 2.0) << "the frame's numbers come in the selected unit";

  auto back = post_write(*runner, {{Id{"unit.power"}, Value{std::string{"dBm"}}}});
  auto const back_result = back.finish();
  ASSERT_TRUE(post_ok(back_result, "the unit back"));
  auto const back_ref = value_of(back_result.value().value().changed, "ref_level");
  ASSERT_TRUE(back_ref.has_value());
  EXPECT_DOUBLE_EQ(real_value(*back_ref), 86.99 - 106.99);
  ASSERT_TRUE(collect_frames(3));
  EXPECT_EQ(frames()[2].frame->channels[0].unit, "dBm");
}

TEST_F(Sim, ASimSelfTestCanBeCancelled) {
  auto promise = std::make_shared<std::promise<Result<Values>>>();
  auto future = promise->get_future();
  OperationId const operation = runner->run("self_test", {}, [promise](Result<Values> result) { promise->set_value(std::move(result)); });
  // The call may have started at any turned time.
  bool first_report = false;
  for(int step = 0; step < 60 && !first_report; ++step) {
    clock.advance(100ms);
    first_report = recorder.wait_for([&] { return recorder.count("progress") >= 1; }, 50ms);
  }
  ASSERT_TRUE(first_report) << "the self test reported no progress";
  auto const progress = recorder.last("progress");
  EXPECT_EQ(progress.value().number, operation);
  EXPECT_NEAR(real_value(value_of(progress.value().values, "f").value()), 0.1, 1e-9);
  runner->cancel(operation);
  ASSERT_EQ(future.wait_for(30s), std::future_status::ready);
  auto const result = future.get();
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::cancelled);
}

TEST_F(Sim, ASimSelfTestRunsToItsEndAndReportsPass) {
  auto self_test = post_run(*runner, "self_test", {}); // not const: finish() consumes the future
  ASSERT_TRUE(advance_until([&] { return recorder.count("progress") >= 10; }, std::chrono::seconds{6}));
  auto const result = self_test.finish();
  ASSERT_TRUE(post_ok(result, "the self test"));
  auto const reported = value_of(result.value().value(), "result");
  ASSERT_TRUE(reported.has_value());
  EXPECT_EQ(string_value(*reported), "pass");
  EXPECT_EQ(recorder.count("progress"), 10U); // progress every tenth of the five seconds
}

TEST_F(Sim, TheSimModuleLoads) {
  auto library = PluginLibrary::load(RFBENCH_UT_MODULE_SIM);
  ASSERT_TRUE(library.has_value()) << library.error().message;
  auto const found = (*library)->driver().discover(DiscoveryContext{});
  ASSERT_EQ(found.size(), 3U);
  EXPECT_EQ(found[0].address, "sim:analyzer");
}

TEST_F(Sim, ASimMaxInputLevelIsAReadOnlyConstant) {
  auto read = post_read(*runner, {Id{"max_input_level"}});
  auto const values = read.finish();
  ASSERT_TRUE(post_ok(values, "read the maximum input level"));
  EXPECT_DOUBLE_EQ(real_value(values.value().value()[0].second), 20.0);
  auto write = post_write(*runner, {{Id{"max_input_level"}, Value{5.0}}});
  auto const result = write.finish();
  ASSERT_TRUE(post_ok(result, "wrote the maximum input level"));
  EXPECT_EQ(result.value().value().results[0].outcome, Outcome::rejected);
}

TEST(SimSchema, ASettingIsOfferedOnlyWhereItDoesSomething) {
  SteadyClock const clock;
  SilentProgress progress;
  auto const offered = [&](SimOptions const &options, std::string const &mode) {
    auto const device = make_sim_analyzer(clock, options);
    EXPECT_TRUE(device->write({{Id{"mode"}, Value{mode}}}, progress).has_value());
    std::string names;
    for(auto const &parameter : device->schema().parameters) {
      for(std::string_view const id : {"tone.frequency", "tone.level", "noise_floor"}) {
        names += parameter.id == Id{std::string{id}} ? std::string{id} + " " : "";
      }
    }
    return names;
  };
  EXPECT_EQ(offered({}, "analyzer"), "tone.frequency tone.level noise_floor ");
  EXPECT_EQ(offered({}, "dpx"), "tone.frequency tone.level ");
  EXPECT_EQ(offered({}, "iq"), "tone.frequency tone.level ");
  EXPECT_EQ(offered({}, "generator"), "");
  EXPECT_EQ(offered({.cable = true}, "iq"), "");
}

TEST(SimSchema, TheLevelsHaveARange) {
  SteadyClock const clock;
  SilentProgress progress;
  auto const device = make_sim_analyzer(clock, {});
  for(auto const &[mode, id, limit] : {std::tuple{"analyzer", "tone.level", 50.0}, std::tuple{"generator", "generator.level", 10.0}}) {
    ASSERT_TRUE(device->write({{Id{"mode"}, Value{std::string{mode}}}}, progress).has_value());
    auto const report = device->write({{Id{id}, Value{1e300}}}, progress);
    ASSERT_TRUE(report.has_value());
    EXPECT_EQ(report->results.at(0).outcome, Outcome::coerced) << id;
    EXPECT_DOUBLE_EQ(std::get<double>(report->results.at(0).value), limit) << id;
  }
}

TEST_F(Sim, APairOfAWriteHoldsTheSameInEitherOrder) {
  auto const held = [](Values const &before, Values const &pair) {
    ManualClock const clock;
    SilentProgress progress;
    auto const device = make_sim_analyzer(clock, {});
    EXPECT_TRUE(device->write(before, progress).has_value());
    auto const report = device->write(pair, progress);
    EXPECT_TRUE(report.has_value());
    for(auto const &result : report->results) {
      EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
    }
    auto values = device->read({}, progress);
    EXPECT_TRUE(values.has_value());
    return *values;
  };
  auto const either = [&](Values const &before, Values const &pair) {
    auto const forward = held(before, pair);
    auto const back = held(before, {pair[1], pair[0]});
    for(auto const &[id, value] : forward) {
      EXPECT_TRUE(same_value(value, *find_value(back, id))) << id;
    }
  };
  either({}, {{"ref_level", 77.0}, {"unit.power", std::string{"dBµV"}}});
  either({}, {{"rbw", 1000.0}, {"rbw.auto", true}});
  either({}, {{"generator.output", true}, {"mode", std::string{"generator"}}});
  either({{"mode", std::string{"generator"}}, {"generator.output", true}}, {{"mode", std::string{"analyzer"}}, {"generator.output", false}});
}

TEST_F(Sim, AGeneratorOutputDoesNotComeBackWithItsMode) {
  ManualClock const manual;
  SilentProgress progress;
  auto const device = make_sim_analyzer(manual, {});
  auto const enter = [&](char const *mode) { ASSERT_TRUE(device->write({{Id{"mode"}, Value{std::string{mode}}}}, progress).has_value()); };
  enter("generator");
  ASSERT_TRUE(device->write({{Id{"generator.output"}, Value{true}}}, progress).has_value());
  enter("analyzer");
  enter("generator");
  auto const read = device->read(std::vector<Id>{"generator.output"}, progress);
  ASSERT_TRUE(read.has_value());
  EXPECT_FALSE(std::get<bool>(read->at(0).second));
}

TEST(SimResults, AnEntryThatALaterOneChangedSaysWhatTheDeviceHolds) {
  ManualClock const clock;
  SilentProgress progress;
  auto const coerced_first = [&](std::unique_ptr<Device> const &device, Values const &changes) {
    auto const report = device->write(changes, progress);
    ASSERT_TRUE(report.has_value());
    auto const held = device->read({}, progress);
    ASSERT_TRUE(held.has_value());
    EXPECT_EQ(report->results[0].outcome, Outcome::coerced) << changes[0].first << " " << report->results[0].message;
    Value const *const now = find_value(*held, changes[0].first);
    ASSERT_NE(now, nullptr) << changes[0].first;
    EXPECT_TRUE(same_value(report->results[0].value, *now)) << changes[0].first;
  };
  auto receiving = make_sim_analyzer(clock, {.cable = true});
  ASSERT_TRUE(receiving->write({{Id{"mode"}, std::string{"iq"}}}, progress).has_value());
  coerced_first(receiving, {{Id{"gain.lna"}, 30.0}, {Id{"gain"}, 10.0}});
  coerced_first(make_sim_analyzer(clock, {}), {{Id{"rbw.auto"}, true}, {Id{"rbw"}, 1000.0}});
  coerced_first(make_sim_vna(clock, {}), {{Id{"sweep.power_start"}, -5.0}, {Id{"sweep.power_stop"}, -20.0}});
  coerced_first(make_sim_ecal({}), {{Id{"port[1].standard"}, std::string{"through2"}}, {Id{"port[2].standard"}, std::string{"open"}}});
}

} // namespace
