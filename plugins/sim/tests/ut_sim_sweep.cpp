#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "sim_test.hpp"

#include "rfbench/device/clock.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/plugins/sim/sim_device.hpp"
#include "rfbench/test_support/latency.hpp"
#include "rfbench/test_support/runner_recorder.hpp"

namespace {

using namespace sim_test;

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

} // namespace
