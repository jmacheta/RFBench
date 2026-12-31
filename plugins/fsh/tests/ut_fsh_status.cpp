#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "fsh_session.hpp"

#include "rfbench/plugins/fsh/fsh_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::fsh;
using namespace std::chrono_literals;
using namespace rfbench::fsh_test;

// The poll reads the flags, the display values and the unit in one round trip.
TEST(Fsh, AnFshContinuousStatusPollReportsADisplayChange) {
  FshOptions options = Session::default_options();
  options.status_interval = 300ms; // the hardware test's value
  Session session{"AFshContinuousStatusPollSeesADisplayChange", options};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const before = session.read({Id{"ref_level"}, Id{"display.range"}, Id{"unit.power"}});
  ASSERT_TRUE(find(before, "ref_level") != nullptr && find(before, "display.range") != nullptr && find(before, "unit.power") != nullptr);
  session.write({{Id{"unit.power"}, Value{std::string{"DBM"}}}}); // the hardware test's preamble

  std::this_thread::sleep_for(400ms); // the poll is due at the first watch
  auto first = session.fresh_sink();
  first.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(first).has_value());
  EXPECT_TRUE(first.changed().empty()) << "the first poll reads the values the session found";
  EXPECT_EQ(first.schema_changes(), 0U);
  auto const frames = first.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const sequence = frames[0].settings_sequence;

  // The hardware session changed DISP:TRAC:Y:RLEV to -40, DISP:TRAC:Y to 80 and UNIT:POW to DBUV on a second connection.
  std::this_thread::sleep_for(400ms);
  auto middle = session.fresh_sink();
  middle.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(middle).has_value());
  auto const changed = middle.changed();
  ASSERT_EQ(changed.size(), 1U) << "the poll that reads the change reports it once";
  EXPECT_EQ(changed[0].second, sequence + 1) << "unit.power is shapes_data: the sequence rises first";
  ASSERT_TRUE(find(changed[0].first, "ref_level") != nullptr);
  ASSERT_TRUE(find(changed[0].first, "display.range") != nullptr);
  ASSERT_TRUE(find(changed[0].first, "unit.power") != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "ref_level")), 66.99) << "−40 dBm converts to 66.99 dBµV";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "display.range")), 80.0);
  EXPECT_EQ(std::get<std::string>(*find(changed[0].first, "unit.power")), "DBUV");
  EXPECT_EQ(middle.schema_changes(), 1U) << "the unit change is a schema change";
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.tag == "spectrum.ref_level") {
      EXPECT_EQ(parameter.unit, "dBµV");
    }
  }
  auto const middle_frames = middle.frames();
  ASSERT_EQ(middle_frames.size(), 1U);
  EXPECT_EQ(middle_frames[0].settings_sequence, sequence + 1);
  EXPECT_EQ(middle_frames[0].channels[0].unit, "dBµV") << "the frame after the poll carries the new unit";

  std::this_thread::sleep_for(400ms);
  auto third = session.fresh_sink();
  third.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(third).has_value());
  EXPECT_TRUE(third.changed().empty()) << "the next poll, unchanged, reports nothing";
  ASSERT_EQ(third.frames().size(), 1U);
}

// With the receiver off no position query goes.
TEST(Fsh, AnFshOpenWithTheReceiverOffSendsNoPositionQuery) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const open_sent = session.log().writes_from(0);
  ASSERT_FALSE(open_sent.empty());
  EXPECT_EQ(open_sent.back(), gps_state_query_text) << "the open's writes end with the GPS state line";
  EXPECT_TRUE(std::ranges::none_of(open_sent, [](auto const &written) { return written.starts_with("SYST:POS:VAL?"); }))
      << "the open sent a position query while the receiver is off";
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  auto const mark = session.log().size();
  auto const values = session.read();
  EXPECT_EQ(std::get<bool>(*find(values, "gps.receiver")), false);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(values, "gps.correction")), 1.0); // the state line's third field
  EXPECT_EQ(std::get<std::string>(*find(values, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.latitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.longitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.altitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.satellites")));
  auto const read_sent = session.log().writes_from(mark);
  EXPECT_EQ(read_sent.back(), gps_state_query_text) << "the read ends with the GPS state line";
  EXPECT_TRUE(std::ranges::none_of(read_sent, [](auto const &written) { return written.starts_with("SYST:POS:VAL?"); }))
      << "the read sent a position query while the receiver is off";
}

TEST(Fsh, AnFshOpenWithTheReceiverOnAndNoConnectionSendsNoPositionQuery) {
  Session session{"AFshOpens.gpson"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const open_sent = session.log().writes_from(0);
  EXPECT_EQ(open_sent.back(), gps_state_query_text);
  EXPECT_TRUE(std::ranges::none_of(open_sent, [](auto const &written) { return written.starts_with("SYST:POS:VAL?"); }));
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  auto const mark = session.log().size();
  auto const values = session.read();
  EXPECT_EQ(std::get<bool>(*find(values, "gps.receiver")), true);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(values, "gps.correction")), 1.0); // the state line's third field
  EXPECT_EQ(std::get<std::string>(*find(values, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.latitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.longitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.altitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(values, "position.satellites")));
  auto const read_sent = session.log().writes_from(mark);
  EXPECT_EQ(read_sent.back(), gps_state_query_text);
  EXPECT_TRUE(std::ranges::none_of(read_sent, [](auto const &written) { return written.starts_with("SYST:POS:VAL?"); }));
}

// Scripted: the bench has no GPS receiver.
TEST(Fsh, AnFshOpenWithTheReceiverOnAndConnectedReadsThePosition) {
  Session session{"AFshOpens.gpsfix"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const open_sent = session.log().writes_from(0);
  ASSERT_GE(open_sent.size(), 2U);
  EXPECT_EQ(open_sent[open_sent.size() - 2], gps_state_query_text);
  EXPECT_EQ(open_sent.back(), gps_position_query_text);
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  auto const mark = session.log().size();
  auto const values = session.read();
  EXPECT_EQ(std::get<std::string>(*find(values, "position.fix")), "low");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(values, "position.latitude")), dms(48, 7, 40));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(values, "position.longitude")), dms(11, 36, 46.2));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(values, "position.altitude")), 554.1);
  EXPECT_EQ(std::get<std::int64_t>(*find(values, "position.satellites")), 8);
  auto const read_sent = session.log().writes_from(mark);
  ASSERT_GE(read_sent.size(), 2U);
  EXPECT_EQ(read_sent[read_sent.size() - 2], gps_state_query_text);
  EXPECT_EQ(read_sent.back(), gps_position_query_text) << "the read of every id sends both lines again";
}

TEST(Fsh, AnFshPollSendsNoPositionQueryWhileTheReceiverIsOff) {
  FshOptions options = Session::default_options();
  options.status_interval = 300ms;
  Session session{"AFshContinuousStatusPollSeesADisplayChange", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.read({Id{"ref_level"}, Id{"display.range"}, Id{"unit.power"}});
  session.write({{Id{"unit.power"}, Value{std::string{"DBM"}}}}); // the hardware test's preamble
  std::this_thread::sleep_for(400ms);
  auto first = session.fresh_sink();
  first.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(first).has_value());
  std::this_thread::sleep_for(400ms);
  auto middle = session.fresh_sink();
  middle.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(middle).has_value());
  auto const sent = session.log().writes_from(0);
  EXPECT_TRUE(std::ranges::find(sent, std::string{status_poll_text}) != sent.end()) << "the polls write the whole status line";
  EXPECT_TRUE(std::ranges::none_of(sent, [](auto const &written) { return written.starts_with("SYST:POS:VAL?"); }))
      << "a poll sent a position query while the receiver is off";
  for(auto const &[values, sequence] : middle.changed()) {
    for(auto const &[id, value] : values) {
      EXPECT_FALSE(id.starts_with("position.")) << "the poll holds a position id";
      EXPECT_NE(id, "gps.receiver") << "the poll holds a gps id";
    }
  }
}

// Every poll writes the whole status line and then the position line.
TEST(Fsh, AnFshPollSendsThePositionQueryWhenTheReceiverIsOnAndConnected) {
  FshOptions options = Session::default_options();
  options.status_interval = 300ms;
  Session session{"AFshContinuousStatusPollSeesADisplayChange.gpspoll", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.read({Id{"ref_level"}, Id{"display.range"}, Id{"unit.power"}});
  session.write({{Id{"unit.power"}, Value{std::string{"DBM"}}}}); // the hardware test's preamble
  std::this_thread::sleep_for(400ms);
  auto first = session.fresh_sink();
  first.idle_after_frames(1);
  auto const mark = session.log().size();
  ASSERT_TRUE(session.device().acquire(first).has_value());
  auto const sent = session.log().writes_from(mark);
  ASSERT_GE(sent.size(), 3U);
  EXPECT_EQ(sent[1], status_poll_text) << "the poll writes the whole status line";
  EXPECT_EQ(sent[2], gps_position_query_text) << "the poll writes the position line after it";
  auto const changed = first.changed();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_TRUE(std::get<bool>(*find(changed[0].first, "gps.receiver")));
  EXPECT_EQ(std::get<std::string>(*find(changed[0].first, "position.fix")), "low");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "position.latitude")), dms(48, 7, 40));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "position.longitude")), dms(11, 36, 46.2));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "position.altitude")), 554.1);
  EXPECT_EQ(std::get<std::int64_t>(*find(changed[0].first, "position.satellites")), 8);
  auto const frames = first.frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(changed[0].second, frames[0].settings_sequence) << "the sequence stands";
}

TEST(Fsh, AnFshSingleMeasurementPollSendsThePositionQueryWhenTheReceiverIsOnAndConnected) {
  FshOptions options = Session::default_options();
  options.status_interval = 1000ms;
  Session session{"AFshOpens.singlegpsfix", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  session.read();
  session.write({{Id{"continuous"}, Value{false}}});
  std::this_thread::sleep_for(1100ms);
  auto const mark = session.log().size();
  auto first = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(first).has_value());
  EXPECT_EQ(session.log().writes_from(mark), (std::vector<std::string>{"INST?\n", settings_query_text, "SYST:POW:SOUR?\n", "SYST:POW:STAT?\n",
                                                                       gps_state_query_text, gps_position_query_text}));
  auto const changed = first.changed();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_TRUE(std::get<bool>(*find(changed[0].first, "gps.receiver")));
  EXPECT_EQ(std::get<std::string>(*find(changed[0].first, "position.fix")), "low");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "position.latitude")), dms(48, 7, 40));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "position.longitude")), dms(11, 36, 46.2));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "position.altitude")), 554.1);
  EXPECT_EQ(std::get<std::int64_t>(*find(changed[0].first, "position.satellites")), 8);
  EXPECT_EQ(changed[0].second, 1U) << "the sequence stands";
}

// The poll's position reply is `VAL?` `0`.
TEST(Fsh, AnFshReadResetsThePositionCopyWhenTheFixIsLost) {
  FshOptions options = Session::default_options();
  options.status_interval = 1000ms;
  Session session{"AFshOpens.gpsfix.lostfix", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  auto const held = session.read();
  EXPECT_EQ(std::get<std::string>(*find(held, "position.fix")), "low");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(held, "position.latitude")), dms(48, 7, 40));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(held, "position.longitude")), dms(11, 36, 46.2));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(held, "position.altitude")), 554.1);
  EXPECT_EQ(std::get<std::int64_t>(*find(held, "position.satellites")), 8);
  session.write({{Id{"continuous"}, Value{false}}});
  std::this_thread::sleep_for(1100ms);
  auto first = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(first).has_value());
  auto const changed = first.changed();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_EQ(std::get<std::string>(*find(changed[0].first, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(changed[0].first, "position.latitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(changed[0].first, "position.longitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(changed[0].first, "position.altitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(changed[0].first, "position.satellites")));
}

// The write sends the `SYST:POS:GPS` command, the state line read-back and no settings query.
TEST(Fsh, AnFshWritesTheReceiverSwitchAndReadsItBack) {
  Session session{"AFshSwitchesTheGpsReceiverAndReadsBackItsState"};
  ASSERT_TRUE(session.ok()) << session.message();
  std::vector<Id> const gps_ids{Id{"gps.receiver"},       Id{"gps.correction"},    Id{"position.fix"},       Id{"position.latitude"},
                                Id{"position.longitude"}, Id{"position.altitude"}, Id{"position.satellites"}};
  auto const found = session.read(gps_ids);
  auto const receiver = std::get<bool>(*find(found, "gps.receiver"));
  auto const mark = session.log().size();
  auto const report = session.write({{Id{"gps.receiver"}, Value{!receiver}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(std::get<bool>(report.results[0].value), !receiver);
  EXPECT_EQ(std::get<bool>(*find(report.changed, "gps.receiver")), !receiver);
  EXPECT_EQ(report.settings_sequence, 1U) << "the switch raises no sequence";
  auto const sent = session.log().writes_from(mark);
  EXPECT_EQ(sent, (std::vector<std::string>{std::string{"SYST:POS:GPS "} + (receiver ? "OFF" : "ON") + "\n", gps_state_query_text}))
      << "the write sends the command and the state line read-back, no settings query";
  auto const back_mark = session.log().size();
  auto const back = session.write({{Id{"gps.receiver"}, Value{receiver}}});
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;
  EXPECT_EQ(std::get<bool>(back.results[0].value), receiver);
  EXPECT_EQ(back.settings_sequence, 1U) << "the switch raises no sequence";
  auto const back_sent = session.log().writes_from(back_mark);
  EXPECT_EQ(back_sent, (std::vector<std::string>{std::string{"SYST:POS:GPS "} + (receiver ? "ON" : "OFF") + "\n", gps_state_query_text}));
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), 0) << "no measurement is dropped";
}

TEST(Fsh, AnFshFrameProvenanceCarriesThePositionWithAValidFix) {
  Session session{"AFshSweepsOnce.gpsfix"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &provenance = frames[0].provenance;
  EXPECT_EQ(std::get<std::string>(*find(provenance, "position.fix")), "low");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(provenance, "position.latitude")), dms(48, 7, 40));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(provenance, "position.longitude")), dms(11, 36, 46.2));
  EXPECT_DOUBLE_EQ(std::get<double>(*find(provenance, "position.altitude")), 554.1);
  EXPECT_EQ(std::get<std::int64_t>(*find(provenance, "position.satellites")), 8);
}

// `position.fix` is `none`, the coordinates and the satellites carry no value.
TEST(Fsh, AnFshFrameProvenanceCarriesNoPositionValuesWithoutAValidFix) {
  Session session{"AFshSweepsOnce"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &provenance = frames[0].provenance;
  EXPECT_EQ(std::get<std::string>(*find(provenance, "position.fix")), "none");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(provenance, "position.latitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(provenance, "position.longitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(provenance, "position.altitude")));
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(provenance, "position.satellites")));
}

TEST(Fsh, AnFshPollsStatusAtItsInterval) {
  FshOptions options = Session::default_options();
  options.status_interval = 1000ms;
  Session session{"AFshOpens.status", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  session.read();
  session.write({{Id{"continuous"}, Value{false}}});
  std::this_thread::sleep_for(1100ms);
  auto const first_mark = session.log().size();
  auto first = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(first).has_value());
  EXPECT_EQ(session.log().writes_from(first_mark),
            (std::vector<std::string>{"INST?\n", settings_query_text, "SYST:POW:SOUR?\n", "SYST:POW:STAT?\n", gps_state_query_text}));
  auto const changed = first.changed();
  ASSERT_EQ(changed.size(), 1U);
  EXPECT_EQ(changed[0].second, 2U) << "a shaping change raises the sequence before it is reported";
  ASSERT_NE(find(changed[0].first, "ref_level"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0].first, "ref_level")), -20.0);
  ASSERT_NE(find(changed[0].first, "unit.power"), nullptr);
  EXPECT_EQ(std::get<std::string>(*find(changed[0].first, "unit.power")), "DBUV");
  EXPECT_EQ(first.schema_changes(), 1U) << "the unit change is a schema change";
  auto const second_mark = session.log().size();
  auto second = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(second).has_value());
  EXPECT_EQ(session.log().writes_from(second_mark), std::vector<std::string>{"INST?\n"});
  EXPECT_TRUE(second.changed().empty());
}

TEST(Fsh, AnUnchangedStatusReportsNothing) {
  FshOptions options = Session::default_options();
  options.status_interval = 1000ms;
  Session session{"AFshOpens", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}}); // the hardware test's first call
  session.read();
  session.write({{Id{"continuous"}, Value{false}}});
  std::this_thread::sleep_for(1100ms);
  auto first = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(first).has_value());
  EXPECT_TRUE(first.changed().empty());
}

} // namespace
