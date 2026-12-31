#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "tinysa_fixture.hpp"
#include "tinysa_internal.hpp"

#include "rfbench/plugins/tinysa/tinysa_device.hpp"
#include "rfbench/test_support/quiet_host.hpp"

namespace {

using namespace tinysa_test;

Values short_window() {
  return {{Id{"sweep.center"}, Value{98e6}},
          {Id{"sweep.span"}, Value{1e6}},
          {Id{"sweep.points"}, Value{std::int64_t{200}}},
          {Id{"rbw.auto"}, Value{true}},
          {Id{"sweep_time"}, Value{0.1}}};
}

// The plugin does not know the device's mode after the open, so the first acquisition sends it.
TEST(TinySa, ATinySaAcquireSendsTheModeOnce) {
  auto stream = transport::replay(recording("ATinySaScansOnceWhenArmed"));
  ASSERT_TRUE(stream.has_value()) << stream.error().message;
  auto spy = std::make_unique<SpyStream>(std::move(*stream));
  SpyStream const &log = *spy;
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  progress.pause_after_frames(1); // one frame ends the call
  auto device = open_tinysa(std::move(spy), host, progress);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  auto changes = short_window(); // the recording holds it between the open and the scan
  auto const written = (*device)->write(changes, progress);
  ASSERT_TRUE(written.has_value()) << (written.has_value() ? "" : written.error().message);
  auto const acquired = (*device)->acquire(progress);
  ASSERT_TRUE(acquired.has_value()) << (acquired.has_value() ? "" : acquired.error().message);
  ASSERT_EQ(progress.frames().size(), 1U);
  auto const modes = std::ranges::count(log.writes, std::string{"mode low input\r"});
  EXPECT_EQ(modes, 1) << "the acquisition sent the mode " << modes << " times";
  auto const scan = std::ranges::count_if(log.writes, [](std::string const &write) { return write.starts_with("scanraw "); });
  EXPECT_EQ(scan, 1);
}

TEST(TinySa, ATinySaScanShowsThePointsItHasPrinted) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n"; // and none to the scan
  // 100 dB above -174 dBm and 101 dB: 3200 and 3232 of 1/32 dB; the third point has not come whole
  session.stream->arrived = std::string{"scanraw 88000000 108000000 450\r\n{x\x80\x0Cx\xA0\x0Cx\x80", 41};
  session.progress.pause_after_frames(1);
  session.progress.close_after_checks(100);
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = session.progress.frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_FALSE(frames[0]->complete);
  EXPECT_EQ(frames[0]->swept, 2U);
  EXPECT_EQ(std::get<Grid>(frames[0]->x.points).count, 450U);
  auto const &levels = std::get<std::vector<float>>(frames[0]->channels[0].data);
  ASSERT_EQ(levels.size(), 450U);
  EXPECT_FLOAT_EQ(levels[0], -74.0F);
  EXPECT_FLOAT_EQ(levels[1], -73.0F);
  EXPECT_TRUE(std::isnan(levels[2]));
}

// After a discarded trigger wait the empty block of the old scan stands in front of the new one.
TEST(TinySa, ATinySaEmptyBlockAheadOfARunningScanIsSkipped) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  session.stream->arrived = std::string{"scanraw 88000000 108000000 450\r\n{}{x\x80\x0Cx\xA0\x0C", 41};
  session.progress.pause_after_frames(1);
  session.progress.close_after_checks(100);
  ASSERT_TRUE(session.device->acquire(session.progress).has_value());
  auto const frames = session.progress.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &levels = std::get<std::vector<float>>(frames[0]->channels[0].data);
  EXPECT_FLOAT_EQ(levels[0], -74.0F);
  EXPECT_FLOAT_EQ(levels[1], -73.0F);
}

TEST(TinySa, ATinySaWithAnImpossibleSweepIsRefused) {
  for(std::string const sweep :
      {"nan 108000000 450", "88000000 inf 450", "108000000 88000000 450", "88000000 108000000 0", "88000000 108000000 1e18"}) {
    auto stream = std::make_unique<ScriptedStream>();
    stream->answers = open_answers();
    stream->answers["sweep"] = "sweep\r\n" + sweep + "\r\n";
    rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
    TestProgress progress;
    EXPECT_FALSE(open_tinysa(std::move(stream), host, progress, quick).has_value()) << sweep;
  }
}

// Each read runs a sweep of the device, reads and resumes.
TEST(TinySa, ATinySaChannelPowerIsReadAfterOneSweepOfTheDevice) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  auto &answers = session.stream->answers;
  for(auto const *command :
      {"measure channel_power 98000000 200000", "measure off", "waitscan 1", "resume", "sweep start 88000000", "sweep stop 108000000"}) {
    answers[command] = std::string{command} + "\r\n";
  }
  answers["channel"] = "channel\r\nchannel[1] : -98.1\r\nchannel[2] : -97.8\r\nchannel[3] : -99.0\r\n";
  EXPECT_EQ(session.value("measurement.channel_power").index(), 0U);
  EXPECT_EQ(session.sent("waitscan 1"), 0U) << "nothing is measured";
  EXPECT_EQ(session.set("measurement", Value{std::string{"channel_power"}}).outcome, Outcome::applied);
  auto const values =
      session.device->read(std::vector<Id>{"measurement.lower_power", "measurement.channel_power", "measurement.upper_power"}, session.progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), -98.1);
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(1).second), -97.8);
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(2).second), -99.0);
  EXPECT_EQ(session.sent("waitscan 1"), 1U);
  EXPECT_EQ(session.sent("resume"), 1U);
  // A failed readout resumes the device all the same.
  answers.erase("channel");
  EXPECT_FALSE(session.device->read(std::vector<Id>{"measurement.channel_power"}, session.progress).has_value());
  EXPECT_EQ(session.sent("resume"), 2U);
  // The wait for the sweep is made from the sweep time, which may be no sane number.
  for(auto const *time : {"inf", "1e300", "-5s"}) {
    answers["sweeptime"] = "sweeptime\r\n" + std::string{time} + "\r\n";
    std::ignore = session.device->read(std::vector<Id>{"sweep_time"}, session.progress);
    double const held = std::get<double>(session.value("sweep_time"));
    EXPECT_TRUE(held >= 0 && held <= 3600) << time << " is held as " << held;
  }
  // `measure off` leaves the measurement's window.
  EXPECT_EQ(session.set("measurement", Value{std::string{"off"}}).outcome, Outcome::applied);
  EXPECT_EQ(session.sent("sweep start 88000000"), 1U);
  EXPECT_EQ(session.value("measurement.channel_power").index(), 0U);
}

TEST(TinySa, ATinySaMeasuresChannelPower) {
  auto const session = open_session("ATinySaMeasuresChannelPower");
  ASSERT_TRUE(session->ok());
  Device &device = session->device();
  Progress &progress = session->progress();
  ASSERT_TRUE(device.read(std::vector<Id>{"sweep.start", "sweep.stop", "rbw", "attenuation", "sweep_time", "ref_level"}, progress).has_value());
  ASSERT_TRUE(device.write({{Id{"sweep.start"}, Value{97.95e6}}, {Id{"sweep.stop"}, Value{98.05e6}}}, progress).has_value());
  auto const switched_on =
      device.write({{Id{"measurement.channel_width"}, Value{200e3}}, {Id{"measurement"}, Value{std::string{"channel_power"}}}}, progress);
  ASSERT_TRUE(switched_on.has_value()) << switched_on.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find_value(switched_on->changed, "attenuation")), 0.0) << "the measurement's attenuation";
  auto const powers = device.read(std::vector<Id>{"measurement.lower_power", "measurement.channel_power", "measurement.upper_power"}, progress);
  ASSERT_TRUE(powers.has_value()) << powers.error().message;
  for(auto const &[id, value] : *powers) {
    EXPECT_TRUE(std::holds_alternative<double>(value)) << id;
  }
  EXPECT_TRUE(device.write({{Id{"measurement"}, Value{std::string{"off"}}}}, progress).has_value());
}

TEST(TinySa, ATraceReplyParsesToReferenceLevelAndScale) {
  auto const bench = parse_trace("1: dBm -20.000000000 10.000000000 ");
  ASSERT_TRUE(bench.has_value());
  EXPECT_DOUBLE_EQ((*bench)[0], -20); // the reference level, the top of the screen
  EXPECT_DOUBLE_EQ((*bench)[1], 10);  // dB per division
  auto const decimal = parse_trace("1: dBm -30.25 0.5");
  ASSERT_TRUE(decimal.has_value());
  EXPECT_DOUBLE_EQ((*decimal)[0], -30.25);
  EXPECT_DOUBLE_EQ((*decimal)[1], 0.5);
  EXPECT_FALSE(parse_trace("").has_value());
  EXPECT_FALSE(parse_trace("1: -20 10").has_value());   // no unit
  EXPECT_FALSE(parse_trace("1: dBm -20").has_value());  // no scale
  EXPECT_FALSE(parse_trace("dBm -20 10").has_value());  // no trace number
  EXPECT_FALSE(parse_trace("1: dBm x 10").has_value()); // not a number
}

// The `{` is exactly points·3 + 1 bytes before the last `}`; before it may stand the `{}` the firmware flushes for an aborted scan.
TEST(TinySa, AParseScanrawIgnoresBytesBeforeTheDataBlock) {
  // Each point the uint16 2688: 2688 / 32 − 174 = −90 dBm. The x byte is skipped.
  std::string block = "{";
  for(int i = 0; i < 5; ++i) {
    block += '\x00';
    block += static_cast<char>(2688U & 0xFFU);
    block += static_cast<char>((2688U >> 8U) & 0xFFU);
  }
  block += '}';
  auto const levels = parse_scanraw("{}\r\nscanraw 100000000 100000000 5\r\n" + block + "\r\nch> ", 5);
  ASSERT_TRUE(levels.has_value()) << (levels.has_value() ? "" : levels.error().message);
  ASSERT_EQ(levels->size(), 5U);
  for(float const level : *levels) {
    EXPECT_FLOAT_EQ(level, -90.0F);
  }
  auto const clean = parse_scanraw(block, 5);
  ASSERT_TRUE(clean.has_value());
  EXPECT_EQ(clean->size(), 5U);
  EXPECT_FALSE(parse_scanraw("no block here", 5).has_value());
  EXPECT_FALSE(parse_scanraw("{}", 5).has_value());             // the flush alone
  EXPECT_FALSE(parse_scanraw(block + "extra}", 5).has_value()); // the last `}` is past the block's length
}

// What the busy and runner sessions start with.
Values bounded_batch(double rbw_hz, double sweep_time_s, double start_hz, double stop_hz) {
  return {
      {Id{"sweep.start"}, Value{start_hz}}, {Id{"sweep.stop"}, Value{stop_hz}}, {Id{"rbw"}, Value{rbw_hz}}, {Id{"sweep_time"}, Value{sweep_time_s}}};
}

TEST(TinySa, ATinySaScanBecomesAFrameWithProvenanceAndSequence) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  EXPECT_EQ(matrix.report->settings_sequence, 2U); // the matrix moved shaping values: the counter moved once
  Session &session = *matrix.session;
  session.progress().pause_after_frames(1);
  auto const acquired = session.device().acquire(session.progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = session.progress().frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &frame = *frames[0];
  EXPECT_EQ(frame.stream, "spectrum");
  EXPECT_EQ(frame.settings_sequence, 2U); // the sequence current when the sweep started
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_DOUBLE_EQ(grid->start, 88e6);
  EXPECT_DOUBLE_EQ(grid->stop, 108e6);
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBm");
  auto const *data = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_TRUE(data != nullptr);
  EXPECT_EQ(data->size(), grid->count);
  EXPECT_TRUE(frame.complete); // the recording holds all 450 points
  auto const *rbw = provenance_value(frame, "rbw");
  ASSERT_TRUE(rbw != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*rbw), 10e3);
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance_value(frame, "sweep.center")), 98e6);
  EXPECT_FALSE(std::get<bool>(*provenance_value(frame, "preamp")));
  EXPECT_EQ(std::get<std::string>(*provenance_value(frame, "mode")), "analyzer");
  EXPECT_TRUE(provenance_value(frame, "continuous") == nullptr); // continuous is not shapes_data
  EXPECT_TRUE(provenance_value(frame, "battery") == nullptr);
}

TEST(TinySa, ATinySaZeroSpanScanHasATimeAxis) {
  auto session = open_session("ATinySaZeroSpanScanHasATimeAxis");
  ASSERT_TRUE(session->ok());
  // the hardware test read these five values before its write, and the replay holds the queries
  auto const before =
      session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.points"}, Id{"rbw"}, Id{"sweep_time"}}, session->progress());
  ASSERT_TRUE(before.has_value()) << before.error().message;
  auto const batch = session->device().write({{Id{"sweep.start"}, Value{100e6}},
                                              {Id{"sweep.stop"}, Value{100e6}},
                                              {Id{"sweep.points"}, Value{std::int64_t{50}}},
                                              {Id{"rbw"}, Value{10e3}},
                                              {Id{"sweep_time"}, Value{0.2}}},
                                             session->progress());
  ASSERT_TRUE(batch.has_value()) << batch.error().message;
  // The device's answer; the frame's x ends there.
  auto const time_result = std::ranges::find_if(batch->results, [](WriteResult const &result) { return result.id == "sweep_time"; });
  ASSERT_NE(time_result, batch->results.end());
  double const held_s = std::get<double>(time_result->value);
  session->progress().pause_after_frames(1);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 1U);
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
  EXPECT_EQ(data->size(), 50U);
  for(float const level : *data) {
    EXPECT_TRUE(std::isfinite(level)) << level;
  }
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance_value(frame, "sweep.center")), 100e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance_value(frame, "sweep.span")), 0.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance_value(frame, "sweep_time")), held_s);
}

TEST(TinySa, ATinySaLongScanReportsBusy) {
  auto session = open_session("ATinySaScanLongerThanTenSecondsReportsBusy");
  ASSERT_TRUE(session->ok());
  auto const batch = session->device().write(bounded_batch(3e3, 12.0, 93e6, 103e6), session->progress());
  ASSERT_TRUE(batch.has_value()) << batch.error().message;
  auto const before = std::chrono::steady_clock::now();
  session->progress().pause_after_frames(1);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const busy_ends = session->progress().busy_ends();
  ASSERT_FALSE(busy_ends.empty()) << "an estimate over 2 s announces busy before the scan";
  auto const first = busy_ends[0] - before;
  EXPECT_GE(first, 14.4s); // the device's sweeptime 12 s × 1.2 + 0.5 s = 14.9 s, ±0.5 s
  EXPECT_LE(first, 15.4s);
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const *grid = std::get_if<Grid>(&frames[0]->x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 93e6);
  EXPECT_GT(session->progress().not_busy_count(), 0U) << "reading the scan's output clears busy";
}

// A copy of the FM session with 120 quiet lines between the scan command and its output: 6 s, past the 5.49 s estimate.
TEST(TinySa, ATinySaScanPastItsEstimateExtendsBusy) {
  auto session = open_session("ATinySaSweepsTheFmBand.quiet");
  ASSERT_TRUE(session->ok());
  auto const batch = session->device().write(fm_matrix(), session->progress()); // raises 0.5 s to the device's 4.159 s
  ASSERT_TRUE(batch.has_value()) << batch.error().message;
  auto const before = std::chrono::steady_clock::now();
  session->progress().pause_after_frames(1);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const busy_ends = session->progress().busy_ends();
  ASSERT_GE(busy_ends.size(), 2U) << "the 120 quiet slices run the scan past its announced end";
  EXPECT_GT(busy_ends[1], busy_ends[0]) << "past the announced end the plugin announces 50 % more";
  auto const estimate = busy_ends[0] - before;
  EXPECT_GE(estimate, 4.99s); // 4.159 s × 1.2 + 0.5 s = 5.49 s, ±0.5 s
  EXPECT_LE(estimate, 5.99s);
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(session->progress().not_busy_count(), 1U) << "reading the scan's output clears busy once";
}

// The session's own batch write, then the two full reads a runner makes.
std::unique_ptr<Session> open_runner_to_scan(std::unique_ptr<Session> session) {
  auto const batch = session->device().write(bounded_batch(3e3, 2.0, 98e6, 98.1e6), session->progress());
  EXPECT_TRUE(batch.has_value()) << (batch.has_value() ? "" : batch.error().message);
  auto const first_read = session->device().read({}, session->progress()); // at the runner's start
  EXPECT_TRUE(first_read.has_value());
  auto const second_read = session->device().read({}, session->progress()); // again when watching begins
  EXPECT_TRUE(second_read.has_value());
  return session;
}

TEST(TinySa, ATinySaShortScanAfterALongOneClearsBusy) {
  auto session = open_session("ATinySaScanLongerThanTenSecondsReportsBusy");
  ASSERT_TRUE(session->ok());
  auto const batch = session->device().write(bounded_batch(3e3, 12.0, 93e6, 103e6), session->progress());
  ASSERT_TRUE(batch.has_value()) << batch.error().message;
  session->progress().pause_after_frames(1);
  auto const long_scan = session->device().acquire(session->progress());
  ASSERT_TRUE(long_scan.has_value()) << long_scan.error().message;
  ASSERT_EQ(session->progress().frames().size(), 1U);
  auto const busy_after_long = session->progress().busy_ends().size();
  ASSERT_GT(busy_after_long, 0U) << "the long scan announced busy";
  ASSERT_EQ(session->progress().not_busy_count(), 1U) << "reading the long scan's output clears busy";

  auto const window = session->device().write(short_window(), session->progress());
  ASSERT_TRUE(window.has_value()) << window.error().message;
  session->progress().pause_after_frames(2);
  auto const short_scan = session->device().acquire(session->progress());
  ASSERT_TRUE(short_scan.has_value()) << short_scan.error().message;
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(std::get<Grid>(frames[1]->x.points).count, 200U);
  EXPECT_EQ(session->progress().busy_ends().size(), busy_after_long)
      << "new settings: estimate 462 ms × 1.2 + 0.5 s = 1.05 s, not the long scan's duration: no busy";
  EXPECT_EQ(session->progress().not_busy_count(), 1U);
}

TEST(TinySa, ATinySaWriteDuringAScanWaitsForItsEndAndDropsThePendingFrame) {
  auto session = open_runner_to_scan(open_session("ATinySaRunsInARunnerForSixtySeconds"));
  ASSERT_TRUE(session->ok());
  // The acquire loop checks twice before a scan and once per read slice: check 4 sends scan 2 and check 6 pauses within it.
  session->progress().pause_after_checks(6);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_EQ(session->progress().frames().size(), 1U);
  session->progress().stop_pausing();
  auto const not_busy_before = session->progress().not_busy_count();
  auto const report = session->device().write({{Id{"rbw"}, Value{1000.0}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(session->progress().not_busy_count(), not_busy_before + 1) << "the write clears busy when it has read the pending scan's output";
  EXPECT_EQ(report->settings_sequence, 3U); // session batch moved 1 to 2, this write to 3; the frame drops
  auto const *rbw = result_for(*report, "rbw");
  ASSERT_TRUE(rbw != nullptr);
  EXPECT_NE(rbw->outcome, Outcome::rejected);
  EXPECT_DOUBLE_EQ(std::get<double>(rbw->value), 1e3);
  session->progress().pause_after_frames(2);
  auto const resumed = session->device().acquire(session->progress());
  ASSERT_TRUE(resumed.has_value()) << resumed.error().message;
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(frames[1]->settings_sequence, 3U); // the new scan, not the dropped pending one
  auto const *provenance = provenance_value(*frames[1], "rbw");
  ASSERT_TRUE(provenance != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance), 1e3);
}

TEST(TinySa, ATinySaReadDuringAScanKeepsItsFrameForTheNextAcquire) {
  auto session = open_runner_to_scan(open_session("ATinySaRunsInARunnerForSixtySeconds"));
  ASSERT_TRUE(session->ok());
  session->progress().pause_after_checks(6); // pause mid-scan-2 - it stays pending
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_EQ(session->progress().frames().size(), 1U);
  session->progress().stop_pausing();
  auto const values = session->device().read({Id{"mode"}}, session->progress()); // read finishes the pending scan
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_EQ(std::get<std::string>(values->at(0).second), "analyzer");
  // a second command finds no scan running and leaves the kept frame
  ASSERT_TRUE(session->device().read({Id{"mode"}}, session->progress()).has_value());
  session->progress().pause_after_checks(2); // acquire delivers the kept frame, then stops before a new scan
  auto const resumed = session->device().acquire(session->progress());
  ASSERT_TRUE(resumed.has_value()) << resumed.error().message;
  auto const frames = session->progress().frames();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(frames[1]->settings_sequence, 2U); // the finished pending scan keeps the sequence it was sent under
  auto const *provenance = provenance_value(*frames[1], "rbw");
  ASSERT_TRUE(provenance != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*provenance), 3e3); // the kept frame was taken under the old settings
}

TEST(TinySa, ATinySaStoppedScansOnlyWhenArmed) {
  auto session = open_session("ATinySaScansOnceWhenArmed");
  ASSERT_TRUE(session->ok());
  auto changes = short_window();
  changes.emplace_back(Id{"continuous"}, Value{false}); // no command: continuous is the plugin's copy
  auto const written = session->device().write(changes, session->progress());
  ASSERT_TRUE(written.has_value()) << written.error().message;
  auto const stopped = session->device().acquire(session->progress());
  ASSERT_TRUE(stopped.has_value()) << stopped.error().message; // stopped: acquire returns without a scan
  EXPECT_TRUE(session->progress().frames().empty());
  auto const armed = session->device().run("single_sweep", {}, session->progress());
  ASSERT_TRUE(armed.has_value()) << armed.error().message;             // arming sends nothing
  auto const scanned = session->device().acquire(session->progress()); // no pause: it returns on its own
  ASSERT_TRUE(scanned.has_value()) << scanned.error().message;
  EXPECT_EQ(session->progress().frames().size(), 1U);
  // The recording ends after the one scan: a second `scanraw` would fail the replay.
  auto const again = session->device().acquire(session->progress());
  ASSERT_TRUE(again.has_value()) << "the arming was used up: " << again.error().message;
  EXPECT_EQ(session->progress().frames().size(), 1U);
}

// The recording holds no reply for the zero-span `scanraw`: the device waits for its trigger.
std::unique_ptr<Session> open_zero_span_waiting() {
  auto session = open_session("ATinySaZeroSpanTriggerWaitsAndCloseEndsTheWait");
  if(!session->ok()) {
    return session;
  }
  auto const before = session->device().read(
      {Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.points"}, Id{"rbw"}, Id{"attenuation"}, Id{"sweep_time"}}, session->progress());
  auto const wrote = session->device().write({{Id{"sweep.center"}, Value{100e6}},
                                              {Id{"sweep.span"}, Value{0.0}},
                                              {Id{"sweep_time"}, Value{0.1}},
                                              {Id{"trigger.level"}, Value{60.0}},
                                              {Id{"trigger.mode"}, Value{"normal"}}},
                                             session->progress());
  auto const first = session->device().read({}, session->progress());  // the runner's read at its start
  auto const second = session->device().read({}, session->progress()); // and again when the watch begins
  // Reported so that a failure names the step.
  EXPECT_TRUE(before.has_value()) << (before.has_value() ? "" : before.error().message);
  EXPECT_TRUE(wrote.has_value()) << (wrote.has_value() ? "" : wrote.error().message);
  EXPECT_TRUE(first.has_value()) << (first.has_value() ? "" : first.error().message);
  EXPECT_TRUE(second.has_value()) << (second.has_value() ? "" : second.error().message);
  return session;
}

TEST(TinySa, ATinySaZeroSpanTriggerWaitReportsWaitingForTrigger) {
  auto session = open_zero_span_waiting();
  ASSERT_TRUE(session->ok());
  session->progress().pause_after_checks(50); // past the 2 s threshold the wait is announced; pause after it
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_EQ(session->progress().frames().size(), 0U) << "a waiting scan delivered a frame";
  auto const notes = session->progress().busy_notes();
  auto const ends = session->progress().busy_ends();
  ASSERT_FALSE(notes.empty()) << "the wait was never announced";
  EXPECT_EQ(notes.back(), "waiting for trigger");
  EXPECT_EQ(ends.back(), SteadyTime::max()) << "the wait has no end";
}

TEST(TinySa, ATinySaWriteDuringAZeroSpanTriggerWaitDiscardsThePendingScan) {
  auto session = open_zero_span_waiting();
  ASSERT_TRUE(session->ok());
  session->progress().pause_after_checks(50);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_EQ(session->progress().frames().size(), 0U) << "the waiting scan delivered a frame";
  session->progress().stop_pausing();
  auto const report = session->device().write({{Id{"trigger.mode"}, Value{"auto"}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  ASSERT_EQ(report->results.size(), 1U);
  EXPECT_EQ(report->results[0].outcome, Outcome::applied) << "the discarded scan blocked the write";
  EXPECT_EQ(std::get<std::string>(report->results[0].value), "auto");
}

// It discards the scan once the announced end passes.
TEST(TinySa, ATinySaWriteEarlyInAZeroSpanTriggerScanDoesNotWaitForTheTrigger) {
  auto session = open_zero_span_waiting();
  ASSERT_TRUE(session->ok());
  session->progress().pause_after_checks(10);
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  ASSERT_TRUE(session->progress().busy_notes().empty()) << "the pause came after the wait was announced";
  session->progress().stop_pausing();
  session->progress().close_after_checks(200); // bounds the test: a write that waits for the trigger ends cancelled
  auto const report = session->device().write({{Id{"trigger.mode"}, Value{"auto"}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.at(0).outcome, Outcome::applied);
}

TEST(TinySa, ATinySaTriggerThatCameLateDoesNotLengthenTheNextWait) {
  ScriptedSession session{quick, "100000000 100000000 1"};
  ASSERT_NE(session.device, nullptr);
  auto &answers = session.stream->answers;
  answers["mode low input"] = "mode low input\r\n";
  answers["trigger normal"] = "trigger normal\r\n";
  ASSERT_TRUE(session.device->write({{Id{"trigger.mode"}, Value{std::string{"normal"}}}}, session.progress).has_value());
  session.stream->late = "scanraw 100000000 100000000 1\r\n{x\x01\x01}";
  session.stream->silent_reads = 50; // 2.5 s
  session.progress.pause_after_checks(75);
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  EXPECT_EQ(session.progress.frames().size(), 1U);
  EXPECT_EQ(std::ranges::count(session.progress.busy_notes(), std::string{"scanning"}), 0)
      << "the wait for the trigger counts as the scan's duration";
}

TEST(TinySa, ATinySaCloseDuringAZeroSpanTriggerWaitReturnsAtOnce) {
  auto session = open_zero_span_waiting();
  ASSERT_TRUE(session->ok());
  session->progress().close_after_checks(50); // the close lands during the wait, after the 2 s announcement
  auto const acquired = session->device().acquire(session->progress());
  ASSERT_FALSE(acquired.has_value()) << "the close during the wait did not end acquire";
  EXPECT_EQ(acquired.error().code, Code::cancelled);
  auto const notes = session->progress().busy_notes();
  ASSERT_FALSE(notes.empty()) << "the wait was never announced before the close";
  EXPECT_EQ(notes.back(), "waiting for trigger");
}

TEST(TinySa, ATinySaUnpluggedDuringAScanEndsAcquireAsDisconnected) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  session.stream->read_failure = transport::Status::disconnected;
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_FALSE(acquired.has_value());
  EXPECT_EQ(acquired.error().code, Code::disconnected);
  EXPECT_TRUE(session.progress.frames().empty());
}

TEST(TinySa, ATinySaFirstScanReportsTheModeItSet) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  session.stream->answers[open_window_scan] = scan_reply();
  session.progress.pause_after_frames(1);
  ASSERT_TRUE(session.device->acquire(session.progress).has_value());
  auto const reported = session.progress.changes();
  std::string mode;
  for(auto const &[id, value] : reported | std::views::join) {
    if(auto const *text = std::get_if<std::string>(&value); id == "mode" && text != nullptr) {
      mode = *text;
    }
  }
  EXPECT_EQ(mode, "analyzer");
}

TEST(TinySa, ATinySaScanSkipsTheLateReplyOfAnEarlierCommand) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  session.stream->answers[open_window_scan] = "rbw 10\r\nch> " + scan_reply();
  session.progress.pause_after_frames(1);
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  EXPECT_EQ(session.progress.frames().size(), 1U);
}

TEST(TinySa, ATinySaMalformedScanOutputIsADeviceErrorAndTheNextScanRuns) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  session.stream->answers[open_window_scan] = std::string{open_window_scan} + "\r\n{short}";
  auto const failed = session.device->acquire(session.progress);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, Code::device_error);
  session.stream->answers[open_window_scan] = scan_reply();
  session.progress.pause_after_frames(1);
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  EXPECT_EQ(session.progress.frames().size(), 1U);
}

// The limit is three of the scan's estimates when that is longer.
TEST(TinySa, ATinySaScanThatNeverAnswersIsGivenUpAndTheNextOneRuns) {
  ScriptedSession session{TinySaOptions{.command_timeout = 200ms, .scan_limit = 100ms}};
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  auto const failed = session.device->acquire(session.progress);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, Code::timeout);
  session.stream->answers[open_window_scan] = scan_reply();
  session.progress.pause_after_frames(1);
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  EXPECT_EQ(session.progress.frames().size(), 1U);
}

} // namespace
