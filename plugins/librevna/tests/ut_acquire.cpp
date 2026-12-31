#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/segments.hpp"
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
  EXPECT_FALSE(frame.uncalibrated);
  EXPECT_TRUE(frame.complete);
  EXPECT_FALSE(frame.gap);
  EXPECT_FALSE(std::get<bool>(read_one(session, "sweeping")));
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
  // The fake's values: P1 0.5, P2 0.25, REF 1.0.
  EXPECT_FLOAT_EQ(s11->front().real(), 0.5F);
  EXPECT_FLOAT_EQ(s21->front().real(), 0.25F);
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_NEAR(grid->start, 400e6, 1.0);
  EXPECT_NEAR(grid->stop, 500e6, 1.0);
  EXPECT_TRUE(frame.uncalibrated);
  EXPECT_TRUE(frame.complete);
  EXPECT_FALSE(std::get<bool>(read_one(session, "sweeping")));
}

TEST(LibreVna, ANetworkSweepMeansThePassesOfItsCount) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}, {"trace[1].average_count", std::int64_t{2}}}, "the sweep");
  session.fake->second_pass_p1 = 0.1;
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.fake->generated_points(), 22);
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &s11 = std::get<std::vector<std::complex<float>>>(frames.front().channels.front().data);
  EXPECT_FLOAT_EQ(s11.front().real(), 0.3F); // (0.5 + 0.1) / 2
  EXPECT_FLOAT_EQ(s11.back().real(), 0.3F);
}

TEST(LibreVna, TheAnalyzersAverageModeMeansThePowerOfItsSweeps) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session,
           {{"mode", text("analyzer")},
            {"sweep.center", 433.92e6},
            {"sweep.span", 2e6},
            {"rbw", 100e3},
            {"trace[1].mode", text("average")},
            {"trace[1].average_count", std::int64_t{2}}},
           "the analyzer write");
  auto const sweep = [&](float level) {
    session.fake->sa_level = level;
    session.sink.request_after_frames(session.sink.received_frames().size() + 1, StopReason::pause);
    EXPECT_TRUE(session.device->acquire(session.sink).has_value());
    auto const frame = session.sink.received_frames().back();
    return std::get<std::vector<float>>(frame.channels.front().data).front();
  };
  EXPECT_NEAR(sweep(1.0F), 0.0F, 0.001F);
  EXPECT_NEAR(sweep(0.5F), -2.0412F, 0.001F); // (1 + 0.25) / 2 = 0.625
  EXPECT_NEAR(sweep(0.5F), -3.5902F, 0.001F); // 0.625 + (0.25 − 0.625) / 2 = 0.4375
}

TEST(LibreVna, ALibreVnaSingleSweepDeliversOneFrame) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"continuous", false}}, "continuous off");
  ASSERT_TRUE(session.run("single_sweep").has_value());
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 1U);
  // No standby bit, no InitiateSweep: the bench rejected the firmware's standby flow.
  EXPECT_FALSE(session.fake->standby);
  EXPECT_TRUE(sent_of_type(session, PacketType::InitiateSweep).empty());
  EXPECT_EQ(sent_of_type(session, PacketType::SetIdle).size(), 1U);
  EXPECT_FALSE(std::get<bool>(read_one(session, "sweeping")));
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
  EXPECT_FALSE(session.fake->device_sweeping());
  EXPECT_TRUE(session.sink.received_frames().empty());
  EXPECT_FALSE(std::get<bool>(read_one(session, "sweeping")));
}

TEST(LibreVna, ALibreVnaStallTimesOut) {
  Session session;
  ASSERT_TRUE(session.open(test_options(150ms))) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}}, "the sweep");
  session.fake->silent = true;
  auto const acquired = session.device->acquire(session.sink);
  ASSERT_FALSE(acquired.has_value());
  EXPECT_EQ(acquired.error().code, Code::timeout);
  EXPECT_FALSE(session.fake->device_sweeping());
  EXPECT_TRUE(session.sink.received_frames().empty());
  EXPECT_FALSE(std::get<bool>(read_one(session, "sweeping")));
}

// An idle LibreVNA sends a status a second: that is no sign of a sweep.
TEST(LibreVna, ASweepThatOnlyStatusesAnswerStalls) {
  Session session;
  ASSERT_TRUE(session.open(test_options(150ms))) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}}, "the sweep");
  session.fake->silent = true;
  session.fake->status_every_reads = 3;
  std::atomic<bool> done{false};
  std::optional<Result<void>> outcome;
  std::thread acquiring{[&] {
    outcome = session.device->acquire(session.sink);
    done = true;
  }};
  for(int attempt = 0; attempt < 1000 && !done; ++attempt) {
    std::this_thread::sleep_for(5ms);
  }
  session.sink.request(StopReason::cancel); // ends a wait that never stalls
  acquiring.join();
  ASSERT_TRUE(outcome.has_value());
  ASSERT_FALSE(outcome->has_value());
  EXPECT_EQ(outcome->error().code, Code::timeout);
  EXPECT_FALSE(sent_of_type(session, PacketType::SetIdle).empty());
}

TEST(LibreVna, ALibreVnaStatusChangeReachesTheSink) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}, {"sweep.center", 433.92e6}, {"sweep.span", 2e6}, {"rbw", 100e3}}, "the analyzer write");
  session.fake->adc_overload = true;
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

// The bit covers the time since the status before it only.
TEST(LibreVna, AnOverloadAnywhereInTheSweepMarksItsFrame) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "the sweep");
  session.fake->overload_at = 3;
  session.sink.request_after_frames(2, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_TRUE(frames.front().overload);
  EXPECT_FALSE(frames.back().overload);
}

TEST(LibreVna, AFlagThatFlipsDuringAReadIsStillAnnounced) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"continuous", false}}, "no sweeps");
  session.fake->adc_overload = true;
  ASSERT_TRUE(session.read({"temperature.cpu"}).has_value());
  session.sink.request(StopReason::none);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const changes = session.sink.received_changes();
  EXPECT_TRUE(std::ranges::any_of(changes, [](auto const &entry) { return find_value(entry.first, "status.adc_overload") != nullptr; }));
}

TEST(LibreVna, ALibreVnaMissingPointsMarkTheFrameIncomplete) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "the sweep");
  session.fake->skip_point_at = 5;
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_FALSE(frames.front().complete);
  auto const *s11 = std::get_if<std::vector<std::complex<float>>>(&frames.front().channels.front().data);
  ASSERT_TRUE(s11 != nullptr);
  EXPECT_EQ(s11->size(), 11U); // the points that arrived, at their pointNum positions
  EXPECT_TRUE(std::isnan(s11->at(5).real()));
  EXPECT_TRUE(std::isfinite(s11->at(4).real()));
  EXPECT_TRUE(std::isfinite(s11->at(6).real()));
}

// A lost Ack leaves open whether the device took the command: it counts as sweeping until a SetIdle is confirmed.
TEST(LibreVna, ASweepIsNotedUntilTheDeviceConfirmsThatItStopped) {
  for(PacketType const lost : {PacketType::SetIdle, PacketType::SweepSettings}) {
    Session session;
    ASSERT_TRUE(session.open()) << session.error.message;
    write_ok(session, {{"continuous", false}, {"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "one sweep");
    ASSERT_TRUE(session.run("single_sweep").has_value());
    session.fake->lose_acks = lost;
    EXPECT_FALSE(session.device->acquire(session.sink).has_value());
    EXPECT_TRUE(std::get<bool>(read_one(session, "sweeping"))) << std::string{packet_name(lost)};
    session.fake->lose_acks.reset();
    auto const idles = sent_of_type(session, PacketType::SetIdle).size();
    session.sink.request(StopReason::idle);
    ASSERT_TRUE(session.device->acquire(session.sink).has_value());
    EXPECT_GT(sent_of_type(session, PacketType::SetIdle).size(), idles) << std::string{packet_name(lost)};
    EXPECT_FALSE(std::get<bool>(read_one(session, "sweeping")));
  }
}

TEST(LibreVna, ALostPointLeavesTheAxisWhole) {
  for(char const *spacing : {"linear", "log"}) {
    Session session;
    ASSERT_TRUE(session.open()) << session.error.message;
    write_ok(
        session,
        {{"sweep.start", 100e6}, {"sweep.stop", 200e6}, {"sweep.spacing", text(spacing)}, {"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}},
        "the sweep");
    session.fake->skip_point_at = 5;
    session.sink.request_after_frames(1, StopReason::pause);
    ASSERT_TRUE(session.device->acquire(session.sink).has_value());
    auto const axis = session.sink.received_frames().front().x;
    if(std::string_view{spacing} == "linear") {
      auto const *const grid = std::get_if<Grid>(&axis.points);
      ASSERT_NE(grid, nullptr) << spacing;
      EXPECT_EQ(grid->count, 11U);
    } else {
      auto const &points = std::get<std::vector<double>>(axis.points);
      ASSERT_EQ(points.size(), 11U);
      EXPECT_TRUE(std::ranges::all_of(points, [](double point) { return std::isfinite(point); }));
      EXPECT_TRUE(std::ranges::is_sorted(points));
    }
  }
}

TEST(LibreVna, ALibreVnaGeneratorModeDeliversNoFrames) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("generator")}}, "the mode");
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_TRUE(session.sink.received_frames().empty());
  // The mode switch's SetIdle and the reads of the open.
  for(Packet const &packet : session.fake->sent_packets()) {
    EXPECT_TRUE(packet.type == PacketType::RequestDeviceInfo || packet.type == PacketType::RequestDeviceStatus || packet.type == PacketType::SetIdle)
        << std::string{packet_name(packet.type)};
  }
}

TEST(LibreVna, ALibreVnaZeroSpanFrameCarriesTimeAxis) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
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
  session.fake->budget = 0;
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
  EXPECT_TRUE(std::ranges::any_of(reports, [](double fraction) { return fraction > 0.0 && fraction < 1.0; }));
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

TEST(LibreVna, ACancelInMidSweepEndsAcquireAndDropsTheCycle) {
  Session session;
  ASSERT_TRUE(session.open(test_options(60s))) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}}, "the sweep");
  session.fake->budget = 5;
  std::optional<Result<void>> outcome;
  std::thread acquiring{[&] { outcome = session.device->acquire(session.sink); }};
  for(int attempt = 0; attempt < 6000 && session.fake->generated_points() < 5; ++attempt) {
    std::this_thread::sleep_for(std::chrono::milliseconds{5});
  }
  EXPECT_EQ(session.fake->generated_points(), 5);
  session.sink.request(StopReason::cancel);
  acquiring.join();
  ASSERT_TRUE(outcome.has_value());
  ASSERT_FALSE(outcome->has_value());
  EXPECT_EQ(outcome->error().code, Code::cancelled);
  session.fake->budget = -1;
  session.sink.request(StopReason::none);
  session.sink.request_after_frames(1, StopReason::idle);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  ASSERT_EQ(session.sink.received_frames().size(), 1U);
  EXPECT_TRUE(session.sink.received_frames().front().complete);
}

TEST(LibreVna, ARefusedSetIdleAfterTheSweepEndsAcquireWithoutAFrame) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}}, "the sweep");
  session.fake->refuse = PacketType::SetIdle;
  auto const refused = session.device->acquire(session.sink);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, Code::device_error);
  EXPECT_TRUE(std::ranges::none_of(session.sink.received_frames(), &Frame::complete));
  session.fake->refuse.reset();
  session.sink.request_after_frames(1, StopReason::idle);
  EXPECT_TRUE(session.device->acquire(session.sink).has_value());
}

TEST(LibreVna, ALibreVnaDatapointsDuringAReadJoinThePendingCycle) {
  Session session;
  ASSERT_TRUE(session.open(test_options(2s))) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "the sweep");
  session.fake->budget = 5;
  pause_mid_cycle(session, 5, session.sink); // five of the eleven points are in, the cycle pending
  session.sink.request(StopReason::none);
  session.fake->budget = -1;
  session.fake->status_after_points = 2; // the status answer waits for two points beside it
  auto const status = session.read({"status.adc_overload"});
  ASSERT_TRUE(status.has_value()) << status.error().message;
  EXPECT_FALSE(std::get<bool>(status.value().front().second));
  // The two points the read waited through joined the pending cycle.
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

TEST(LibreVna, AnAcquisitionLimitStopsTheContinuousRun) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"sweep.points", std::int64_t{11}}, {"if_bandwidth", 10e3}}, "the sweep");
  session.sink.request_after_frames(10, StopReason::pause); // the run ends by itself
  write_ok(session, {{"acquisition.limit", std::int64_t{2}}}, "the limit");
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 2U);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 2U);
  write_ok(session, {{"acquisition.limit", std::int64_t{1}}}, "the limit again");
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 3U);
  ASSERT_TRUE(session.run("single_sweep").has_value());
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 4U);
  write_ok(session, {{"continuous", true}}, "the continuous flag");
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 5U);
  write_ok(session, {{"mode", text("analyzer")}}, "the mode");
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 6U);
}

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
  // GUI vna.cpp:2037
  EXPECT_EQ(session.fake->f_start, 1000000000U);
  EXPECT_EQ(session.fake->f_stop, 1000000000U);
  EXPECT_EQ(session.fake->cdbm, -3000);
  EXPECT_EQ(session.fake->cdbm_stop, -2000);
}

TEST(LibreVna, ASegmentedSweepIsOneFrameOfItsPartsEachWithItsOwnSettings) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session,
           {{"sweep.type", text("segments")},
            {"trace[1].average_count", std::int64_t{2}},
            {"sweep.spacing", text("log")}, // of the window's sweep
            {"sweep.segments",
             to_table(std::vector<SweepSegment>{{.start_hz = 1e6, .stop_hz = 2e6, .points = 11, .if_bandwidth_hz = 50e3, .level_dbm = -30},
                                                {.start_hz = 2e6, .stop_hz = 3e6, .points = 5, .if_bandwidth_hz = 10e3, .level_dbm = -10},
                                                {.start_hz = 1e9, .stop_hz = 2e9, .points = 3, .if_bandwidth_hz = 100, .level_dbm = 0}})}},
           "the segments");
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_TRUE(frames.front().complete);
  EXPECT_EQ(std::get<std::vector<double>>(frames.front().x.points),
            (std::vector<double>{1.0e6, 1.1e6, 1.2e6, 1.3e6, 1.4e6, 1.5e6, 1.6e6, 1.7e6, 1.8e6, 1.9e6, 2.0e6, 2000001, 2250000, 2500000, 2750000, 3e6,
                                 1e9, 1.5e9, 2e9}));
  for(auto const &channel : frames.front().channels) {
    EXPECT_EQ(std::get<std::vector<std::complex<float>>>(channel.data).size(), 19U);
  }
  EXPECT_EQ(session.fake->generated_points(), 2 * 19);
  auto const sent = sent_of_type(session, PacketType::SweepSettings);
  ASSERT_EQ(sent.size(), 3U);
  auto const field = [&](std::size_t packet, std::size_t offset) { return fake_detail::at<std::uint16_t>(sent.at(packet).payload, offset); };
  for(auto const &[packet, points, if_bandwidth, cdbm] :
      {std::tuple{0U, 11, 50000, -3000}, std::tuple{1U, 5, 10000, -1000}, std::tuple{2U, 3, 100, 0}}) {
    EXPECT_EQ(field(packet, 16), points);
    EXPECT_EQ(field(packet, 18), if_bandwidth);
    EXPECT_EQ(static_cast<std::int16_t>(field(packet, 22)), cdbm);
  }
  EXPECT_FALSE(session.fake->log_sweep);
}

TEST(LibreVna, ASegmentedSweepGrowsOverItsWholeAxisAndGoesOnAfterAPause) {
  Session session;
  ASSERT_TRUE(session.open(test_options(30s))) << session.error.message;
  write_ok(session,
           {{"sweep.type", text("segments")},
            {"sweep.segments",
             to_table(std::vector<SweepSegment>{{.start_hz = 1e6, .stop_hz = 2e6, .points = 5, .if_bandwidth_hz = 1e3, .level_dbm = -30},
                                                {.start_hz = 1e9, .stop_hz = 2e9, .points = 5, .if_bandwidth_hz = 1e3, .level_dbm = -30}})}},
           "the segments");
  auto const partial = [&] {
    TestSink sink;
    sink.keep_partial = true;
    sink.request_after_frames(1, StopReason::pause);
    EXPECT_TRUE(session.device->acquire(sink).has_value());
    return sink.received_frames().at(0);
  };
  session.fake->budget = 3;
  auto frame = partial();
  EXPECT_EQ(std::get<std::vector<double>>(frame.x.points).size(), 10U);
  EXPECT_EQ(std::get<std::vector<double>>(frame.x.points).back(), 2e9);
  EXPECT_LE(frame.swept, 3U);
  session.fake->budget = 7; // in the second segment
  for(int attempt = 0; attempt < 20 && frame.swept < 7U; ++attempt) {
    frame = partial();
    EXPECT_FALSE(frame.complete);
  }
  EXPECT_EQ(frame.swept, 7U);
  session.fake->budget = -1;
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_TRUE(session.sink.received_frames().back().complete);
  EXPECT_EQ(sent_of_type(session, PacketType::SweepSettings).size(), 2U);
}

TEST(LibreVna, ARefusedSegmentEndsAcquireAndTheSweepStartsAfresh) {
  Session session;
  ASSERT_TRUE(session.open(test_options(30s))) << session.error.message;
  write_ok(session, {{"sweep.type", text("segments")}}, "the default segments");
  session.fake->budget = 50;
  TestSink paused;
  pause_mid_cycle(session, 50, paused);
  session.fake->budget = -1;
  session.fake->refuse = PacketType::SweepSettings;
  EXPECT_FALSE(session.device->acquire(session.sink).has_value());
  session.fake->refuse.reset();
  session.sink.request_after_frames(1, StopReason::pause);
  EXPECT_TRUE(session.device->acquire(session.sink).has_value());
}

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

// The device applies its stored table only with the bit.
TEST(LibreVna, AnAnalyzerFrameWithoutReceiverCorrectionIsUncalibrated) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}}, "the analyzer");
  session.sink.request_after_frames(1, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_FALSE(session.sink.received_frames().front().uncalibrated);
  write_ok(session, {{"apply_receiver_correction", false}}, "the correction off");
  session.sink.request(StopReason::none);
  session.sink.request_after_frames(2, StopReason::pause);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_TRUE(frames.back().uncalibrated);
  EXPECT_FALSE(session.fake->sa_arc);
}

TEST(LibreVna, ALibreVnaSweepGrowsInPartialFrames) {
  Session session;
  ASSERT_TRUE(session.open()) << session.error.message;
  write_ok(session, {{"mode", text("analyzer")}, {"sweep.points", std::int64_t{11}}, {"trace[1].mode", text("min_hold")}}, "the sweep");
  session.fake->point_delay = 60ms; // 660 ms, past two progress intervals
  auto const sweep_until_complete = [&session] {
    TestSink sink;
    sink.keep_partial = true;
    sink.count_complete_only = true;
    sink.request_after_frames(1, StopReason::idle);
    EXPECT_TRUE(session.device->acquire(sink).has_value());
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
  auto const second = sweep_until_complete();
  ASSERT_GE(second.size(), 2U);
  EXPECT_LT(second.front().swept, 11U);
  EXPECT_TRUE(std::isnan(std::get<std::vector<float>>(second.front().channels.front().data).back()));
  EXPECT_TRUE(second.back().complete);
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
  EXPECT_EQ(announced().back(), false);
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
