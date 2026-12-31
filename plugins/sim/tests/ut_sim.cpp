#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <ranges>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/device/segments.hpp"
#include "rfbench/test_support/quiet_host.hpp"

#include "rfbench/plugins/sim/sim_device.hpp"
#include "rfbench/test_support/latency.hpp"
#include "rfbench/test_support/runner_recorder.hpp"

namespace {

using namespace rfbench::device;
using namespace rfbench::plugins::sim;
using rfbench::test_support::SteadyTime;
using namespace std::chrono_literals;

using rfbench::test_support::Entry;
using rfbench::test_support::HostProxy;
using rfbench::test_support::Recorder;

class Sim : public ::testing::Test {
protected:
  using Factory = std::unique_ptr<Device> (*)(Clock const &, SimOptions const &);

  explicit Sim(SimOptions const &options = {}, Factory make = &make_sim_analyzer)
      : runner(std::make_unique<DeviceRunner>(nullptr, make(clock, options), std::make_unique<HostProxy>(recorder), recorder, clock)) {
    // An ASSERT here would return a value from the constructor.
    EXPECT_TRUE(recorder.wait_for([&] { return recorder.count("schema") >= 1; })); // the runner read the schema on start
  }

  // Turns the clock every 50 ms; false after 5 s of real time.
  bool collect_frames(std::size_t want) {
    for(std::size_t pass = 0; pass < 20; ++pass) {
      if(recorder.wait_for([&] { return recorder.count("frame") >= want; }, 300ms)) {
        return true;
      }
      clock.advance(50ms);
    }
    return recorder.count("frame") >= want;
  }

  // Turns the clock in 200 ms steps with 10 ms of real time between them.
  template <class Predicate>
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): simulated time, then real time
  bool advance_until(Predicate const &predicate, std::chrono::milliseconds sim_total, std::chrono::milliseconds then = 30s) {
    for(std::chrono::milliseconds turned{0}; turned < sim_total; turned += 200ms) {
      if(recorder.wait_for(predicate, 10ms)) {
        return true;
      }
      clock.advance(200ms);
    }
    return recorder.wait_for(predicate, then);
  }

  [[nodiscard]] std::vector<Entry> frames() { return recorder.of("frame"); }

  ManualClock clock;
  Recorder recorder;
  std::unique_ptr<DeviceRunner> runner;
};

// The shared state outlives a timed-out test call.
template <class T> class Call {
public:
  explicit Call(std::move_only_function<void(std::function<void(std::expected<T, Error>)>)> post) {
    auto promise = std::make_shared<std::promise<std::expected<T, Error>>>();
    future = promise->get_future();
    post([promise](std::expected<T, Error> result) {
      try {
        promise->set_value(std::move(result));
      } catch(std::future_error const &) {
        (void)0; // already fulfilled
      }
    });
  }

  // nullopt when it is still running.
  [[nodiscard]] std::optional<std::expected<T, Error>> finish(std::chrono::milliseconds timeout = 30s) {
    if(future.wait_for(timeout) == std::future_status::timeout) {
      return std::nullopt;
    }
    return future.get();
  }

private:
  std::future<std::expected<T, Error>> future;
};

Call<WriteReport> post_write(DeviceRunner &runner, Values changes) {
  return Call<WriteReport>{[&](auto done) {
    runner.write(std::move(changes), [done = std::move(done)](Result<WriteReport> result) mutable { done(std::move(result)); });
  }};
}

Call<Values> post_read(DeviceRunner &runner, std::vector<Id> ids) {
  return Call<Values>{
      [&](auto done) { runner.read(std::move(ids), [done = std::move(done)](Result<Values> result) mutable { done(std::move(result)); }); }};
}

Call<Values> post_run(DeviceRunner &runner, Id action, Values arguments) {
  return Call<Values>{[&](auto done) {
    runner.run(std::move(action), std::move(arguments), [done = std::move(done)](Result<Values> result) mutable { done(std::move(result)); });
  }};
}

template <class T> bool post_ok(std::optional<std::expected<T, Error>> const &outcome, char const *what) {
  if(!outcome.has_value()) {
    ADD_FAILURE() << what << ": the call did not finish";
    return false;
  }
  if(!outcome->has_value()) {
    ADD_FAILURE() << what << ": " << outcome->error().message;
    return false;
  }
  return true;
}

std::optional<Value> value_of(Values const &values, std::string_view id) {
  for(auto const &[entry_id, value] : values) {
    if(entry_id == id) {
      return value;
    }
  }
  return std::nullopt;
}

double real_value(Value const &value) {
  if(auto const *real = std::get_if<double>(&value); real != nullptr) {
    return *real;
  }
  if(auto const *integer = std::get_if<std::int64_t>(&value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  ADD_FAILURE() << "value is not a number";
  return std::nan("");
}

std::string const &string_value(Value const &value) {
  if(auto const *text = std::get_if<std::string>(&value); text != nullptr) {
    return *text;
  }
  ADD_FAILURE() << "value is not a string";
  static std::string const empty;
  return empty;
}

bool bool_value(Value const &value) {
  if(auto const *boolean = std::get_if<bool>(&value); boolean != nullptr) {
    return *boolean;
  }
  ADD_FAILURE() << "value is not a boolean";
  return false;
}

std::optional<std::string> id_in(Schema const &schema, std::string_view id) {
  for(auto const &parameter : schema.parameters) {
    if(parameter.id == id) {
      return parameter.id;
    }
  }
  return std::nullopt;
}

Grid grid_of(Frame const &frame) {
  if(auto const *grid = std::get_if<Grid>(&frame.x.points); grid != nullptr) {
    return *grid;
  }
  ADD_FAILURE() << "x is not a grid";
  return {};
}

std::vector<float> const &real_channel(Frame const &frame, std::size_t index) {
  auto const *reals = std::get_if<std::vector<float>>(&frame.channels.at(index).data);
  if(reals == nullptr) {
    ADD_FAILURE() << "channel is not real data";
    static std::vector<float> const empty;
    return empty;
  }
  return *reals;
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

TEST_F(Sim, ASimSweepOfTenMinutesIsBusyUntilItsEnd) {
  auto write = post_write(*runner, {{Id{"sweep_time"}, Value{600.0}}}); // continuous: the watch arms the first sweep
  ASSERT_TRUE(post_ok(write.finish(), "set the sweep time"));
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("busy") >= 1; }));
  auto const busy = recorder.last("busy");
  ASSERT_TRUE(busy.value().time.has_value());
  EXPECT_EQ(*busy.value().time - clock.now(), std::chrono::seconds(600)); // busy until the announced end, to the simulated second
  clock.advance(599s);
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(recorder.count("frame"), 0U);
  clock.advance(2s); // past the announced end
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("frame") >= 1; }));
  auto const &frame = *recorder.last("frame").value().frame;
  EXPECT_EQ(frame.sequence, 1U);
  EXPECT_EQ(frame.settings_sequence, 2U);
  ASSERT_TRUE(frame.device_sweep_count.has_value());
  EXPECT_EQ(*frame.device_sweep_count, 1U);
  auto const grid = grid_of(frame);
  EXPECT_DOUBLE_EQ(grid.start, 88e6);
  EXPECT_DOUBLE_EQ(grid.stop, 108e6);
  EXPECT_EQ(grid.count, 1001U);
  EXPECT_EQ(frame.x.unit, "Hz");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBm");
  EXPECT_EQ(real_channel(frame, 0).size(), 1001U);
  // The next ten-minute sweep's end, without a not_busy between.
  ASSERT_TRUE(recorder.wait_for([&] {
    auto const busy = recorder.last("busy");
    return busy.has_value() && busy->time.has_value() && *busy->time > clock.now();
  }));
  EXPECT_EQ(recorder.last("busy").value().time.value() - clock.now(), std::chrono::seconds(600));
  for(auto const &busy : recorder.of("busy")) {
    EXPECT_TRUE(busy.time.has_value()) << "busy flickered between two long sweeps";
  }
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

TEST_F(Sim, ASimBusyEndsWhenTheSweepEnds) {
  auto write = post_write(*runner, {{Id{"sweep_time"}, Value{3.0}}, {Id{"continuous"}, Value{false}}});
  ASSERT_TRUE(post_ok(write.finish(), "set the sweep time"));
  runner->watch();
  auto arm = post_run(*runner, "single_sweep", {}); // the stopped device sweeps only when armed
  ASSERT_TRUE(post_ok(arm.finish(), "arm one sweep"));
  // When the sweep starts depends on when the runner's acquire consumes the arm.
  ASSERT_TRUE(advance_until(
      [&] {
        auto const busy = recorder.last("busy");
        return busy.has_value() && busy->time.has_value();
      },
      std::chrono::seconds{6}));
  EXPECT_GT(recorder.last("busy").value().time.value(), clock.now());
  ASSERT_TRUE(advance_until([&] { return recorder.count("frame") >= 1; }, std::chrono::seconds{10}));
  // It follows the frame in the same acquire step.
  ASSERT_TRUE(recorder.wait_for([&] {
    auto const busy = recorder.last("busy");
    return busy.has_value() && !busy->time.has_value();
  }));
  EXPECT_FALSE(recorder.last("busy").value().time.has_value());
  EXPECT_GT(recorder.index_of("busy", recorder.count("busy") - 1), recorder.index_of("frame", 0));
  EXPECT_EQ(recorder.count("frame"), 1U);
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

TEST_F(Sim, ASimFrameCarriesProvenanceAndSequence) {
  runner->watch();
  ASSERT_TRUE(collect_frames(2));
  auto const first = *frames()[0].frame;
  EXPECT_EQ(first.stream, "spectrum");
  EXPECT_EQ(first.sequence, 1U); // the runner numbers frames per stream
  EXPECT_EQ(first.settings_sequence, 1U);
  ASSERT_TRUE(first.device_sweep_count.has_value());
  EXPECT_EQ(*first.device_sweep_count, 1U);
  for(char const *id : {"mode", "sweep.start", "sweep.stop", "sweep.center", "sweep.span", "sweep.points", "rbw", "rbw.auto", "detector",
                        "trace[1].mode", "sweep_time", "sweep_time.auto", "trace[2].enabled", "ref_level"}) {
    EXPECT_TRUE(value_of(first.provenance, id).has_value()) << "provenance lacks " << id;
  }
  EXPECT_DOUBLE_EQ(real_value(value_of(first.provenance, "sweep.start").value()), 88e6);
  EXPECT_DOUBLE_EQ(real_value(value_of(first.provenance, "rbw").value()), 30e3); // auto: 20 MHz span / 500, coerced to the ladder
  EXPECT_EQ(string_value(value_of(first.provenance, "detector").value()), "peak");
  EXPECT_EQ(std::get<std::int64_t>(value_of(first.provenance, "sweep.points").value()), 1001);
  auto const second = *frames()[1].frame;
  EXPECT_EQ(second.sequence, 2U);
  EXPECT_EQ(second.settings_sequence, 1U);
  EXPECT_EQ(second.device_sweep_count.value(), 2U);
  auto write = post_write(*runner, {{Id{"sweep.start"}, Value{80e6}}});
  auto const result = write.finish();
  ASSERT_TRUE(result.has_value() && result->has_value());
  EXPECT_EQ((*result)->settings_sequence, 2U);
  auto const center = value_of((*result)->changed, "sweep.center");
  ASSERT_TRUE(center.has_value());
  EXPECT_DOUBLE_EQ(real_value(*center), 94e6); // the side effect of moving the window edge
  ASSERT_TRUE(collect_frames(3));
  auto const third = *frames()[2].frame;
  EXPECT_EQ(third.settings_sequence, 2U); // the frame carries the sequence its sweep started under
  EXPECT_DOUBLE_EQ(grid_of(third).start, 80e6);
  EXPECT_DOUBLE_EQ(real_value(value_of(third.provenance, "sweep.center").value()), 94e6);
}

TEST_F(Sim, ASimZeroSpanFrameCarriesATimeAxis) {
  auto write = post_write(*runner, {{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.1}}});
  ASSERT_TRUE(post_ok(write.finish(), "set the zero-span window"));
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto const frame = *frames()[0].frame;
  EXPECT_EQ(frame.x.unit, "s");
  auto const grid = grid_of(frame);
  EXPECT_DOUBLE_EQ(grid.start, 0.0);
  EXPECT_DOUBLE_EQ(grid.stop, 0.1);
  EXPECT_EQ(grid.count, 1001U);
  EXPECT_EQ(real_channel(frame, 0).size(), 1001U);
  EXPECT_DOUBLE_EQ(real_value(value_of(frame.provenance, "sweep.span").value()), 0.0);
  EXPECT_DOUBLE_EQ(real_value(value_of(frame.provenance, "sweep_time").value()), 0.1);
  EXPECT_DOUBLE_EQ(real_value(value_of(frame.provenance, "sweep.center").value()), 100e6);
}

// The levels span the modulation's 20·log10(1.5) − 20·log10(0.5) = 9.54 dB, which the detector's noise (σ 1 dB) cannot mask.
TEST_F(Sim, ASimZeroSpanFrameShowsTheToneEnvelope) {
  auto write = post_write(*runner, {{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.1}}});
  ASSERT_TRUE(post_ok(write.finish(), "set the zero-span window"));
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto const &levels = real_channel(*frames()[0].frame, 0);
  auto const [low, high] = std::ranges::minmax(levels);
  EXPECT_GT(high - low, 8.0) << "the zero-span frame shows no envelope";
  EXPECT_LT(high - low, 12.0) << "the zero-span envelope spans more than the modulation";
}

TEST_F(Sim, ASimWriteAbortsAPendingSweep) {
  auto setup = post_write(*runner, {{Id{"sweep_time"}, Value{600.0}}});
  ASSERT_TRUE(post_ok(setup.finish(), "set the sweep time"));
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("busy") >= 1; }));
  auto write = post_write(*runner, {{Id{"sweep.start"}, Value{100e6}}});
  // The clock stands still: only aborting the pending 600 s sweep can finish this write.
  auto const result = write.finish();
  ASSERT_TRUE(result.has_value() && result->has_value()) << "the write waited for the pending sweep instead of aborting it";
  EXPECT_EQ((*result)->settings_sequence, 3U); // 2: the setup write moved the sequence, 3: this write moves it again
  ASSERT_EQ((*result)->results.size(), 1U);
  EXPECT_EQ((*result)->results[0].outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(real_value(value_of((*result)->changed, "sweep.start").value()), 100e6);
  EXPECT_EQ(recorder.count("frame"), 0U);
  // The clear is emitted before done runs.
  auto const busy_events = recorder.of("busy");
  bool const cleared = std::ranges::any_of(busy_events, [](Entry const &busy) { return !busy.time.has_value(); });
  EXPECT_TRUE(cleared) << "the write that aborted the sweep left the busy state set";
  EXPECT_GE(recorder.count("busy"), 2U); // armed before the write, armed again after it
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

TEST_F(Sim, ASimArmedSweepDoesNotSurviveAModeChange) {
  auto stop = post_write(*runner, {{Id{"continuous"}, Value{false}}}); // only an arm makes a sweep
  ASSERT_TRUE(post_ok(stop.finish(), "stop the analyzer"));
  auto arm = post_run(*runner, "single_sweep", {});
  ASSERT_TRUE(post_ok(arm.finish(), "arm one sweep"));
  auto to_gen = post_write(*runner, {{Id{"mode"}, Value{std::string{"generator"}}}}); // the arm is for the analyzer
  ASSERT_TRUE(post_ok(to_gen.finish(), "switch to generator"));
  auto to_an = post_write(*runner, {{Id{"mode"}, Value{std::string{"analyzer"}}}});
  ASSERT_TRUE(post_ok(to_an.finish(), "switch back to analyzer"));
  runner->watch();
  // A leaked arm would fire a sweep whenever acquire next runs.
  bool const swept = advance_until([&] { return recorder.count("frame") >= 1; }, 5s, 500ms);
  EXPECT_FALSE(swept) << "the armed sweep survived the round trip through generator mode";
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

// Asks for idle as its frame is delivered: a stop between one sweep's delivery and the next one's arm.
class StopOnFirstFrameSink final : public Sink {
public:
  void report([[maybe_unused]] double fraction, [[maybe_unused]] std::string_view note) override {}
  void busy_until(std::chrono::steady_clock::time_point until, [[maybe_unused]] std::string_view note) override {
    ++busy_event_count;
    announced_until = until;
  }
  void not_busy() override {
    ++busy_event_count;
    announced_until = std::nullopt;
  }
  [[nodiscard]] StopReason stop_requested() const override { return stop; }
  void frame(Frame measured) override {
    stop = StopReason::idle;
    if(on_frame) {
      on_frame(measured);
    }
  }
  std::function<void(Frame const &)> on_frame;
  void changed([[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {}
  void schema_changed() override {}

  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> last_until() const { return announced_until; }
  [[nodiscard]] int busy_events() const { return busy_event_count; }

private:
  StopReason stop = StopReason::none;
  std::optional<std::chrono::steady_clock::time_point> announced_until;
  int busy_event_count = 0;
};

TEST_F(Sim, ASimAcquireEndsItsBusyStateWhenAStopArrivesWithNoSweepPending) {
  ManualClock clock;
  auto device = make_sim_analyzer(clock, SimOptions{});
  rfbench::device::SilentProgress progress;
  auto written = device->write({{Id{"sweep_time"}, Value{600.0}}}, progress); // continuous: acquire will re-arm
  ASSERT_TRUE(written.has_value());
  StopOnFirstFrameSink sink;
  std::thread advancer([&] {
    std::this_thread::sleep_for(30ms);
    clock.advance(700s); // past the announced end; the delivery then asks for idle
  });
  auto const acquired = device->acquire(sink);
  advancer.join();
  ASSERT_TRUE(acquired.has_value());
  EXPECT_EQ(sink.busy_events(), 2); // announced at the arm, cleared at the return
  EXPECT_FALSE(sink.last_until().has_value());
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

TEST_F(Sim, ASimWriteOfAnUnchangedShapingValueWaitsOutOfTheSweep) {
  auto setup = post_write(*runner, {{Id{"sweep_time"}, Value{3.0}}});
  ASSERT_TRUE(post_ok(setup.finish(), "set a three-second sweep"));
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] {
    auto const busy = recorder.last("busy");
    return busy.has_value() && busy->time.has_value();
  }));
  clock.advance(1s); // the sweep is halfway through
  // Writing the value it already has does not abort the sweep.
  auto noop = post_write(*runner, {{Id{"detector"}, Value{std::string{"peak"}}}});
  EXPECT_FALSE(noop.finish(200ms).has_value()) << "the no-op write returned before the pending sweep ended";
  EXPECT_EQ(recorder.count("frame"), 0U);
  clock.advance(3s); // the sweep ends
  auto const result = noop.finish();
  ASSERT_TRUE(post_ok(result, "the no-op write"));
  ASSERT_EQ(result.value().value().results.size(), 1U);
  EXPECT_EQ(result.value().value().results[0].outcome, Outcome::applied);
  EXPECT_EQ(result.value().value().settings_sequence, 2U); // no shaping change: the sequence stands
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("frame") >= 1; }));
  EXPECT_EQ(frames()[0].frame->device_sweep_count.value(), 1U); // the write waited, the next acquire delivered the sweep
}

TEST_F(Sim, ASimTraceHoldsTheToneAboveTheNoiseFloor) {
  // Reading it later would wait behind the re-armed sweep.
  auto const start_values = recorder.of("schema")[0].values;
  auto const floor_entry = value_of(start_values, "noise_floor");
  ASSERT_TRUE(floor_entry.has_value());
  auto const floor_dbm = real_value(*floor_entry);
  EXPECT_NEAR(floor_dbm, -118.956, 0.5); // -174 + 10 log10(RBW * 1.065) + 10 at the default auto RBW of 30 kHz

  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto const &frame = *frames()[0].frame;
  auto const &trace = real_channel(frame, 0);
  ASSERT_EQ(trace.size(), 1001U);

  // 100 MHz on the 88-108 MHz grid of 1001 points is index 600.
  auto const peak = std::ranges::max_element(trace);
  EXPECT_EQ(static_cast<std::size_t>(peak - trace.begin()), 600U);
  EXPECT_NEAR(*peak, -40.0, 2.0); // the peak-detector offset rides on the noise, not the tone

  // The noise floor with the peak detector's +5 dB offset.
  std::vector<double> far(trace.begin(), trace.begin() + 400);
  std::ranges::sort(far);
  EXPECT_NEAR(far[far.size() / 2], floor_dbm + 5.0, 3.0); // median of the peak-detector noise ≈ floor + offset (σ = 1 dB)
}

// 100 to 400 MHz in 100 kHz steps: the point of f MHz is 10 f - 1000.
TEST_F(Sim, ASimToneHasHarmonicsAndASpurAndPulsesLowerTheRms) {
  auto write = post_write(*runner, {{Id{"sweep.start"}, Value{100e6}},
                                    {Id{"sweep.stop"}, Value{400e6}},
                                    {Id{"sweep.points"}, Value{std::int64_t{3001}}},
                                    {Id{"rbw"}, Value{100e3}},
                                    {Id{"detector"}, Value{std::string{"rms"}}},
                                    {Id{"tone.harmonics"}, Value{-10.0}},
                                    {Id{"spur.frequency"}, Value{150e6}},
                                    {Id{"spur.level"}, Value{-60.0}},
                                    {Id{"tone.pulse.duty"}, Value{10.0}}});
  ASSERT_TRUE(post_ok(write.finish(), "set the signals"));
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto const &trace = real_channel(*frames()[0].frame, 0);
  EXPECT_NEAR(trace[0], -50.0, 0.1);    // the tone, a tenth of the time on
  EXPECT_NEAR(trace[1000], -60.0, 0.1); // the second harmonic
  EXPECT_NEAR(trace[2000], -60.0, 0.1); // the third
  EXPECT_NEAR(trace[500], -60.0, 0.1);  // the spur is steady
}

TEST_F(Sim, ASimVbwBelowTheRbwNarrowsTheNoise) {
  auto const scatter = [&](double vbw, std::size_t frame) {
    auto write = post_write(*runner, {{Id{"rbw"}, Value{100e3}}, {Id{"vbw"}, Value{vbw}}});
    EXPECT_TRUE(post_ok(write.finish(), "set the VBW"));
    runner->watch();
    EXPECT_TRUE(collect_frames(frame));
    auto const all = frames();
    EXPECT_DOUBLE_EQ(real_value(value_of(all.back().frame->provenance, "vbw").value()), vbw);
    auto const &trace = real_channel(*all.back().frame, 0);
    auto const [low, high] = std::ranges::minmax(std::vector<float>(trace.begin(), trace.begin() + 400));
    runner->unwatch();
    return high - low;
  };
  double const wide = scatter(100e3, 1);
  EXPECT_LT(scatter(1e3, 2), wide / 4);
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

TEST_F(Sim, ASimSecondTraceIsASecondChannelOfTheSameFrame) {
  auto write = post_write(*runner, {{Id{"trace[2].enabled"}, Value{true}}});
  auto const result = write.finish();
  ASSERT_TRUE(result.has_value() && result->has_value());
  EXPECT_TRUE((*result)->schema_changed);
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("schema") >= 2; }));
  auto const schema = recorder.of("schema")[1].schema.value();
  ASSERT_EQ(schema.streams.size(), 1U);
  EXPECT_EQ(schema.streams[0].channels, (std::vector<Id>{"trace[1]", "trace[2]"}));
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto const &frame = *frames()[0].frame;
  ASSERT_EQ(frame.channels.size(), 2U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[1].id, "trace[2]");
  EXPECT_EQ(frame.channels[1].unit, "dBm");
  EXPECT_EQ(real_channel(frame, 1).size(), 1001U);
  EXPECT_TRUE(bool_value(value_of(frame.provenance, "trace[2].enabled").value()));
}

TEST_F(Sim, ASimIqBlocksAreContiguousInTime) {
  auto write = post_write(*runner, {{Id{"mode"}, Value{std::string{"iq"}}}});
  auto const result = write.finish();
  ASSERT_TRUE(result.has_value() && result->has_value());
  EXPECT_TRUE((*result)->schema_changed);
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("frame") >= 3; })); // blocks come in real time
  auto const blocks = frames();
  double const block_s = 4096.0 / 1e6; // 4096 samples at the default 1 MS/s
  for(std::size_t index = 0; index < 3; ++index) {
    auto const &frame = *blocks[index].frame;
    EXPECT_EQ(frame.stream, "rx");
    EXPECT_EQ(frame.sequence, index + 1);
    EXPECT_FALSE(frame.gap);
    auto const grid = grid_of(frame);
    EXPECT_DOUBLE_EQ(grid.start, static_cast<double>(index) * block_s);
    EXPECT_DOUBLE_EQ(grid.stop, static_cast<double>(index + 1) * block_s);
    EXPECT_EQ(grid.count, 4096U);
    EXPECT_EQ(frame.x.unit, "s");
    ASSERT_EQ(frame.channels.size(), 1U);
    EXPECT_EQ(frame.channels[0].id, "rx[1]");
    EXPECT_EQ(frame.channels[0].unit, "");
    auto const *samples = std::get_if<std::vector<std::complex<float>>>(&frame.channels[0].data);
    ASSERT_TRUE(samples != nullptr);
    EXPECT_EQ(samples->size(), 4096U);
    EXPECT_EQ(frame.settings_sequence, 2U);
  }
}

TEST_F(Sim, ASimIqOverflowSetsGap) {
  auto write = post_write(*runner, {{Id{"mode"}, Value{std::string{"iq"}}}, {Id{"iq.overflow_every"}, Value{std::int64_t{3}}}});
  ASSERT_TRUE(post_ok(write.finish(), "enter iq mode with an overflow every third block"));
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("frame") >= 4; }));
  auto const blocks = frames();
  double const block_s = 4096.0 / 1e6;
  // Every third block loses one block of time: it starts one block late.
  std::array<double, 4> const starts = {0.0, block_s, 3 * block_s, 4 * block_s};
  std::array<bool, 4> const gaps = {false, false, true, false};
  for(std::size_t index = 0; index < 4; ++index) {
    auto const &frame = *blocks[index].frame;
    EXPECT_EQ(frame.gap, gaps[index]) << "block " << index;
    EXPECT_DOUBLE_EQ(grid_of(frame).start, starts[index]) << "block " << index;
    EXPECT_DOUBLE_EQ(grid_of(frame).stop, starts[index] + block_s) << "block " << index;
  }
}

TEST_F(Sim, ASimDpxDeliversASpectrumAPersistenceBitmapAndASpectrogram) {
  auto write = post_write(*runner, {{Id{"mode"}, Value{std::string{"dpx"}}}});
  ASSERT_TRUE(post_ok(write.finish(), "enter dpx mode"));
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("frame") >= 6; })); // two sets of the three frames
  auto const got = frames();

  auto const &spectrum = *got[3].frame;
  EXPECT_EQ(spectrum.stream, "spectrum");
  EXPECT_FALSE(spectrum.y.has_value());
  auto const &trace = real_channel(spectrum, 0);
  ASSERT_EQ(trace.size(), 101U);
  auto const column = static_cast<std::size_t>(std::ranges::max_element(trace) - trace.begin()); // the tone's column
  double const tone_dbm = trace[column];

  auto const &persistence = *got[4].frame;
  ASSERT_TRUE(persistence.y.has_value());
  EXPECT_EQ(persistence.y->unit, "dBm");
  auto const rows = std::get<Grid>(persistence.y->points);
  EXPECT_EQ(rows.start, 0.0); // row 0 is the top
  EXPECT_EQ(rows.stop, -100.0);
  auto const &hits = real_channel(persistence, 0);
  ASSERT_EQ(hits.size(), 101U * 51U);
  auto const tone_row = static_cast<std::size_t>(std::lround(-tone_dbm / 2.0));
  EXPECT_GT(hits[(tone_row * 101U) + column], 1.0F); // the steady tone is hit in both frames

  auto const &spectrogram = *got[5].frame;
  ASSERT_TRUE(spectrogram.y.has_value());
  EXPECT_EQ(spectrogram.y->unit, "s");
  auto const &times = std::get<std::vector<double>>(spectrogram.y->points);
  ASSERT_EQ(times.size(), 2U);
  EXPECT_EQ(times[0], 0.0); // the newest line first
  EXPECT_LT(times[1], 0.0);
  auto const &lines = real_channel(spectrogram, 0);
  ASSERT_EQ(lines.size(), 202U);
  EXPECT_TRUE(std::ranges::equal(trace, lines | std::views::take(101))); // the first line is this set's spectrum
}

TEST_F(Sim, ASimDpxRunsAtZeroSpan) {
  auto write = post_write(*runner, {{Id{"mode"}, Value{std::string{"dpx"}}}, {Id{"sweep.span"}, Value{0.0}}});
  ASSERT_TRUE(post_ok(write.finish(), "enter dpx mode at zero span"));
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("frame") >= 3; }));
  EXPECT_TRUE(std::ranges::all_of(real_channel(*frames()[0].frame, 0), [](float level) { return std::isfinite(level); }));
}

TEST_F(Sim, ASimStoppedAnalyzerSweepsOnlyWhenArmed) {
  auto write = post_write(*runner, {{Id{"continuous"}, Value{false}}, {Id{"sweep_time"}, Value{0.05}}});
  ASSERT_TRUE(post_ok(write.finish(), "stop the analyzer"));
  runner->watch();
  clock.advance(5s);
  std::this_thread::sleep_for(200ms);
  EXPECT_EQ(recorder.count("frame"), 0U);
  auto sweep = post_run(*runner, "single_sweep", {});
  ASSERT_TRUE(post_ok(sweep.finish(), "arm one sweep"));
  clock.advance(12s); // past the acquire loop's 1 s re-call: the armed sweep runs and ends within this turn
  std::this_thread::sleep_for(100ms);
  clock.advance(100ms); // the armed sweep is 50 ms long
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("frame") >= 1; }));
  auto const &frame = *frames()[0].frame;
  EXPECT_EQ(frame.device_sweep_count.value(), 1U);
  EXPECT_EQ(frame.settings_sequence, 2U);
  clock.advance(5s);
  std::this_thread::sleep_for(200ms);
  EXPECT_EQ(recorder.count("frame"), 1U);
  EXPECT_EQ(recorder.count("busy"), 0U); // busy_until belongs to sweeps over 2 s only
}

TEST_F(Sim, ASimReadDuringASweepWaitsForItsEnd) {
  auto write = post_write(*runner, {{Id{"sweep_time"}, Value{3.0}}, {Id{"continuous"}, Value{false}}});
  ASSERT_TRUE(post_ok(write.finish(), "set a three-second sweep"));
  runner->watch();
  auto arm = post_run(*runner, "single_sweep", {});
  ASSERT_TRUE(post_ok(arm.finish(), "arm one sweep"));
  clock.advance(1100ms); // past the acquire loop's 1 s re-call: the sweep has run at most this far
  ASSERT_TRUE(recorder.wait_for([&] {
    auto const busy = recorder.last("busy");
    return busy.has_value() && busy->time.has_value();
  }));
  auto promise = std::make_shared<std::promise<Result<Values>>>();
  auto future = promise->get_future();
  std::atomic<std::size_t> frames_at_done{0};
  runner->read({Id{"rbw"}}, [this, promise, &frames_at_done](Result<Values> result) {
    frames_at_done = recorder.count("frame");
    promise->set_value(std::move(result));
  });
  EXPECT_NE(future.wait_for(100ms), std::future_status::ready) << "the read answered while the sweep was still deaf";
  clock.advance(4s);
  ASSERT_EQ(future.wait_for(30s), std::future_status::ready);
  auto const result = future.get();
  ASSERT_TRUE(result.has_value()) << result.error().message;
  ASSERT_EQ(result->size(), 1U);
  EXPECT_DOUBLE_EQ(real_value(result->at(0).second), 30e3);
  EXPECT_EQ(frames_at_done.load(), 0U); // the sweep's frame stays for the next acquire
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("frame") >= 1; }));
  auto const &frame = *frames()[0].frame;
  EXPECT_EQ(frame.settings_sequence, 2U);
  EXPECT_EQ(frame.device_sweep_count.value(), 1U);
}

TEST_F(Sim, ASimSweepPendingAfterPauseIsDeliveredByTheNextAcquire) {
  auto write = post_write(*runner, {{Id{"sweep_time"}, Value{3.0}}});
  ASSERT_TRUE(post_ok(write.finish(), "set a three-second sweep"));
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] {
    auto const busy = recorder.last("busy");
    return busy.has_value() && busy->time.has_value();
  }));
  EXPECT_EQ(recorder.last("busy").value().time.value() - clock.now(), std::chrono::seconds(3)); // the sweep armed before any turn
  clock.advance(1s); // the sweep is halfway through when the command queues and pauses acquire
  auto promise = std::make_shared<std::promise<Result<WriteReport>>>();
  auto future = promise->get_future();
  std::atomic<std::size_t> frames_at_done{0};
  runner->write({{Id{"tone.frequency"}, Value{105e6}}}, [this, promise, &frames_at_done](Result<WriteReport> result) {
    frames_at_done = recorder.count("frame");
    promise->set_value(std::move(result));
  });
  EXPECT_NE(future.wait_for(100ms), std::future_status::ready) << "the write did not wait for the pending sweep";
  for(auto const &busy : recorder.of("busy")) {
    ASSERT_TRUE(busy.time.has_value()) << "the paused acquire cleared busy while the sweep was still pending";
  }
  clock.advance(2s); // the sweep ends
  ASSERT_EQ(future.wait_for(30s), std::future_status::ready);
  auto const result = future.get();
  ASSERT_TRUE(result.has_value()) << result.error().message;
  EXPECT_EQ(result->settings_sequence, 2U); // a tone is not shapes_data: the sequence stands
  EXPECT_EQ(frames_at_done.load(), 0U);
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("frame") >= 1; }));
  auto const &frame = *frames()[0].frame;
  EXPECT_EQ(frame.settings_sequence, 2U); // the sweep from before the pause, delivered by the next acquire
  EXPECT_EQ(frame.device_sweep_count.value(), 1U);
  ASSERT_TRUE(recorder.wait_for([&] {
    auto const busy = recorder.last("busy");
    return busy.has_value() && busy->time.has_value() && *busy->time > clock.now();
  }));
  EXPECT_EQ(recorder.last("busy").value().time.value() - clock.now(), std::chrono::seconds(3));
  std::this_thread::sleep_for(150ms);
  EXPECT_EQ(recorder.count("frame"), 1U);
}

TEST_F(Sim, ASimDisconnectAfterEndsAcquireWithDisconnected) {
  // disconnect_after is needed from the start, so this test drives its own runner.
  ManualClock clock;
  Recorder recorder;
  DeviceRunner runner{nullptr, make_sim_analyzer(clock, SimOptions{.seed = 1, .speed = 1, .disconnect_after = 2}),
                      std::make_unique<HostProxy>(recorder), recorder, clock};
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("schema") >= 1; }));
  runner.watch();
  for(std::size_t pass = 0; pass < 40 && recorder.count("closed") == 0; ++pass) {
    clock.advance(50ms);
    recorder.wait_for([&] { return recorder.count("closed") > 0; }, 100ms);
  }
  auto const closed_entry = recorder.last("closed");
  ASSERT_TRUE(closed_entry.has_value());
  EXPECT_EQ(closed_entry->text, "disconnected"); // the runner closes a disconnected device
  auto const blocks = recorder.of("frame");
  ASSERT_EQ(blocks.size(), 2U); // both sweeps were delivered before the device went away
  EXPECT_EQ(blocks[0].number, 1U);
  EXPECT_EQ(blocks[1].number, 2U);
}

TEST_F(Sim, TheSimModuleLoads) {
  auto library = PluginLibrary::load(RFBENCH_UT_MODULE_SIM);
  ASSERT_TRUE(library.has_value()) << library.error().message;
  auto const found = (*library)->driver().discover(DiscoveryContext{});
  ASSERT_EQ(found.size(), 3U);
  EXPECT_EQ(found[0].address, "sim:analyzer");
}

TEST_F(Sim, ASimCloseDuringASweepReturnsWithin200Ms) {
  auto write = post_write(*runner, {{Id{"sweep_time"}, Value{600.0}}});
  ASSERT_TRUE(post_ok(write.finish(), "set the sweep time"));
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.count("busy") >= 1; }));
  auto const wall_start = std::chrono::steady_clock::now();
  runner->close(); // the device is deaf for 600 simulated seconds; close must still be quick
  auto const elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - wall_start);
  EXPECT_LT(elapsed, rfbench::test_support::latency(200ms)) << "close took " << elapsed.count() << " ms";
  auto const closed_entry = recorder.last("closed");
  ASSERT_TRUE(closed_entry.has_value());
  EXPECT_EQ(closed_entry->text, "requested");
}

TEST_F(Sim, ASimToneMoreThanTenDbAboveTheReferenceLevelOverloadsTheFrame) {
  // −40 dBm against the −20 dBm reference level.
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  EXPECT_FALSE(frames()[0].frame->overload);

  // The writes wait the pending sweep out, which ends only with the clock. A sweep armed before a write can
  // still deliver after it, so the waits below are on the newest frame.
  auto write = [&](double tone_dbm, double ref_dbm) {
    auto call = post_write(*runner, {{Id{"tone.level"}, Value{tone_dbm}}, {Id{"ref_level"}, Value{ref_dbm}}});
    for(auto pass = 0; pass < 100; ++pass) {
      auto result = call.finish(10ms);
      if(result.has_value()) {
        EXPECT_TRUE(post_ok(result, "wrote the tone and the reference level"));
        return;
      }
      clock.advance(50ms);
    }
    ADD_FAILURE() << "the write did not finish";
  };
  auto newest_overloads = [&] { return frames().back().frame->overload; };

  // Every step is a real transition, so the wait cannot pass on the state the write did not change.
  write(0.0, -20.0);
  ASSERT_TRUE(advance_until(newest_overloads, 5s));
  write(-40.0, -20.0);
  ASSERT_TRUE(advance_until([&] { return !newest_overloads(); }, 5s));

  // The margin is strict: a tone exactly 10 dB above does not overload.
  write(0.0, -20.0);
  ASSERT_TRUE(advance_until(newest_overloads, 5s));
  write(0.0, 30.0);
  ASSERT_TRUE(advance_until([&] { return !newest_overloads(); }, 5s));
  write(20.0, -20.0);
  ASSERT_TRUE(advance_until(newest_overloads, 5s));
  write(-10.0, -20.0);
  ASSERT_TRUE(advance_until([&] { return !newest_overloads(); }, 5s));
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

class SimVna : public Sim {
protected:
  explicit SimVna(SimOptions const &options = {}) : Sim(options, &make_sim_vna) {}

  // The first frame whose settings sequence reached `sequence`.
  std::optional<Frame> frame_of(std::uint64_t sequence) {
    for(std::size_t want = 1; want < 20; ++want) {
      if(!collect_frames(want)) {
        return std::nullopt;
      }
      auto const frame = frames().back().frame;
      if(frame->settings_sequence >= sequence) {
        return *frame;
      }
    }
    return std::nullopt;
  }
};

class SimVnaCalibrated : public SimVna {
protected:
  SimVnaCalibrated() : SimVna(SimOptions{.calibrated = true}) {}
};

std::vector<std::complex<float>> const &complex_channel(Frame const &frame, std::size_t index) {
  auto const *values = std::get_if<std::vector<std::complex<float>>>(&frame.channels.at(index).data);
  if(values == nullptr) {
    ADD_FAILURE() << "channel is not complex data";
    static std::vector<std::complex<float>> const empty;
    return empty;
  }
  return *values;
}

double db_of(std::complex<float> value) { return 20.0 * std::log10(std::abs(value)); }

TEST_F(SimVna, ASimVnaHasTheLibreVnaSchemaAndTags) {
  auto const schema = recorder.last("schema");
  ASSERT_TRUE(schema.has_value());
  ASSERT_TRUE(schema->schema.has_value());
  auto tag_of = [&](std::string_view id) -> std::string {
    for(auto const &parameter : schema->schema->parameters) {
      if(parameter.id == id) {
        return parameter.tag;
      }
    }
    return "absent";
  };
  EXPECT_EQ(tag_of("sweep.start"), "spectrum.start");
  EXPECT_EQ(tag_of("sweep.points"), "spectrum.points");
  EXPECT_EQ(tag_of("if_bandwidth"), "vna.if_bandwidth");
  EXPECT_EQ(tag_of("generator.level"), "generator.level");
  EXPECT_EQ(tag_of("s_parameters.select"), "vna.parameters");
  EXPECT_EQ(tag_of("calibration.active"), "vna.calibration");
  EXPECT_EQ(tag_of("continuous"), "spectrum.continuous");
  ASSERT_EQ(schema->schema->streams.size(), 1U);
  EXPECT_EQ(schema->schema->streams[0].id, "s_parameters");
  EXPECT_EQ(schema->schema->streams[0].channels, (std::vector<Id>{"s11", "s21"}));
  EXPECT_EQ(string_value(value_of(schema->values, "calibration.active").value()), "None");
}

TEST_F(SimVna, ASimVnaFrameIsComplexLinearVsHzAndUncalibrated) {
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto const frame = *frames()[0].frame;
  EXPECT_EQ(frame.stream, "s_parameters");
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_EQ(grid_of(frame).count, 501U);
  EXPECT_DOUBLE_EQ(grid_of(frame).start, 1.5e9);
  ASSERT_EQ(frame.channels.size(), 2U);
  EXPECT_EQ(frame.channels[0].id, "s11");
  EXPECT_EQ(frame.channels[1].id, "s21");
  EXPECT_EQ(frame.channels[0].unit, "");
  EXPECT_EQ(complex_channel(frame, 0).size(), 501U);
  EXPECT_TRUE(frame.uncalibrated);
  EXPECT_EQ(string_value(value_of(frame.provenance, "calibration.active").value()), "None");
  EXPECT_DOUBLE_EQ(real_value(value_of(frame.provenance, "if_bandwidth").value()), 1e3);
}

TEST_F(SimVnaCalibrated, ASimVnaWithCalibrationDeliversCalibratedFrames) {
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  EXPECT_FALSE(frames()[0].frame->uncalibrated);
  auto const schema = recorder.last("schema");
  ASSERT_TRUE(schema.has_value());
  EXPECT_EQ(string_value(value_of(schema->values, "calibration.active").value()), "SOLT");
}

TEST_F(SimVna, ASimVnaMeasuresABandPassFilterThatIsPassive) {
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto const frame = *frames()[0].frame;
  auto const &s11 = complex_channel(frame, 0);
  auto const &s21 = complex_channel(frame, 1);
  std::size_t const center = 237; // 1.5 GHz + 237 * 4 MHz = 2.448 GHz, inside the pass band
  EXPECT_GT(db_of(s21[center]), -1.5);
  EXPECT_LT(db_of(s11[center]), -12.0);
  EXPECT_LT(db_of(s21[0]), -60.0); // 1.5 GHz: far below the band
  EXPECT_LT(db_of(s21[500]), -60.0);
  EXPECT_GT(db_of(s11[0]), -0.5); // out of band the filter reflects
  for(auto point : std::views::iota(std::size_t{0}, s11.size())) {
    double const power = std::norm(s11[point]) + std::norm(s21[point]);
    EXPECT_LT(power, 1.0 + 1e-3) << "point " << point; // a passive network: |S11|² + |S21|² ≤ 1 within the noise
  }
}

TEST_F(SimVna, ASimVnaWindowWriteChangesTheNextFrame) {
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto write =
      post_write(*runner, {{Id{"sweep.center"}, Value{2.45e9}}, {Id{"sweep.span"}, Value{400e6}}, {Id{"sweep.points"}, Value{std::int64_t{201}}}});
  auto const result = write.finish();
  ASSERT_TRUE(post_ok(result, "write the window"));
  EXPECT_EQ((*result)->settings_sequence, 2U);
  EXPECT_DOUBLE_EQ(real_value(value_of((*result)->changed, "sweep.start").value()), 2.25e9);
  auto const frame = frame_of(2);
  ASSERT_TRUE(frame.has_value());
  EXPECT_DOUBLE_EQ(grid_of(frame.value()).start, 2.25e9);
  EXPECT_DOUBLE_EQ(grid_of(frame.value()).stop, 2.65e9);
  EXPECT_EQ(grid_of(frame.value()).count, 201U);
}

TEST_F(SimVna, ASimVnaSweepsItsSegmentsEachWithItsOwnNoise) {
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  Table const segments = to_table(std::vector<SweepSegment>{
      {.start_hz = 1e6, .stop_hz = 2e6, .points = 201, .if_bandwidth_hz = 50e3, .level_dbm = -40},
      {.start_hz = 2e6, .stop_hz = 3e6, .points = 101, .if_bandwidth_hz = 1e3, .level_dbm = 0},
  });
  auto write = post_write(*runner, {{Id{"sweep.type"}, Value{std::string{"segments"}}}, {Id{"sweep.segments"}, Value{segments}}});
  ASSERT_TRUE(post_ok(write.finish(), "write the segments"));
  auto const frame = frame_of(2);
  ASSERT_TRUE(frame.has_value());
  auto const &points = std::get<std::vector<double>>(frame->x.points);
  ASSERT_EQ(points.size(), 302U);
  EXPECT_EQ(points[201], 2e6 + 1);
  EXPECT_EQ(points.back(), 3e6);
  // the filter blocks here: S21 is noise
  auto const &through = complex_channel(*frame, 1);
  auto const largest = [&](std::size_t first, std::size_t count) {
    return db_of(std::ranges::max(std::span{through}.subspan(first, count), {}, [](auto value) { return std::abs(value); }));
  };
  EXPECT_NEAR(largest(0, 201), -85, 6);
  EXPECT_NEAR(largest(201, 101), -142, 6);
}

TEST_F(SimVna, ASimVnaPowerSweepCompressesTheGain) {
  runner->watch();
  ASSERT_TRUE(collect_frames(1));
  auto write = post_write(*runner, {{Id{"sweep.type"}, Value{std::string{"power"}}}, {Id{"sweep.points"}, Value{std::int64_t{201}}}});
  ASSERT_TRUE(post_ok(write.finish(), "write the power sweep"));
  auto const frame = frame_of(2);
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->x.unit, "dBm");
  EXPECT_DOUBLE_EQ(grid_of(frame.value()).start, -30);
  EXPECT_DOUBLE_EQ(grid_of(frame.value()).stop, -10);
  auto const &through = complex_channel(*frame, 1);
  ASSERT_EQ(through.size(), 201U);
  EXPECT_NEAR(db_of(through[0]) - db_of(through[100]), 0, 0.05);   // flat up to -20 dBm
  EXPECT_NEAR(db_of(through[100]) - db_of(through[150]), 1, 0.05); // 1 dB down at -15 dBm
  EXPECT_NEAR(db_of(through[100]) - db_of(through[200]), 2, 0.05);
  auto window = post_write(*runner, {{Id{"sweep.power_start"}, Value{-5.0}}});
  auto const moved = window.finish();
  ASSERT_TRUE(post_ok(moved, "write during a power sweep"));
  EXPECT_DOUBLE_EQ(real_value(value_of((*moved)->changed, "sweep.power_stop").value()), -5); // dragged along
}

TEST_F(SimVna, ASimVnaTellsAWindowThatCollapsedAndRefusesANegativeSpanWhole) {
  auto inverted = post_write(*runner, {{Id{"sweep.start"}, Value{3e9}}, {Id{"sweep.stop"}, Value{2e9}}});
  auto const collapsed = inverted.finish();
  ASSERT_TRUE(post_ok(collapsed, "the inverted window"));
  for(auto const &result : collapsed.value().value().results) {
    EXPECT_EQ(result.outcome, Outcome::coerced) << result.id;
    EXPECT_DOUBLE_EQ(real_value(result.value), 2e9) << result.id;
  }
  auto negative = post_write(*runner, {{Id{"sweep.start"}, Value{1e9}}, {Id{"sweep.span"}, Value{-1e6}}});
  auto const refused = negative.finish();
  ASSERT_TRUE(post_ok(refused, "the negative span"));
  for(auto const &result : refused.value().value().results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
  }
  EXPECT_DOUBLE_EQ(real_value(refused.value().value().results.front().value), 2e9);
}

TEST_F(SimVna, ASimVnaCoercesNumbersOutsideTheirRanges) {
  auto write =
      post_write(*runner, {{Id{"if_bandwidth"}, Value{1e6}}, {Id{"generator.level"}, Value{10.0}}, {Id{"sweep.points"}, Value{std::int64_t{1}}}});
  auto const result = write.finish();
  ASSERT_TRUE(post_ok(result, "write out of range"));
  ASSERT_EQ((*result)->results.size(), 3U);
  for(auto const &entry : (*result)->results) {
    EXPECT_EQ(entry.outcome, Outcome::coerced) << entry.id;
  }
  EXPECT_DOUBLE_EQ(real_value((*result)->results[0].value), 50e3);
  EXPECT_DOUBLE_EQ(real_value((*result)->results[1].value), 0.0);
  EXPECT_EQ(std::get<std::int64_t>((*result)->results[2].value), 2);
  auto read_only = post_write(*runner, {{Id{"calibration.active"}, Value{std::string{"SOLT"}}}});
  auto const refused = read_only.finish();
  ASSERT_TRUE(post_ok(refused, "write the calibration"));
  EXPECT_EQ((*refused)->results[0].outcome, Outcome::rejected);
}

TEST_F(SimVna, ASimVnaFullSelectionAddsS12AndS22AndChangesTheSchema) {
  runner->watch();
  auto write = post_write(*runner, {{Id{"s_parameters.select"}, Value{std::string{"full"}}}});
  auto const result = write.finish();
  ASSERT_TRUE(post_ok(result, "select full"));
  EXPECT_TRUE((*result)->schema_changed);
  auto const frame = frame_of(2);
  ASSERT_TRUE(frame.has_value());
  ASSERT_EQ(frame->channels.size(), 4U);
  EXPECT_EQ(frame->channels[2].id, "s12");
  EXPECT_EQ(frame->channels[3].id, "s22");
  auto const &s21 = complex_channel(*frame, 1);
  auto const &s12 = complex_channel(*frame, 2);
  EXPECT_NEAR(db_of(s21[250]), db_of(s12[250]), 0.1); // a reciprocal network
}

TEST_F(SimVna, ASimVnaStoppedSweepsOnlyWhenArmed) {
  auto write = post_write(*runner, {{Id{"continuous"}, Value{false}}});
  ASSERT_TRUE(post_ok(write.finish(), "stop"));
  runner->watch();
  clock.advance(5s);
  EXPECT_FALSE(recorder.wait_for([&] { return recorder.count("frame") >= 1; }, 300ms));
  auto single = post_run(*runner, Id{"single_sweep"}, {});
  ASSERT_TRUE(post_ok(single.finish(), "single sweep"));
  EXPECT_TRUE(advance_until([&] { return recorder.count("frame") >= 1; }, 5000ms));
}

// With the tone at +100 kHz.
std::vector<std::complex<float>> iq_block(Values changes) {
  class OneFrame final : public Sink {
  public:
    void report(double /*fraction*/, std::string_view /*note*/) override {}
    void busy_until(SteadyTime /*end*/, std::string_view /*note*/) override {}
    void not_busy() override {}
    [[nodiscard]] StopReason stop_requested() const override { return samples.empty() ? StopReason::none : StopReason::pause; }
    void frame(Frame frame) override { samples = std::get<std::vector<std::complex<float>>>(frame.channels.at(0).data); }
    void changed(Values /*values*/, std::uint64_t /*sequence*/) override {}
    void schema_changed() override {}
    std::vector<std::complex<float>> samples;
  } sink;
  SteadyClock const clock;
  auto const device = make_sim_analyzer(clock, SimOptions{});
  EXPECT_TRUE(device->write({{Id{"mode"}, Value{std::string{"iq"}}}}, sink).has_value());
  if(std::ranges::none_of(changes, [](auto const &change) { return change.first == Id{"tone.level"}; })) {
    changes.insert(changes.begin(), {Id{"tone.level"}, Value{0.0}}); // full scale
  }
  changes.insert(changes.begin(), {Id{"tone.frequency"}, Value{100.1e6}});
  auto const report = device->write(changes, sink);
  EXPECT_TRUE(report.has_value() && std::ranges::all_of(report->results, [](auto const &result) { return result.outcome == Outcome::applied; }));
  EXPECT_TRUE(device->acquire(sink).has_value());
  return sink.samples;
}

// From the phase step, at the default 1 MS/s.
std::vector<double> frequencies(std::vector<std::complex<float>> const &samples) {
  std::vector<double> values;
  values.reserve(samples.size());
  for(std::size_t index = 1; index < samples.size(); ++index) {
    values.push_back(std::arg(samples[index] * std::conj(samples[index - 1])) * 1e6 / (2 * std::numbers::pi));
  }
  return values;
}

std::pair<double, double> range_of(std::vector<double> const &values) {
  auto const [low, high] = std::ranges::minmax_element(values);
  return {*low, *high};
}

std::vector<double> magnitudes(std::vector<std::complex<float>> const &samples) {
  std::vector<double> values;
  values.reserve(samples.size());
  for(auto const &sample : samples) {
    values.push_back(std::abs(sample));
  }
  return values;
}

TEST(SimModulation, TheUnmodulatedToneHasOneFrequencyAndFullScale) {
  auto const samples = iq_block({});
  auto const [low, high] = range_of(frequencies(samples));
  EXPECT_NEAR(low, 1e5, 1e3);
  EXPECT_NEAR(high, 1e5, 1e3);
  EXPECT_NEAR(range_of(magnitudes(samples)).first, 1, 0.01);
}

TEST(SimModulation, TheToneLevelActsInIq) {
  auto const samples = iq_block({{Id{"tone.level"}, Value{-20.0}}});
  EXPECT_NEAR(std::abs(samples.at(0)), 0.1, 0.01);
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

TEST(SimModulation, TheNoiseIsAtMinus60dBFS) {
  double power = 0;
  auto const samples = iq_block({{Id{"tone.level"}, Value{-100.0}}});
  for(auto const &sample : samples) {
    power += std::norm(sample);
  }
  EXPECT_NEAR(10 * std::log10(power / static_cast<double>(samples.size())), -60, 0.5);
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

TEST(SimModulation, AmHasTheDepthAndTheRate) {
  auto const samples =
      iq_block({{Id{"tone.modulation"}, Value{std::string{"am"}}}, {Id{"tone.am.depth"}, Value{25.0}}, {Id{"tone.am.rate"}, Value{2000.0}}});
  auto const [low, high] = range_of(magnitudes(samples));
  EXPECT_NEAR((high - low) / (high + low), 0.25, 0.01);
  EXPECT_NEAR(high, 1, 0.01);
  // a sine from 0: the peak a quarter period in, the trough at three quarters
  EXPECT_NEAR(std::abs(samples[125]), 1, 0.01);
  EXPECT_NEAR(std::abs(samples[375]), 0.6, 0.01);
}

TEST(SimModulation, FmSwingsTheFrequencyByTheDeviation) {
  auto const samples =
      iq_block({{Id{"tone.modulation"}, Value{std::string{"fm"}}}, {Id{"tone.fm.deviation"}, Value{30e3}}, {Id{"tone.fm.rate"}, Value{2000.0}}});
  auto const swing = frequencies(samples);
  EXPECT_NEAR(range_of(swing).first, 1e5 - 30e3, 1.5e3);
  EXPECT_NEAR(range_of(swing).second, 1e5 + 30e3, 1.5e3);
  EXPECT_NEAR(swing[250], 1e5 - 30e3, 1.5e3); // half a period after the upper end
}

TEST(SimModulation, PmSwingsThePhaseByTheDeviation) {
  auto const samples =
      iq_block({{Id{"tone.modulation"}, Value{std::string{"pm"}}}, {Id{"tone.pm.deviation"}, Value{1.5}}, {Id{"tone.pm.rate"}, Value{2000.0}}});
  std::vector<double> phase;
  phase.reserve(samples.size());
  for(std::size_t index = 0; index < samples.size(); ++index) {
    auto const carrier = std::polar(1.0F, static_cast<float>(2 * std::numbers::pi * 0.1 * static_cast<double>(index)));
    phase.push_back(std::arg(samples[index] * std::conj(carrier)));
  }
  EXPECT_NEAR(range_of(phase).first, -1.5, 0.02);
  EXPECT_NEAR(range_of(phase).second, 1.5, 0.02);
}

TEST(SimModulation, PskHoldsOneOfFourPhasesForASymbol) {
  auto const samples = iq_block({{Id{"tone.modulation"}, Value{std::string{"psk"}}}, {Id{"tone.psk.symbol_rate"}, Value{10000.0}}});
  std::array<int, 4> seen{};
  for(std::size_t symbol = 0; symbol < 40; ++symbol) {
    std::optional<std::complex<float>> first;
    for(std::size_t index = (symbol * 100) + 1; index < (symbol * 100) + 99; ++index) {
      auto const carrier = std::polar(1.0F, static_cast<float>(2 * std::numbers::pi * 0.1 * static_cast<double>(index)));
      auto const state = samples[index] * std::conj(carrier);
      first = first.value_or(state);
      ASSERT_LT(std::abs(state - *first), 0.02) << symbol;
    }
    int const quadrant = (first->real() > 0 ? 0 : 1) + (first->imag() > 0 ? 0 : 2);
    EXPECT_NEAR(std::abs(first->real()), std::sqrt(0.5), 0.02);
    ++seen.at(static_cast<std::size_t>(quadrant));
  }
  EXPECT_TRUE(std::ranges::all_of(seen, [](int count) { return count > 0; }));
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

TEST(SimIq, ThePauseBetweenTwoAcquiresIsLostFromTheStream) {
  class OneBlock final : public Sink {
  public:
    std::optional<Frame> block;
    void report(double /*fraction*/, std::string_view /*note*/) override {}
    void busy_until(SteadyTime /*end*/, std::string_view /*note*/) override {}
    void not_busy() override {}
    [[nodiscard]] StopReason stop_requested() const override { return block.has_value() ? StopReason::pause : StopReason::none; }
    void frame(Frame frame) override { block = std::move(frame); }
    void changed(Values /*values*/, std::uint64_t /*sequence*/) override {}
    void schema_changed() override {}
  };
  ManualClock const clock;
  SilentProgress progress;
  auto const device = make_sim_analyzer(clock, {});
  ASSERT_TRUE(device->write({{Id{"mode"}, Value{std::string{"iq"}}}}, progress).has_value());
  auto const next = [&] {
    OneBlock sink;
    EXPECT_TRUE(device->acquire(sink).has_value());
    return sink.block.value_or(Frame{});
  };
  Frame const first = next();
  EXPECT_FALSE(first.gap);
  std::this_thread::sleep_for(300ms);
  Frame const late = next();
  EXPECT_TRUE(late.gap);
  EXPECT_GE(std::get<Grid>(late.x.points).start - std::get<Grid>(first.x.points).stop, 0.25);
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
