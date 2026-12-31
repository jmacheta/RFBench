// What the plugin leaves the instrument and the schema in, on FakeFsh.

#include <format>

#include <gtest/gtest.h>

#include "fsh_parse.hpp"
#include "fsh_session.hpp"
#include "rfbench/device/helpers.hpp"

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
  auto const nan_reply = [](char const *time, char const *count) { return std::format("1e9;1e8;1e4;{};1;{};WRIT;S12;-20;0;1", time, count); };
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
  auto options = Session::default_options();
  options.status_interval = std::chrono::years{10}; // longer than the PC has been on
  Session session{std::make_unique<FakeFsh>(state), options};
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

TEST(FshState, AFactorNameOfBothKindsSelectsTheOneOfItsSlot) {
  auto state = fake_state();
  keep_settings(*state);
  state->held["SAN"]["MMEM:CAT"] = "1,1,CABLE,pritrd,1,2023,07,25,13,14,48,CABLE,sectrd,1,2023,07,25,13,14,48";
  state->held["SAN"]["CORR:TRAN2:SEL"] = "\"CABLE\"";
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const values = session.read({Id{"correction.transducer[2].select"}});
  ASSERT_EQ(values.size(), 1U);
  EXPECT_EQ(std::get<std::string>(values[0].second), "CABLE.sectrd");
}

TEST(FshState, AnIntegerWrittenToARealIsApplied) {
  auto state = fake_state();
  keep_settings(*state);
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const report = session.write({{Id{"ref_level"}, Value{std::int64_t{-20}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
}

TEST(FshState, ASingleSweepDroppedByAWriteOrAMarkerActionStartsAgain) {
  for(bool const marker : {false, true}) {
    auto state = fake_state();
    state->answers.merge(recorded_answers({"AFshReadsTheDeviceMarkerResults"}));
    Session session{std::make_unique<FakeFsh>(state)};
    ASSERT_TRUE(session.ok()) << session.message();
    session.write({{Id{"continuous"}, Value{false}}});
    ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
    state->answers["*ESR?"] = "0\n";
    auto first = session.fresh_sink();
    first.stop_after("*CLS;:INIT;*OPC\n", 1, StopReason::pause);
    ASSERT_TRUE(session.device().acquire(first).has_value());
    state->answers["*ESR?"] = "1\n";
    if(marker) {
      ASSERT_TRUE(session.device().run("noise_marker", {{Id{"frequency"}, Value{433.92e6}}}, session.sink()).has_value());
    } else {
      session.write({{Id{"rbw"}, Value{10e3}}});
    }
    auto sink = session.fresh_sink();
    sink.idle_after_frames(1);
    ASSERT_TRUE(session.device().acquire(sink).has_value());
    EXPECT_EQ(sink.frames().size(), 1U) << (marker ? "marker" : "write");
  }
}

TEST(FshState, ACloseAfterASingleSweepLetsThePanelSweepAgain) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"continuous"}, Value{false}}});
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  session.take().reset();
  EXPECT_TRUE(state->continuous);
}

TEST(FshState, APresetForgetsTheTraceFormatAndTheArmedSweep) {
  auto state = fake_state();
  keep_settings(*state);
  state->held["SAN"]["SWE:TIME"] = "0.001";
  state->preset = state->held;
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  auto watched = session.fresh_sink();
  watched.stop_after("TRAC:DATA? TRACE1\n", 1, StopReason::pause);
  ASSERT_TRUE(session.device().acquire(watched).has_value());
  ASSERT_TRUE(session.device().run("preset", {}, session.sink()).has_value());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(2);
  auto const again = session.device().acquire(sink);
  EXPECT_TRUE(again.has_value()) << again.error().message;

  session.write({{Id{"continuous"}, Value{false}}});
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  ASSERT_TRUE(session.device().run("preset", {}, session.sink()).has_value());
  auto const mark = session.log().size();
  auto after = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(after).has_value());
  EXPECT_EQ(session.log().count_writes("*CLS;:INIT;*OPC\n", "", mark), 0);
}


TEST(FshState, ARefusedWriteDuringASweepDoesNotEndIt) {
  auto state = fake_state();
  keep_settings(*state);
  state->held["SAN"]["SWE:TIME"] = "0.001";
  state->held["SAN"]["*ESR"] = "0";
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"continuous"}, Value{false}}});
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto started = session.fresh_sink();
  started.stop_after("*ESR?\n", 1, StopReason::pause);
  ASSERT_TRUE(session.device().acquire(started).has_value());
  state->refuses.insert("DISP:TRAC:Y:RPOS");
  auto const report = session.write({{Id{"display.ref_position"}, Value{std::int64_t{1}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::rejected);
  state->held["SAN"]["*ESR"] = "1";
  auto sink = session.fresh_sink();
  auto const done = session.device().acquire(sink);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  EXPECT_EQ(sink.frames().size(), 1U);
}

TEST(FshState, AReadOfOneValueLeavesTheOtherChangesOfThePanelToBeTold) {
  auto state = fake_state();
  keep_settings(*state);
  state->held["SAN"]["SWE:TIME"] = "0.001";
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  state->held["SAN"]["BAND"] = "1000";
  state->held["SAN"]["FREQ:CENT"] = "200000000";
  session.read({Id{"sweep.center"}});
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  Values told;
  for(auto const &[values, sequence] : sink.changed()) {
    told.append_range(values);
  }
  EXPECT_NE(find(told, "rbw"), nullptr);
  EXPECT_NE(find(told, "sweep.center"), nullptr);
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].settings_sequence, sink.changed().back().second);
}

TEST(FshState, TheVideoTriggerIsOfferedInZeroSpanOnly) {
  auto state = fake_state();
  keep_settings(*state);
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const offers_video = [&session] {
    auto const schema = session.device().schema();
    return std::ranges::contains(find_parameter(schema.parameters, "trigger.source")->choices, std::string{"video"}, &Choice::id);
  };
  EXPECT_FALSE(offers_video());
  auto const both = session.write({{Id{"trigger.source"}, Value{std::string{"video"}}}, {Id{"sweep.span"}, Value{0.0}}});
  ASSERT_EQ(both.results.size(), 2U);
  EXPECT_EQ(both.results[0].outcome, Outcome::applied) << both.results[0].message;
  EXPECT_TRUE(both.schema_changed);
  EXPECT_TRUE(offers_video());
  auto const wide =
      session.write({{Id{"sweep.span"}, Value{1e6}}, {Id{"trigger.source"}, Value{std::string{"video"}}}});
  ASSERT_EQ(wide.results.size(), 2U);
  EXPECT_EQ(wide.results[1].outcome, Outcome::rejected);
}

TEST(FshState, TheFramesAfterAShapingWriteCarryTheNewFlags) {
  auto state = fake_state();
  keep_settings(*state);
  state->held["SAN"]["SWE:TIME"] = "0.001";
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  auto before = session.fresh_sink();
  before.stop_after("TRAC:DATA? TRACE1\n", 2, StopReason::pause); // the watch goes on, as around a write
  ASSERT_TRUE(session.device().acquire(before).has_value());
  ASSERT_FALSE(before.frames().at(0).overload);
  state->held["SAN"]["STAT:QUES:POW"] = "4";
  session.write({{Id{"attenuation"}, Value{0.0}}});
  auto after = session.fresh_sink();
  after.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(after).has_value());
  EXPECT_TRUE(after.frames().at(0).overload);
}

TEST(FshState, AFactorDeletedAtTheInstrumentIsNotSelected) {
  auto state = fake_state();
  keep_settings(*state);
  state->held["SAN"]["MMEM:CAT"] = "1,1,CABLE,pritrd,1,2023,07,25,13,14,48";
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  state->held["SAN"]["MMEM:CAT"] = "0,0";
  auto const report = session.write({{Id{"correction.transducer[1].select"}, Value{std::string{"CABLE.pritrd"}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::rejected);
  EXPECT_EQ(report.results[0].message, "the instrument no longer has this factor");
  EXPECT_EQ(session.log().count_writes("CORR:TRAN1:SEL 'CABLE.pritrd'\n", ""), 0);
  EXPECT_TRUE(report.schema_changed);
}

} // namespace
