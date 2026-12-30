// What the plugin leaves the instrument and the schema in, on FakeFsh.

#include <format>

#include <gtest/gtest.h>

#include "fsh_session.hpp"

namespace {

using namespace rfbench::fsh_test;

FshOptions short_limit() {
  auto options = Session::default_options();
  options.sweep_limit_floor = 300ms;
  return options;
}

TEST(FshState, AMarkerActionAfterContinuousOffStillEndsItsSweep) {
  auto state = fake_state();
  state->answers.merge(recorded_answers({"AFshReadsTheDeviceMarkerResults"}));
  Session session{std::make_unique<FakeFsh>(state), short_limit()};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"continuous"}, Value{false}}});
  auto const done = session.device().run("noise_marker", {{Id{"frequency"}, Value{433.92e6}}}, session.sink());
  ASSERT_TRUE(done.has_value()) << done.error().message;
  EXPECT_FALSE(state->continuous) << "continuous is off: the sweep stays off";
}

TEST(FshState, ASweepTimeOrCountOutOfReachIsADeviceError) {
  auto const nan_reply = [](char const *time, char const *count) {
    return std::format("1e9;1e8;1e4;{};1;{};WRIT;S12;-20;0;1", time, count);
  };
  ASSERT_TRUE(parse_fsh_nan_settings(nan_reply("0.01", "1")).has_value());
  for(auto const &reply : {nan_reply("-1", "1"), nan_reply("1e300", "1"), nan_reply("0.01", "1e300"), nan_reply("0.01", "-1")}) {
    auto const parsed = parse_fsh_nan_settings(reply);
    ASSERT_FALSE(parsed.has_value()) << reply;
    EXPECT_EQ(parsed.error().code, Code::device_error);
  }
  auto const settings = [](char const *time, char const *count) {
    return std::format("4e8;2e6;1e4;0;1e5;1;RMS;WRIT;{};-30;0;15;0;0;{};1;IMM;POS;50;INT;100;DBM;0;10;LOG;50;1e6", count, time);
  };
  ASSERT_TRUE(parse_fsh_settings(settings("0.1", "1")).has_value());
  EXPECT_FALSE(parse_fsh_settings(settings("-1", "1")).has_value());
  EXPECT_FALSE(parse_fsh_settings(settings("1e300", "1")).has_value());
  EXPECT_FALSE(parse_fsh_settings(settings("0.1", "1e300")).has_value());
  EXPECT_FALSE(parse_fsh_gps_position("1;1,2,3;1,2,3;5;1e300;HIGH").has_value());
}

TEST(FshState, ACenterTurnedAtThePanelDuringAWatchMovesTheAxisOfTheNextFrame) {
  auto state = fake_state();
  keep_settings(*state);
  auto options = Session::default_options();
  options.status_interval = 0ms; // a poll before every frame
  Session session{std::make_unique<FakeFsh>(state), options};
  ASSERT_TRUE(session.ok()) << session.message();
  state->held["SAN"]["SWE:TIME"] = "0.001";
  state->held["SAN"]["FREQ:CENT"] = "200000000";
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  auto const done = session.device().acquire(sink);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &grid = std::get<Grid>(frames[0].x.points);
  EXPECT_DOUBLE_EQ((grid.start + grid.stop) / 2, 200e6);
}

TEST(FshState, AUnitTurnedAtThePanelAndReadIsStillToldAsASchemaChange) {
  auto state = fake_state();
  keep_settings(*state);
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  state->held["SAN"]["SWE:TIME"] = "0.001";
  state->held["SAN"]["UNIT:POW"] = "DBUV";
  session.read();
  auto sink = session.fresh_sink();
  sink.idle_after_frames(2);
  auto const done = session.device().acquire(sink);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  EXPECT_EQ(sink.schema_changes(), 1U);
}

} // namespace
