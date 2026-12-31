#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "hw_tinysa_fixture.hpp"

#include "rfbench/device/clock.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/test_support/hw_tiers.hpp"
#include "rfbench/test_support/quiet_host.hpp"

namespace {

using namespace hw_tinysa_test;

// Needs the setup tinysa_antenna.
TEST_F(TinySaHardware, ATinySaSweepsTheFmBand) {
  if(!test_support::rf_setup("tinysa_antenna")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=tinysa_antenna is not set (an antenna on the RF port)";
  }
  open();
  // The auto attenuator flips between 0 and 30 dB across sessions. At RBW 10 kHz and 0 dB the FM stations stand 18-25 dB
  // over the -111 dBm median; with the LNA on the floor would dip below -120 dBm.
  expect_write_ok({{Id{"sweep.start"}, Value{88e6}},
                   {Id{"sweep.stop"}, Value{108e6}},
                   {Id{"sweep.center"}, Value{98e6}},
                   {Id{"sweep.span"}, Value{20e6}},
                   {Id{"sweep.points"}, Value{std::int64_t{450}}},
                   {Id{"rbw"}, Value{10e3}},
                   {Id{"rbw.auto"}, Value{false}},
                   {Id{"attenuation"}, Value{0.0}},
                   {Id{"attenuation.auto"}, Value{false}},
                   {Id{"sweep_time"}, Value{0.5}},
                   {Id{"preamp"}, Value{false}},
                   {Id{"spur_removal"}, Value{std::string{"auto"}}},
                   {Id{"continuous"}, Value{true}}},
                  "the parameter matrix and the FM front end");
  BenchSink sink;
  sink.pause_after_frames(1); // one scan, then acquire returns
  auto const acquired = device->acquire(sink);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U) << "the scan delivered no frame";
  auto const &frame = *frames[0];
  EXPECT_EQ(frame.stream, "spectrum");
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 88e6);
  EXPECT_DOUBLE_EQ(grid->stop, 108e6);
  ASSERT_GT(grid->count, 10U);
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  auto const *data = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_TRUE(data != nullptr);
  ASSERT_EQ(data->size(), grid->count);

  std::vector<float> levels = *data; // inside -120..-10 dBm
  for(float const level : levels) {
    ASSERT_TRUE(std::isfinite(level)) << level;
    EXPECT_GE(level, -120.0F);
    EXPECT_LE(level, -10.0F);
  }
  std::ranges::sort(levels);
  float const median = levels[levels.size() / 2];
  float const highest = *std::ranges::max_element(*data);
  EXPECT_GE(highest, median + 15.0F) << "no FM station 15 dB above the median of 88-108 MHz";
}

TEST_F(TinySaHardware, ATinySaZeroSpanScanHasATimeAxis) {
  open();
  auto const before = device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.points"}, Id{"rbw"}, Id{"sweep_time"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  double const start0 = std::get<double>(before->at(0).second);
  double const stop0 = std::get<double>(before->at(1).second);
  auto const points0 = std::get<std::int64_t>(before->at(2).second);
  double const rbw0 = std::get<double>(before->at(3).second);
  double const sweep_time0 = std::get<double>(before->at(4).second);
  restore_settings = {{Id{"sweep.start"}, Value{start0}},
                      {Id{"sweep.stop"}, Value{stop0}},
                      {Id{"sweep.points"}, Value{points0}},
                      {Id{"rbw"}, Value{rbw0}},
                      {Id{"sweep_time"}, Value{sweep_time0}}};

  auto const report = device->write({{Id{"sweep.start"}, Value{100e6}},
                                     {Id{"sweep.stop"}, Value{100e6}},
                                     {Id{"sweep.points"}, Value{std::int64_t{50}}},
                                     {Id{"rbw"}, Value{10e3}},
                                     {Id{"sweep_time"}, Value{0.2}}},
                                    progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  for(auto const &result : report->results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  auto const time_result = std::ranges::find_if(report->results, [](WriteResult const &result) { return result.id == "sweep_time"; });
  ASSERT_NE(time_result, report->results.end());
  double const held_s = std::get<double>(time_result->value); // the device's answer; the frame's x ends there

  BenchSink sink;
  sink.pause_after_frames(1);
  auto const start = std::chrono::steady_clock::now();
  auto const acquired = device->acquire(sink);
  std::println("[M] a zero-span scan of {} s took {:.3f} s", held_s, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U) << "the scan delivered no frame";
  auto const &frame = *frames[0];
  EXPECT_EQ(frame.x.unit, "s");
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 0.0);
  EXPECT_DOUBLE_EQ(grid->stop, held_s);
  EXPECT_EQ(grid->count, 50U);
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  auto const *data = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_TRUE(data != nullptr);
  ASSERT_EQ(data->size(), 50U);
  for(float const level : *data) {
    EXPECT_TRUE(std::isfinite(level)) << level;
  }
  std::println("[M] zero-span axis 0 to {:.3f} s, {} points", grid->stop, grid->count);
}

// Needs the setup tinysa_antenna. RBW 300 kHz holds an FM station's whole ±75 kHz deviation, so its envelope is flat.
TEST_F(TinySaHardware, ATinySaZeroSpanAtAnFmStationAgreesWithTheSpectrumPeak) {
  if(!test_support::rf_setup("tinysa_antenna")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=tinysa_antenna is not set (an antenna on the RF port)";
  }
  open();
  // as the session found them; the auto states hold no value until a write sets them
  auto const before =
      device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.points"}, Id{"rbw"}, Id{"attenuation"}, Id{"sweep_time"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {
      {Id{"sweep.start"}, Value{std::get<double>(before->at(0).second)}},        {Id{"sweep.stop"}, Value{std::get<double>(before->at(1).second)}},
      {Id{"sweep.points"}, Value{std::get<std::int64_t>(before->at(2).second)}}, {Id{"rbw"}, Value{std::get<double>(before->at(3).second)}},
      {Id{"attenuation"}, Value{std::get<double>(before->at(4).second)}},        {Id{"sweep_time"}, Value{std::get<double>(before->at(5).second)}}};
  expect_write_ok({{Id{"sweep.start"}, Value{88e6}},
                   {Id{"sweep.stop"}, Value{108e6}},
                   {Id{"sweep.points"}, Value{std::int64_t{450}}},
                   {Id{"rbw"}, Value{300e3}},
                   {Id{"rbw.auto"}, Value{false}},
                   {Id{"attenuation"}, Value{0.0}},
                   {Id{"attenuation.auto"}, Value{false}},
                   {Id{"sweep_time"}, Value{0.5}}},
                  "the FM band at RBW 300 kHz");
  BenchSink sink;
  sink.pause_after_frames(1);
  auto const spectrum_run = device->acquire(sink);
  ASSERT_TRUE(spectrum_run.has_value()) << spectrum_run.error().message;
  auto const spectrum_frames = sink.frames();
  ASSERT_EQ(spectrum_frames.size(), 1U);
  auto const &spectrum = *spectrum_frames[0];
  auto const *spectrum_grid = std::get_if<Grid>(&spectrum.x.points);
  auto const *spectrum_levels = std::get_if<std::vector<float>>(&spectrum.channels[0].data);
  ASSERT_TRUE(spectrum_grid != nullptr);
  ASSERT_TRUE(spectrum_levels != nullptr);
  auto const peak = std::ranges::max_element(*spectrum_levels);
  auto const peak_index = static_cast<std::size_t>(peak - spectrum_levels->begin());
  double const peak_hz = spectrum_grid->start + ((spectrum_grid->stop - spectrum_grid->start) * static_cast<double>(peak_index) /
                                                 static_cast<double>(spectrum_grid->count - 1));
  double const peak_dbm = *peak;
  std::println("[fm] the spectrum peaks at {:.3f} MHz with {:.1f} dBm", peak_hz / 1e6, peak_dbm);
  if(peak_dbm < -90.0) {
    GTEST_SKIP() << "no clear station on the antenna (the bench's signals are intermittent)";
  }

  expect_write_ok({{Id{"sweep.center"}, Value{peak_hz}}, {Id{"sweep.span"}, Value{0.0}}}, "the zero span at the station");
  BenchSink zero_sink;
  zero_sink.pause_after_frames(1);
  auto const zero_run = device->acquire(zero_sink);
  ASSERT_TRUE(zero_run.has_value()) << zero_run.error().message;
  auto const zero_frames = zero_sink.frames();
  ASSERT_EQ(zero_frames.size(), 1U);
  auto const &zero = *zero_frames[0];
  EXPECT_EQ(zero.x.unit, "s");
  auto const *zero_levels = std::get_if<std::vector<float>>(&zero.channels[0].data);
  ASSERT_TRUE(zero_levels != nullptr);
  ASSERT_GT(zero_levels->size(), 10U);
  std::vector<float> sorted(zero_levels->begin(), zero_levels->end());
  std::ranges::sort(sorted);
  double const median_dbm = sorted[sorted.size() / 2];
  auto const zero_peak = std::ranges::max_element(*zero_levels);
  std::println("[zero] the zero-span peak at the station is {:.1f} dBm (median {:.1f}) over {} points", *zero_peak, median_dbm, sorted.size());
  EXPECT_LE(std::abs(median_dbm - peak_dbm), 4.0) << "the zero-span median and the spectrum peak disagree by more than 4 dB";
}

// At the median of the device's own noise the noise crosses the level all the time, whatever the input carries.
TEST_F(TinySaHardware, ATinySaZeroSpanVideoTriggerAtTheNoiseLevelFiresAtOnce) {
  open();
  auto const before =
      device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.points"}, Id{"rbw"}, Id{"attenuation"}, Id{"sweep_time"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"sweep.start"}, before->at(0).second},  {Id{"sweep.stop"}, before->at(1).second},
                      {Id{"sweep.points"}, before->at(2).second}, {Id{"rbw"}, before->at(3).second},
                      {Id{"attenuation"}, before->at(4).second},  {Id{"sweep_time"}, before->at(5).second},
                      {Id{"trigger.mode"}, Value{"auto"}}};
  expect_write_ok({{Id{"sweep.center"}, Value{100e6}},
                   {Id{"sweep.span"}, Value{0.0}},
                   {Id{"sweep_time"}, Value{0.1}},
                   {Id{"attenuation"}, Value{31.0}},
                   {Id{"trigger.mode"}, Value{"auto"}}},
                  "the zero span on the device's noise");
  BenchSink free_running;
  free_running.pause_after_frames(1);
  ASSERT_TRUE(device->acquire(free_running).has_value());
  ASSERT_EQ(free_running.frames().size(), 1U);
  auto noise = std::get<std::vector<float>>(free_running.frames()[0]->channels[0].data);
  std::ranges::sort(noise);
  double const median_dbm = noise.at(noise.size() / 2);
  std::println("[trig] the noise is {:.1f} to {:.1f} dBm, median {:.1f}", noise.front(), noise.back(), median_dbm);
  expect_write_ok({{Id{"trigger.level"}, Value{median_dbm}}, {Id{"trigger.mode"}, Value{"normal"}}}, "the trigger at the noise's median");
  BenchSink sink;
  sink.pause_after_frames(1);
  auto const start = std::chrono::steady_clock::now();
  auto const run = device->acquire(sink);
  double const elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  std::println("[trig] the triggered zero-span frame arrived after {:.3f} s", elapsed);
  ASSERT_TRUE(run.has_value()) << run.error().message;
  ASSERT_EQ(sink.frames().size(), 1U) << "the triggered zero-span scan delivered no frame";
  EXPECT_LE(elapsed, 10.0) << "the trigger did not fire within 10 s";
  expect_write_ok({{Id{"trigger.mode"}, Value{"auto"}}}, "trigger back to auto");
}

TEST_F(TinySaHardware, ATinySaScanLongerThanTenSecondsReportsBusy) {
  open();
  expect_write_ok({{Id{"sweep.start"}, Value{93e6}}, {Id{"sweep.stop"}, Value{103e6}}, {Id{"rbw"}, Value{3000.0}}, {Id{"sweep_time"}, Value{12.0}}},
                  "a sweep over ten seconds"); // the device takes max(sweeptime, span/RBW): 10 MHz at 3 kHz needs ~14 s
  auto const start = std::chrono::steady_clock::now();
  BenchSink sink;
  sink.pause_after_frames(1);
  auto const acquired = device->acquire(sink);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const scan_seconds = std::chrono::duration<double>(frames[0]->time - frames[0]->time_start).count();
  EXPECT_GT(scan_seconds, 10.0) << "the scan was " << scan_seconds << " s: not longer than ten seconds";
  auto const busy_ends = sink.busy_ends();
  ASSERT_FALSE(busy_ends.empty()) << "a long scan reports busy";
  EXPECT_GE(busy_ends[0] - start, 10s) << "the first busy_until is the estimate from the device's sweeptime";
  EXPECT_LE(busy_ends[0] - start, 25s);
  auto const furthest = *std::ranges::max_element(busy_ends);
  EXPECT_GT(std::chrono::duration<double>(furthest - start).count(), 10.0) << "busy ended too early";
  auto const not_busy_after_long = sink.not_busy_count();
  EXPECT_GT(not_busy_after_long, 0U) << "the scan's end clears busy";

  // New settings: the estimate is the device's 462 ms × 1.2 + 0.5 s, not the long scan's duration.
  expect_write_ok({{Id{"sweep.center"}, Value{98e6}},
                   {Id{"sweep.span"}, Value{1e6}},
                   {Id{"sweep.points"}, Value{std::int64_t{200}}},
                   {Id{"rbw.auto"}, Value{true}},
                   {Id{"sweep_time"}, Value{0.1}}},
                  "a short sweep");
  sink.pause_after_frames(2);
  auto const short_acquired = device->acquire(sink);
  ASSERT_TRUE(short_acquired.has_value()) << short_acquired.error().message;
  ASSERT_EQ(sink.frame_count(), 2U);
  EXPECT_EQ(sink.busy_ends().size(), busy_ends.size()) << "the short scan announced busy";
  EXPECT_EQ(sink.not_busy_count(), not_busy_after_long);
}

TEST_F(TinySaHardware, ATinySaScansOnceWhenArmed) {
  open();
  expect_write_ok({{Id{"sweep.center"}, Value{98e6}},
                   {Id{"sweep.span"}, Value{1e6}},
                   {Id{"sweep.points"}, Value{std::int64_t{200}}},
                   {Id{"rbw.auto"}, Value{true}},
                   {Id{"sweep_time"}, Value{0.1}},
                   {Id{"continuous"}, Value{false}}},
                  "a short stopped sweep");
  BenchSink sink;
  std::jthread guard{[&](std::stop_token const &stop) { // acquire must return by itself; this only bounds a failure
    for(int i = 0; i < 200 && !stop.stop_requested(); ++i) {
      std::this_thread::sleep_for(100ms);
    }
    sink.request_close();
  }};
  auto const stopped = device->acquire(sink);
  ASSERT_TRUE(stopped.has_value()) << stopped.error().message;
  EXPECT_EQ(sink.frame_count(), 0U) << "stopped: acquire returns without a scan";
  auto const armed = device->run("single_sweep", {}, progress);
  ASSERT_TRUE(armed.has_value()) << armed.error().message;
  auto const scanned = device->acquire(sink);
  guard.request_stop();
  ASSERT_TRUE(scanned.has_value()) << scanned.error().message;
  EXPECT_EQ(sink.frame_count(), 1U) << "an armed acquire delivers exactly one frame and returns";
}

TEST_F(TinySaHardware, ACloseDuringAThirtySecondScanReturnsWithin200MsAndTheNextOpenWaits) {
  open();
  // With RBW 30 kHz on 20 MHz the device needs 2 s, so 30 s holds.
  expect_write_ok({{Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw"}, Value{30e3}}, {Id{"sweep_time"}, Value{30.0}}},
                  "a 30 s sweep");
  BenchSink sink;
  Result<void> acquired = Result<void>{};
  std::thread scanner([&] { acquired = device->acquire(sink); });
  ASSERT_TRUE(sink.wait_busy(10000ms)) << "the 30 s scan never announced busy";
  std::this_thread::sleep_for(5000ms); // the scan runs; the device is deaf
  auto const close_start = std::chrono::steady_clock::now();
  sink.request_close();
  scanner.join();
  auto const close_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - close_start).count();
  EXPECT_LE(close_ms, 200) << "close took " << close_ms << " ms";
  ASSERT_FALSE(acquired.has_value()) << "acquire on close answers cancelled";
  EXPECT_EQ(acquired.error().code, Code::cancelled);

  device.reset(); // the destructor does not wait for the deaf device
  auto const reopen_start = std::chrono::steady_clock::now();
  auto reopened = open_device(false);
  auto const reopen_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - reopen_start).count();
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  std::println("reopen after close during a scan: {:.2f} s", reopen_seconds);
  // Firmware that stays deaf until the scan ends makes the open wait; firmware that answers at once opens within 2 s.
  if(reopen_seconds > 2.5) {
    EXPECT_GT(reopen_seconds, 15.0) << "the next open neither answered at once nor waited for the scan to end";
    auto const ends = progress.busy_ends();
    EXPECT_TRUE(std::ranges::find(ends, SteadyTime::max()) != ends.end()) << "the waiting open did not report busy_until(max)";
  }
  auto const battery = reopened.value()->read({Id{"battery"}}, progress); // and the reopened device answers
  EXPECT_TRUE(battery.has_value()) << battery.error().message;
  device = std::move(*reopened);
}

class RunnerRecorder final : public RunnerEvents {
public:
  // What a predicate reads changed outside an event.
  void notify() {
    {
      std::scoped_lock const lock{mutex};
    }
    condition.notify_all();
  }
  void schema([[maybe_unused]] Schema schema, [[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {
    bump("schema");
  }
  void values(Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {
    {
      std::scoped_lock const lock{mutex};
      value_events.push_back(std::move(values));
    }
    condition.notify_all();
  }
  void frame(std::shared_ptr<Frame const> frame) override {
    {
      std::scoped_lock const lock{mutex};
      ++received_frames;
      frame_times.push_back(std::chrono::steady_clock::now());
      last_frame = std::move(frame);
    }
    condition.notify_all();
  }
  void busy(std::optional<SteadyTime> until, std::string note) override {
    {
      std::scoped_lock const lock{mutex};
      ++busy_events;
      busy_log.emplace_back(until, std::move(note));
    }
    condition.notify_all();
  }
  void unresponsive([[maybe_unused]] std::optional<SteadyTime> since) override { unresponsive_reported.store(true); }
  void progress([[maybe_unused]] OperationId operation, [[maybe_unused]] double fraction, [[maybe_unused]] std::string note) override {}
  void closed([[maybe_unused]] std::optional<Error> reason) override { bump("closed"); }

  void bump(char const *kind) {
    {
      std::scoped_lock const lock{mutex};
      if(kind == std::string_view{"schema"}) {
        ++schema_count;
      } else if(kind == std::string_view{"busy"}) {
        ++busy_events;
      } else {
        ++close_events;
      }
    }
    condition.notify_all();
  }

  [[nodiscard]] std::size_t frame_count() {
    std::scoped_lock const lock{mutex};
    return received_frames;
  }

  [[nodiscard]] std::vector<double> frame_intervals() {
    std::scoped_lock const lock{mutex};
    std::vector<double> out;
    for(std::size_t i = 1; i < frame_times.size(); ++i) {
      out.push_back(std::chrono::duration<double>(frame_times[i] - frame_times[i - 1]).count());
    }
    return out;
  }

  // The predicate runs under mutex: one that called frame_count() would lock it again and hang.
  [[nodiscard]] bool wait_frames(std::size_t wanted, std::chrono::milliseconds timeout) {
    std::unique_lock lock{mutex};
    return condition.wait_for(lock, timeout, [this, wanted] { return received_frames >= wanted; });
  }

  template <class Predicate> bool wait_for(Predicate &&predicate, std::chrono::milliseconds timeout = 10000ms) {
    std::unique_lock lock{mutex};
    return condition.wait_for(lock, timeout, std::forward<Predicate>(predicate));
  }

  [[nodiscard]] bool saw_value(Id const &id, Value const &wanted) {
    std::scoped_lock const lock{mutex};
    for(auto const &event : value_events) {
      for(auto const &[value_id, value] : event) {
        if(value_id == id && same_value(value, wanted)) {
          return true;
        }
      }
    }
    return false;
  }

  // Busy events with no end (time_point::max). No lock: a wait_for predicate already holds the mutex.
  [[nodiscard]] std::size_t trigger_wait_count_locked() {
    std::size_t count = 0;
    for(auto const &[until, note] : busy_log) {
      if(note == "waiting for trigger" && until.has_value() && *until == SteadyTime::max()) {
        ++count;
      }
    }
    return count;
  }

  std::mutex mutex;
  std::condition_variable condition;
  std::atomic<bool> unresponsive_reported{false};
  std::size_t schema_count = 0;
  std::size_t received_frames = 0;
  std::size_t busy_events = 0;
  std::size_t close_events = 0;
  std::vector<std::pair<std::optional<SteadyTime>, std::string>> busy_log;
  std::vector<Values> value_events;
  std::vector<SteadyTime> frame_times;
  std::shared_ptr<Frame const> last_frame;
};

TEST_F(TinySaHardware, ATinySaFrameIntervalIsWithinTenPercentOfItsSweep) {
  open();
  expect_write_ok({{Id{"sweep.start"}, Value{90e6}},
                   {Id{"sweep.stop"}, Value{110e6}},
                   {Id{"sweep.points"}, Value{std::int64_t{450}}},
                   {Id{"rbw.auto"}, Value{true}}, // not the narrow RBW an earlier test left
                   {Id{"sweep_time"}, Value{0.2}}},
                  "the 90-110 MHz window at 0.2 s");
  // From the command's write to the output's read.
  BenchSink sink;
  sink.pause_after_frames(1);
  auto const acquired = device->acquire(sink);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const bare = sink.frames();
  ASSERT_EQ(bare.size(), 1U) << "the bare scanraw delivered no frame";
  double const bare_s = std::chrono::duration<double>(bare[0]->time - bare[0]->time_start).count();
  ASSERT_GT(bare_s, 0.0);
  std::println("[M] one bare scanraw took {:.3f} s", bare_s);

  RunnerRecorder recorder;
  SteadyClock const clock;
  auto runner = std::make_unique<DeviceRunner>(
      nullptr, std::move(device), std::make_unique<rfbench::test_support::QuietHost>(std::filesystem::temp_directory_path()), recorder, clock);
  runner->watch();
  ASSERT_TRUE(recorder.wait_frames(5, 30000ms)) << "fewer than 5 frames in the runner";
  auto const all = recorder.frame_intervals();
  ASSERT_GE(all.size(), 4U);
  std::vector<double> const intervals(all.begin(), all.begin() + 4); // a 6th frame may already have arrived
  double const mean = std::ranges::fold_left(intervals, 0.0, std::plus<>{}) / static_cast<double>(intervals.size());
  std::println("[M] the mean frame interval is {:.3f} s", mean);
  EXPECT_LE(mean, 1.1 * bare_s) << "the mean frame interval is more than 10 % over the bare scanraw";
  runner->close();
}

TEST_F(TinySaHardware, ATinySaRunsInARunnerForSixtySeconds) {
  open();
  // A 100 kHz window needs 0.4 s even at RBW 1 kHz, so the manual 2 s sweep time rules whatever ran before.
  expect_write_ok({{Id{"sweep.start"}, Value{98e6}}, {Id{"sweep.stop"}, Value{98.1e6}}, {Id{"rbw"}, Value{3000.0}}, {Id{"sweep_time"}, Value{2.0}}},
                  "the bounded scan setup");
  RunnerRecorder recorder;
  SteadyClock const clock;
  auto runner = std::make_unique<DeviceRunner>(
      nullptr, std::move(device), std::make_unique<rfbench::test_support::QuietHost>(std::filesystem::temp_directory_path()), recorder, clock);

  auto const start = std::chrono::steady_clock::now();
  runner->watch();
  ASSERT_TRUE(recorder.wait_frames(1, 15000ms)) << "no frame while watched";

  std::atomic<int> write_state{0}; // 0 pending, 1 ok, 2 failed
  runner->write({{Id{"rbw"}, Value{1000.0}}}, [&](Result<WriteReport> report) {
    write_state.store(report.has_value() ? 1 : 2);
    recorder.notify();
  });
  ASSERT_TRUE(recorder.wait_for([&] { return write_state.load() != 0; }, 30000ms)) << "the write never finished";
  ASSERT_EQ(write_state.load(), 1) << "the write during a scan failed";

  auto const elapsed_at = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
  // after 15 s acquire scans only when armed
  while(elapsed_at() < 15.0) {
    std::this_thread::sleep_for(100ms);
  }
  std::atomic<int> off_state{0};
  runner->write({{Id{"continuous"}, Value{false}}}, [&](Result<WriteReport> report) {
    off_state.store(report.has_value() ? 1 : 2);
    recorder.notify();
  });
  ASSERT_TRUE(recorder.wait_for([&] { return off_state.load() != 0; }, 30000ms)) << "the continuous write never finished";
  ASSERT_EQ(off_state.load(), 1);

  while(elapsed_at() < 55.0) { // the off stretch: no new frames come
    std::this_thread::sleep_for(100ms);
  }
  EXPECT_GE(recorder.frame_count(), 2U) << "frames during the watched run";
  EXPECT_FALSE(recorder.unresponsive_reported.load()) << "the runner reported the device unresponsive";
  EXPECT_TRUE(recorder.saw_value(Id{"rbw"}, Value{1000.0})) << "the write's values did not arrive";
  std::this_thread::sleep_for(3000ms); // let a scan that was pending when continuous went off finish and deliver
  auto const frames_after_off = recorder.frame_count();
  std::this_thread::sleep_for(4000ms);
  EXPECT_EQ(recorder.frame_count(), frames_after_off) << "frames come after continuous off";
  runner->close();
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.close_events >= 1; }, 5000ms)) << "close did not end the runner";
}

TEST_F(TinySaHardware, ATinySaZeroSpanTriggerWaitsAndCloseEndsTheWait) {
  open();
  auto const before =
      device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.points"}, Id{"rbw"}, Id{"attenuation"}, Id{"sweep_time"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  restore_settings = {{Id{"sweep.start"}, before->at(0).second},  {Id{"sweep.stop"}, before->at(1).second},
                      {Id{"sweep.points"}, before->at(2).second}, {Id{"rbw"}, before->at(3).second},
                      {Id{"attenuation"}, before->at(4).second},  {Id{"sweep_time"}, before->at(5).second},
                      {Id{"trigger.mode"}, Value{"auto"}}}; // the device reports no trigger state: the restore writes auto
  // A trigger level above every level the antenna can bring.
  expect_write_ok({{Id{"sweep.center"}, Value{100e6}},
                   {Id{"sweep.span"}, Value{0.0}},
                   {Id{"sweep_time"}, Value{0.1}},
                   {Id{"trigger.level"}, Value{60.0}},
                   {Id{"trigger.mode"}, Value{"normal"}}},
                  "the zero span waiting for its trigger");
  RunnerRecorder recorder;
  SteadyClock const clock;
  auto runner = std::make_unique<DeviceRunner>(
      nullptr, std::move(device), std::make_unique<rfbench::test_support::QuietHost>(std::filesystem::temp_directory_path()), recorder, clock);
  device = nullptr; // the runner owns the device now; the reopen at the end hands it back for the restore
  // EXPECT from here on, not ASSERT: a failure must still reach the reopen, so that the teardown restores trigger.mode.
  runner->watch();
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.trigger_wait_count_locked() > 0; }, 15000ms)) << "the wait never announced";
  EXPECT_EQ(recorder.frame_count(), 0U) << "a waiting scan delivered a frame";
  // The runner pauses the acquire, the write discards the waiting scan and applies without a frame.
  std::atomic<int> auto_state{0};
  runner->write({{Id{"trigger.mode"}, Value{"auto"}}}, [&](Result<WriteReport> report) {
    auto_state.store(report.has_value() ? 1 : 2);
    recorder.notify();
  });
  EXPECT_TRUE(recorder.wait_for([&] { return auto_state.load() != 0; }, 30000ms)) << "the write never finished";
  EXPECT_EQ(auto_state.load(), 1) << "the write during the wait failed";
  EXPECT_EQ(recorder.frame_count(), 0U) << "the discarded scan delivered a frame";
  std::atomic<int> normal_state{0};
  runner->write({{Id{"trigger.mode"}, Value{"normal"}}}, [&](Result<WriteReport> report) {
    normal_state.store(report.has_value() ? 1 : 2);
    recorder.notify();
  });
  EXPECT_TRUE(recorder.wait_for([&] { return normal_state.load() != 0; }, 30000ms)) << "the write never finished";
  EXPECT_EQ(normal_state.load(), 1);
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.trigger_wait_count_locked() >= 2; }, 15000ms)) << "the wait did not announce again";
  // The close during the wait returns at once.
  auto const close_start = std::chrono::steady_clock::now();
  runner->close();
  double const close_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - close_start).count();
  std::println("[trig] the close during the wait took {:.3f} s", close_s);
  EXPECT_LE(close_s, 0.2) << "the close during the wait did not return within 200 ms";
  // The fixture's teardown writes restore_settings to this device.
  auto reopened = open_device(false);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  device = std::move(*reopened);
}

} // namespace
