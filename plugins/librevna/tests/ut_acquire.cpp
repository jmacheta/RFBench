// The acquire cycle of the plugin: one frame per cycle in each mode, the averaging, the arming, the stops, the stall,
// the status changes, the missing points and the zero-span time axis. The fake device is scripted from the document,
// not recorded; no hardware is touched here.

#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "test_support.hpp"

namespace {

using namespace rfbench::librevna_test;
using namespace rfbench::plugins::librevna;
using namespace std::chrono_literals;

TEST(LibreVna, ALibreVnaAnalyzerCycleDeliversTheTraceFrame) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}, {"sweep.center", 433.92e6}, {"sweep.span", 2e6}, {"rbw", 100e3}}, "the analyzer write");
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  Frame const &frame = frames.front();
  EXPECT_EQ(frame.stream, "spectrum");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels.front().id, "trace[1]");
  EXPECT_EQ(frame.channels.front().unit, "dBm");
  auto const *levels = std::get_if<std::vector<float>>(&frame.channels.front().data);
  ASSERT_TRUE(levels != nullptr);
  EXPECT_EQ(levels->size(), 1001U);
  EXPECT_TRUE(std::ranges::all_of(*levels, [](float level) { return std::isfinite(level); }));
  EXPECT_FLOAT_EQ(levels->front(), 0.0F); // the fake's level is 1.0 linear, 0 dBm
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_NEAR(grid->start, 432.92e6, 1.0);
  EXPECT_NEAR(grid->stop, 434.92e6, 1.0);
  EXPECT_EQ(grid->count, 1001U);
  EXPECT_FALSE(frame.uncalibrated); // the analyzer mode carries no S-parameters
  EXPECT_TRUE(frame.complete);
  EXPECT_FALSE(frame.gap);
  EXPECT_FALSE(std::get<bool>(read_one(session, "sweeping"))); // the cycle ended with SetIdle
  EXPECT_FALSE(session.fake->device_sweeping());
}

TEST(LibreVna, ALibreVnaNetworkAnalyzerCycleDeliversTheSFrame) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"sweep.start", 400e6}, {"sweep.stop", 500e6}, {"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}},
           "the network analyzer write");
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  Frame const &frame = frames.front();
  EXPECT_EQ(frame.stream, "s_parameters");
  ASSERT_EQ(frame.channels.size(), 2U);
  EXPECT_EQ(frame.channels.front().id, "s11");
  EXPECT_EQ(frame.channels.at(1).id, "s21");
  auto const *s11 = std::get_if<std::vector<std::complex<float>>>(&frame.channels.front().data);
  auto const *s21 = std::get_if<std::vector<std::complex<float>>>(&frame.channels.at(1).data);
  ASSERT_TRUE(s11 != nullptr);
  ASSERT_TRUE(s21 != nullptr);
  EXPECT_EQ(s11->size(), 11U);
  // The fake's receiver values: P1 0.5, P2 0.25, REF 1.0 — the GUI's ratio without calibration.
  EXPECT_FLOAT_EQ(s11->front().real(), 0.5F);
  EXPECT_FLOAT_EQ(s21->front().real(), 0.25F);
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_NEAR(grid->start, 400e6, 1.0);
  EXPECT_NEAR(grid->stop, 500e6, 1.0);
  EXPECT_TRUE(frame.uncalibrated); // there is no error correction
  EXPECT_TRUE(frame.complete);
  EXPECT_FALSE(std::get<bool>(read_one(session, "sweeping")));
}

TEST(LibreVna, ALibreVnaAverageCountMeansThePasses) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session,
           {{"mode", text("analyzer")},
            {"sweep.center", 433.92e6},
            {"sweep.span", 2e6},
            {"rbw", 100e3},
            {"trace[1].average_count", std::int64_t{2}},
            {"generator.output", false}},
           "the analyzer write");
  session.fake->sa_level = 1.0F;
  session.fake->second_pass_level = 0.5F;
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.fake->generated_points(), 2002); // two passes of 1001 points, then the cycle ends
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const *levels = std::get_if<std::vector<float>>(&frames.front().channels.front().data);
  ASSERT_TRUE(levels != nullptr);
  EXPECT_EQ(levels->size(), 1001U);
  // The mean of the linear levels: (1.0 + 0.5) / 2 = 0.75, in dBm 20·log10(0.75).
  EXPECT_NEAR(levels->front(), -2.49877F, 0.001F);
  EXPECT_FALSE(session.fake->device_sweeping());
}

TEST(LibreVna, ALibreVnaSingleSweepDeliversOneFrame) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"continuous", false}}, "continuous off");
  ASSERT_TRUE(session.run("single_sweep").has_value());
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 1U);
  // The armed sweep runs on the flow every sweep uses: no standby bit, no InitiateSweep, SetIdle at the cycle end (the
  // bench rejected the firmware's standby flow).
  EXPECT_FALSE(session.fake->standby);
  EXPECT_TRUE(sent_of_type(session, PacketType::InitiateSweep).empty());
  EXPECT_EQ(sent_of_type(session, PacketType::SetIdle).size(), 1U);
  EXPECT_FALSE(std::get<bool>(read_one(session, "sweeping")));
  // The sweep is not armed again: the next acquire delivers nothing.
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 1U);
}

TEST(LibreVna, ALibreVnaContinuousDeliversFrameAfterFrame) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  session.sink.request_after_frames(2, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 2U);
}

TEST(LibreVna, ALibreVnaPauseKeepsTheCyclePending) {
  Session session;
  ASSERT_TRUE(session.open(test_options(2s))) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "the sweep");
  session.fake->budget = 5; // five points, then silence
  pause_mid_cycle(session, 5, session.sink);
  // The cycle stays pending and the device keeps sweeping: no SetIdle, no frame.
  EXPECT_TRUE(session.fake->device_sweeping());
  EXPECT_TRUE(session.sink.received_frames().empty());
  bool const saw_set_idle =
      std::ranges::any_of(session.fake->sent_packets(), [](Packet const &packet) { return packet.type == PacketType::SetIdle; });
  EXPECT_FALSE(saw_set_idle);
}

TEST(LibreVna, ALibreVnaIdleStopsTheDevice) {
  Session session;
  ASSERT_TRUE(session.open(test_options(2s))) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "the sweep");
  session.fake->budget = 5;
  std::optional<Result<void>> outcome;
  std::thread acquiring{[&] { outcome = session.device->acquire(session.sink); }};
  for(int attempt = 0; attempt < 400 && static_cast<std::size_t>(session.fake->generated_points()) < 5; ++attempt) {
    std::this_thread::sleep_for(5ms);
  }
  session.sink.request(StopReason::idle);
  acquiring.join();
  ASSERT_TRUE(outcome.has_value()) << (outcome->has_value() ? "" : outcome->error().message);
  // The idle stop sends SetIdle, drops the cycle and delivers no frame.
  EXPECT_FALSE(session.fake->device_sweeping());
  EXPECT_TRUE(session.sink.received_frames().empty());
  EXPECT_FALSE(std::get<bool>(read_one(session, "sweeping")));
}

TEST(LibreVna, ALibreVnaStallTimesOut) {
  Session session;
  ASSERT_TRUE(session.open(test_options(150ms))) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}}, "the sweep");
  session.fake->silent = true; // the sweep generates nothing at all
  auto const acquired = session.device->acquire(session.sink);
  ASSERT_FALSE(acquired.has_value());
  EXPECT_EQ(acquired.error().code, Code::timeout);
  // The abandoned cycle gets a best-effort SetIdle and is dropped.
  EXPECT_FALSE(session.fake->device_sweeping());
  EXPECT_TRUE(session.sink.received_frames().empty());
  EXPECT_FALSE(std::get<bool>(read_one(session, "sweeping")));
}

TEST(LibreVna, ALibreVnaStatusChangeReachesTheSink) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}, {"sweep.center", 433.92e6}, {"sweep.span", 2e6}, {"rbw", 100e3}}, "the analyzer write");
  session.fake->adc_overload = true; // the device reports an overload mid-sweep, and the script keeps it
  session.fake->announce_after = 3;
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const changes = session.sink.received_changes();
  bool const saw_overload = std::ranges::any_of(changes, [](auto const &entry) {
    return std::ranges::any_of(entry.first, [](auto const &value) { return value.first == "status.adc_overload" && std::get<bool>(value.second); });
  });
  EXPECT_TRUE(saw_overload);
  EXPECT_TRUE(std::get<bool>(read_one(session, "status.adc_overload")));
}

TEST(LibreVna, ALibreVnaMissingPointsMarkTheFrameIncomplete) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "the sweep");
  session.fake->skip_point_at = 5; // the point number never arrives
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_FALSE(frames.front().complete);
  auto const *s11 = std::get_if<std::vector<std::complex<float>>>(&frames.front().channels.front().data);
  ASSERT_TRUE(s11 != nullptr);
  EXPECT_EQ(s11->size(), 11U); // the frame carries the points that arrived at their pointNum positions
  EXPECT_TRUE(std::isnan(s11->at(5).real()));
  EXPECT_TRUE(std::isfinite(s11->at(4).real()));
  EXPECT_TRUE(std::isfinite(s11->at(6).real()));
}

TEST(LibreVna, ALibreVnaGeneratorModeDeliversNoFrames) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("generator")}}, "the mode");
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_TRUE(session.sink.received_frames().empty());
  // The generator mode sends nothing but the mode switch's SetIdle and the reads of the open.
  for(Packet const &packet : session.fake->sent_packets()) {
    EXPECT_TRUE(packet.type == PacketType::RequestDeviceInfo || packet.type == PacketType::RequestDeviceStatus || packet.type == PacketType::SetIdle)
        << std::string{packet_name(packet.type)};
  }
}

TEST(LibreVna, ALibreVnaZeroSpanFrameCarriesTimeAxis) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  // The analyzer's zero span: the frame's x is the device's own times in seconds.
  write_ok(session, {{"mode", text("analyzer")}, {"sweep.start", 433.92e6}, {"sweep.stop", 433.92e6}, {"rbw", 100e3}}, "the zero span");
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames.front().x.unit, "s");
  auto const *points = std::get_if<std::vector<double>>(&frames.front().x.points);
  ASSERT_TRUE(points != nullptr);
  EXPECT_EQ(points->size(), 1001U);
  EXPECT_DOUBLE_EQ(points->front(), 0.0);
  EXPECT_DOUBLE_EQ(points->at(1), 0.001); // the fake's step is 1000 µs
  EXPECT_DOUBLE_EQ(points->back(), 1.0);
  // The network analyzer mode gets the same native time axis for free.
  Session vna;
  ASSERT_TRUE(vna.open()) << vna.error.message;
  write_ok(vna, {{"sweep.start", 433.92e6}, {"sweep.stop", 433.92e6}, {"sweep.points", std::int64_t{11}}}, "the zero span");
  vna.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(vna.device->acquire(vna.sink).has_value());
  auto const vna_frames = vna.sink.received_frames();
  ASSERT_EQ(vna_frames.size(), 1U);
  EXPECT_EQ(vna_frames.front().x.unit, "s");
  auto const *vna_points = std::get_if<std::vector<double>>(&vna_frames.front().x.points);
  ASSERT_TRUE(vna_points != nullptr);
  EXPECT_EQ(vna_points->size(), 11U);
  EXPECT_DOUBLE_EQ(vna_points->back(), 0.01);
}

TEST(LibreVna, ALibreVnaProgressReportsWhileSweeping) {
  Session session;
  ASSERT_TRUE(session.open(test_options(600ms))) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}}, "the sweep");
  session.fake->budget = 0; // the sweep generates nothing: the wait reports, then stalls
  auto const acquired = session.device->acquire(session.sink);
  ASSERT_FALSE(acquired.has_value());
  EXPECT_EQ(acquired.error().code, Code::timeout);
  auto const reports = session.sink.received_reports();
  EXPECT_FALSE(reports.empty());
  EXPECT_TRUE(std::ranges::all_of(reports, [](double fraction) { return fraction >= 0.0 && fraction <= 1.0; }));
}

TEST(LibreVna, ALibreVnaProgressReportsWhilePointsKeepArriving) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{101}}}, "the sweep");
  session.fake->point_delay = 6ms; // a 0.6 s sweep with no silent read
  session.sink.request_after_frames(1, StopReason::idle);
  auto const acquired = session.device->acquire(session.sink);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const reports = session.sink.received_reports();
  ASSERT_FALSE(reports.empty()) << "a sweep that never pauses reported no progress";
  EXPECT_GT(reports.front(), 0.0);
  EXPECT_LT(reports.front(), 1.0);
}

TEST(LibreVna, AnUnplugDuringASweepOrWhileIdleEndsAcquireAsDisconnected) {
  for(bool const continuous : {true, false}) {
    Session session;
    ASSERT_TRUE(session.open()) << session.error.message;
    write_ok(session, {{"sweep.points", std::int64_t{11}}, {"continuous", continuous}}, "the sweep");
    session.fake->fail_receive = Error{.code = Code::disconnected, .message = "unplugged", .id = ""};
    if(continuous) {
      session.fake->fail_receive.reset();
      session.fake->budget = 5;
      pause_mid_cycle(session, 5, session.sink);
      session.sink.request(StopReason::none);
      session.fake->fail_receive = Error{.code = Code::disconnected, .message = "unplugged", .id = ""};
    }
    auto const acquired = session.device->acquire(session.sink);
    ASSERT_FALSE(acquired.has_value()) << continuous;
    EXPECT_EQ(acquired.error().code, Code::disconnected) << continuous;
    EXPECT_TRUE(session.sink.received_frames().empty());
  }
}

TEST(LibreVna, ARefusedSweepEndsAcquireAndTheNextOneStartsAfresh) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}}, "the mode");
  write_ok(session, {{"sweep.points", std::int64_t{11}}}, "the sweep");
  session.fake->refuse = PacketType::SpectrumAnalyzerSettings;
  auto const refused = session.device->acquire(session.sink);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, Code::device_error);
  session.fake->refuse.reset();
  session.sink.request_after_frames(1, StopReason::idle);
  auto const acquired = session.device->acquire(session.sink);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  EXPECT_EQ(session.sink.received_frames().size(), 1U);
}

TEST(LibreVna, ALibreVnaDatapointsDuringAReadJoinThePendingCycle) {
  Session session;
  ASSERT_TRUE(session.open(test_options(2s))) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "the sweep");
  session.fake->budget = 5;
  pause_mid_cycle(session, 5, session.sink); // five of the eleven points are in, the cycle pending
  session.sink.request(StopReason::none);
  session.fake->budget = -1;             // the generation goes on
  session.fake->status_after_points = 2; // the status answer waits for two points beside it
  auto const status = session.read({"status.adc_overload"});
  ASSERT_TRUE(status.has_value()) << status.error().message;
  EXPECT_FALSE(std::get<bool>(status.value().front().second));
  // The two datapoints the read waited through joined the pending cycle, so the frame is complete.
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_TRUE(frames.front().complete);
  auto const *s11 = std::get_if<std::vector<std::complex<float>>>(&frames.front().channels.front().data);
  ASSERT_TRUE(s11 != nullptr);
  EXPECT_EQ(s11->size(), 11U);
  EXPECT_TRUE(std::ranges::all_of(*s11, [](std::complex<float> point) { return std::isfinite(point.real()); }));
}

// The acquisition limit: a continuous run delivers its frames and then stops; a write of the limit or `continuous`, a
// mode switch and an arm start the count over.
TEST(LibreVna, AnAcquisitionLimitStopsTheContinuousRun) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "the sweep");
  session.sink.request_after_frames(10, StopReason::pause); // no stop before the limit: the run ends by itself
  write_ok(session, {{"acquisition.limit", std::int64_t{2}}}, "the limit");
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 2U);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value()); // the device is idle: the read passes deliver nothing
  EXPECT_EQ(session.sink.received_frames().size(), 2U);
  write_ok(session, {{"acquisition.limit", std::int64_t{1}}}, "the limit again"); // a write of the limit starts over
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 3U);
  ASSERT_TRUE(session.run("single_sweep").has_value()); // an arm starts over
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 4U);
  write_ok(session, {{"continuous", true}}, "the continuous flag"); // a write of `continuous` starts over
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 5U);
  write_ok(session, {{"mode", text("analyzer")}}, "the mode"); // a mode switch starts over
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 6U);
}

// The power sweep's frame carries the per-point excitation as its dBm axis.
TEST(LibreVna, APowerSweepFrameCarriesTheDbmAxis) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session,
           {{"sweep.points", std::int64_t{11}},
            {"if_bandwidth", 10e3},
            {"sweep.type", text("power")},
            {"sweep.stimulus_frequency", 1e9},
            {"sweep.power_start", -30.0},
            {"sweep.power_stop", -20.0}},
           "the power sweep");
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames.front().x.unit, "dBm");
  auto const *grid = std::get_if<Grid>(&frames.front().x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_DOUBLE_EQ(grid->start, -30.0);
  EXPECT_DOUBLE_EQ(grid->stop, -20.0);
  EXPECT_EQ(grid->count, 11U);
  // The settings packet carried the stimulus as both edges and the power endpoints as the excitation (GUI vna.cpp:2037).
  EXPECT_EQ(session.fake->f_start, 1000000000U);
  EXPECT_EQ(session.fake->f_stop, 1000000000U);
  EXPECT_EQ(session.fake->cdbm, -3000);
  EXPECT_EQ(session.fake->cdbm_stop, -2000);
}

// A log sweep's frame carries the device's log-spaced frequencies as its x list.
TEST(LibreVna, ALogSweepFrameCarriesTheDeviceFrequencies) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session,
           {{"sweep.start", 1e6}, {"sweep.stop", 1e9}, {"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}, {"sweep.spacing", text("log")}},
           "the log sweep");
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames.front().x.unit, "Hz");
  EXPECT_TRUE(std::holds_alternative<std::vector<double>>(frames.front().x.points)); // the log list is no grid
  EXPECT_TRUE(session.fake->log_sweep);
}

// `trace[2]` carries the port 2 level of the same results, written fresh.
TEST(LibreVna, APort2TraceCarriesTheSecondChannel) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}, {"trace[2].enabled", true}}, "the analyzer with trace 2");
  session.fake->sa_level2 = 0.5F;
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  ASSERT_EQ(frames.front().channels.size(), 2U);
  EXPECT_EQ(frames.front().channels.at(0).id, "trace[1]");
  EXPECT_EQ(frames.front().channels.at(1).id, "trace[2]");
  auto const *levels2 = std::get_if<std::vector<float>>(&frames.front().channels.at(1).data);
  ASSERT_TRUE(levels2 != nullptr);
  EXPECT_EQ(levels2->size(), 1001U);
  EXPECT_NEAR(levels2->front(), -6.02F, 0.01F); // 20·log10(0.5)
}

// The analyzer frame says uncalibrated while the receiver correction is off: the device applies its stored table only
// with the bit.
TEST(LibreVna, AnAnalyzerFrameWithoutReceiverCorrectionIsUncalibrated) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}}, "the analyzer");
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_FALSE(session.sink.received_frames().front().uncalibrated); // the ARC copy starts on
  write_ok(session, {{"apply_receiver_correction", false}}, "the correction off");
  session.sink.request(StopReason::none);
  session.sink.request_after_frames(2, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_TRUE(frames.back().uncalibrated);
  EXPECT_FALSE(session.fake->sa_arc); // the settings packet carried the bit off
}

TEST(LibreVna, ALibreVnaFirstSweepOfNewSettingsGrowsInPartialFrames) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}, {"sweep.points", std::int64_t{11}}, {"trace[1].mode", text("min_hold")}}, "the sweep");
  session.fake->point_delay = 60ms; // a sweep of 660 ms, past two progress intervals
  auto const sweep_until_complete = [&session] {
    TestSink sink;
    std::thread acquiring{[&] { std::ignore = session.device->acquire(sink); }};
    for(int attempt = 0; attempt < 800 && std::ranges::none_of(sink.received_frames(), &Frame::complete); ++attempt) {
      std::this_thread::sleep_for(5ms);
    }
    sink.request(StopReason::idle);
    acquiring.join();
    return sink.received_frames();
  };
  auto const first = sweep_until_complete();
  ASSERT_GE(first.size(), 2U);
  Frame const &partial = first.front();
  EXPECT_FALSE(partial.complete);
  auto const *grid = std::get_if<Grid>(&partial.x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 950e6); // the whole window from the first frame on
  EXPECT_DOUBLE_EQ(grid->stop, 1050e6);
  auto const *levels = std::get_if<std::vector<float>>(&partial.channels.front().data);
  ASSERT_TRUE(levels != nullptr);
  ASSERT_EQ(levels->size(), 11U);
  EXPECT_FLOAT_EQ(levels->front(), 0.0F);
  EXPECT_TRUE(std::isnan(levels->back())); // not swept yet
  EXPECT_TRUE(first.back().complete);
  // The next sweeps replace the trace when they are complete.
  auto const second = sweep_until_complete();
  ASSERT_FALSE(second.empty());
  EXPECT_TRUE(second.front().complete);
}

TEST(LibreVna, ALibreVnaRunningSweepIsAnnouncedAsSweeping) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  auto const announced = [&session] {
    std::vector<bool> values;
    for(auto const &[changes, sequence] : session.sink.received_changes()) {
      if(auto const *value = find_value(changes, "sweeping"); value != nullptr) {
        values.push_back(std::get<bool>(*value));
      }
    }
    return values;
  };
  session.sink.request_after_frames(2, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  ASSERT_EQ(announced(), std::vector<bool>{true}); // once, not per frame
  write_ok(session, {{"continuous", false}}, "continuous off");
  ASSERT_TRUE(session.run("single_sweep").has_value());
  session.sink.request_after_frames(0, StopReason::none);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(announced().back(), false); // the last sweep has ended
}

TEST(LibreVna, ALibreVnaNetworkAnalyzerHoldsTheLargerMagnitude) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}, {"trace[1].mode", text("max_hold")}}, "the hold");
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  session.fake->p1 = {0.1, 0.0};
  session.sink.request_after_frames(2, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 2U);
  auto const *s11 = std::get_if<std::vector<std::complex<float>>>(&frames.back().channels.front().data);
  ASSERT_TRUE(s11 != nullptr);
  EXPECT_FLOAT_EQ(s11->front().real(), 0.5F); // the first sweep's, the larger one
}

} // namespace
