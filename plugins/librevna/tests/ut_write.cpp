// The write, read and run of the librevna plugin (doc/plugins/librevna.md §2c, §4). The replies of the fake GUI are scripted from the
// document, not recorded.

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "test_support.hpp"

namespace {

using namespace rfbench::librevna_test;

WriteResult const *result_of(WriteReport const &report, std::string_view id) {
  auto const found = std::ranges::find(report.results, id, &WriteResult::id);
  return found == report.results.end() ? nullptr : &*found;
}

Value text(std::string value) { return Value{std::move(value)}; }

// An attached GUI in the network analyzer or the analyzer mode, connected, with a window of 100 to 200 MHz.
void attach(Session &session, std::string mode = "VNA") {
  session.gui->connected = "209D30805532";
  session.gui->mode = std::move(mode);
  session.gui->vna_start = 100e6;
  session.gui->vna_stop = 200e6;
  session.gui->sa_start = 100e6;
  session.gui->sa_stop = 200e6;
  ASSERT_TRUE(session.open_attached());
}

TEST(LibreVna, ALibreVnaSendsTheWindowAsOneStartAndOneStopInThatOrder) {
  Session session;
  attach(session);
  auto const before = session.gui->command_count();
  auto const report = session.write({{"sweep.stop", 500e6}, {"sweep.start", 400e6}});
  ASSERT_TRUE(report.has_value());
  Commands const sent = session.gui->commands_from(before);
  EXPECT_EQ(std::vector<std::string>(sent.begin(), sent.begin() + 2), (Commands{"VNA:FREQ:START 400000000", "VNA:FREQ:STOP 500000000"}));
  EXPECT_EQ(sent.size(), 2U + 7U);
  EXPECT_EQ(result_of(report.value(), "sweep.stop")->outcome, Outcome::applied);
  EXPECT_EQ(result_of(report.value(), "sweep.start")->outcome, Outcome::applied);
  EXPECT_EQ(result_of(report.value(), "sweep.start")->id, "sweep.start");
  EXPECT_EQ(report.value().results.front().id, "sweep.stop"); // results are in request order
  EXPECT_EQ(std::get<double>(*find_value(report.value().changed, "sweep.center")), 450e6);
  EXPECT_EQ(report.value().settings_sequence, 2U);
  EXPECT_FALSE(report.value().schema_changed);
}

TEST(LibreVna, ALibreVnaWindowFollowsCenterAndSpanInRequestOrder) {
  Session session;
  attach(session);
  auto const report = session.write({{"sweep.center", 500e6}, {"sweep.span", 20e6}});
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(session.gui->vna_start, 490e6);
  EXPECT_EQ(session.gui->vna_stop, 510e6);
  EXPECT_EQ(result_of(report.value(), "sweep.center")->outcome, Outcome::applied);
  EXPECT_EQ(std::get<double>(result_of(report.value(), "sweep.span")->value), 20e6);
}

TEST(LibreVna, ALibreVnaCoercesAWindowWithStartAboveStop) {
  Session session;
  attach(session);
  auto const report = session.write({{"sweep.start", 300e6}});
  ASSERT_TRUE(report.has_value());
  auto const *start = result_of(report.value(), "sweep.start");
  EXPECT_EQ(start->outcome, Outcome::coerced);
  EXPECT_EQ(std::get<double>(start->value), 300e6);
  EXPECT_EQ(session.gui->vna_start, 300e6);
  EXPECT_EQ(session.gui->vna_stop, 300e6); // the stop moved onto the start the entry wrote
  auto const both = session.write({{"sweep.start", 700e6}, {"sweep.stop", 800e6}});
  ASSERT_TRUE(both.has_value());
  EXPECT_EQ(result_of(both.value(), "sweep.start")->outcome, Outcome::applied); // a later edge entry that lands ends the collapse
  EXPECT_EQ(result_of(both.value(), "sweep.stop")->outcome, Outcome::applied);
  EXPECT_EQ(session.gui->vna_start, 700e6);
  EXPECT_EQ(session.gui->vna_stop, 800e6);
  auto const inverted = session.write({{"sweep.stop", 600e6}, {"sweep.start", 650e6}});
  ASSERT_TRUE(inverted.has_value());
  EXPECT_EQ(result_of(inverted.value(), "sweep.stop")->outcome, Outcome::coerced);
  EXPECT_EQ(result_of(inverted.value(), "sweep.start")->outcome, Outcome::coerced);
  EXPECT_EQ(session.gui->vna_start, 650e6);
  EXPECT_EQ(session.gui->vna_stop, 650e6);
}

TEST(LibreVna, ALibreVnaRejectsANegativeSpanAndSendsNothing) {
  Session session;
  attach(session);
  auto const before = session.gui->command_count();
  auto const report = session.write({{"sweep.center", 150e6}, {"sweep.span", -1e6}});
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(result_of(report.value(), "sweep.center")->outcome, Outcome::rejected);
  EXPECT_EQ(result_of(report.value(), "sweep.span")->outcome, Outcome::rejected);
  EXPECT_NE(result_of(report.value(), "sweep.span")->message.find("sweep.span"), std::string::npos);
  EXPECT_EQ(session.gui->command_count(), before);
}

TEST(LibreVna, ALibreVnaReportsTheValuesTheGuiClamped) {
  Session session;
  attach(session);
  auto const report = session.write({{"sweep.stop", 7e9}, {"if_bandwidth", 5.0}, {"sweep.points", std::int64_t{99999}}});
  ASSERT_TRUE(report.has_value());
  auto const *stop = result_of(report.value(), "sweep.stop");
  EXPECT_EQ(stop->outcome, Outcome::coerced);
  EXPECT_EQ(std::get<double>(stop->value), 6e9);
  auto const *bandwidth = result_of(report.value(), "if_bandwidth");
  EXPECT_EQ(bandwidth->outcome, Outcome::coerced);
  EXPECT_EQ(std::get<double>(bandwidth->value), 10);
  auto const *points = result_of(report.value(), "sweep.points");
  EXPECT_EQ(points->outcome, Outcome::coerced);
  EXPECT_EQ(std::get<std::int64_t>(points->value), 4501);
  EXPECT_NE(points->message.find("sweep.points"), std::string::npos);
}

TEST(LibreVna, ALibreVnaCoercesALevelToTheLimitsOfTheDevice) {
  Session session;
  attach(session);
  auto const before = session.gui->command_count();
  auto const report = session.write({{"generator.level", 5.0}});
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(result_of(report.value(), "generator.level")->outcome, Outcome::coerced);
  EXPECT_EQ(std::get<double>(result_of(report.value(), "generator.level")->value), 0);
  EXPECT_EQ(session.gui->commands_from(before).front(), "VNA:STIM:LVL 0"); // the device's own maximum, nothing above it is sent
  auto const low = session.write({{"generator.level", -60.0}});
  ASSERT_TRUE(low.has_value());
  EXPECT_EQ(result_of(low.value(), "generator.level")->outcome, Outcome::coerced);
  EXPECT_EQ(std::get<double>(result_of(low.value(), "generator.level")->value), -40);
  auto const fine = session.write({{"generator.level", -30.0}});
  EXPECT_EQ(result_of(fine.value(), "generator.level")->outcome, Outcome::applied);
  EXPECT_EQ(session.gui->stimulus, -30);
}

TEST(LibreVna, ALibreVnaWritesTheSettingsOfTheAnalyzerAndReadsThemBack) {
  Session session;
  attach(session, "SA");
  auto const before = session.gui->command_count();
  auto const report = session.write({{"rbw", 100e3}, {"detector", text("neg_peak")}, {"dft_window", text("flattop")}, {"trace[1].mode", text("max_hold")},
                                     {"trace[1].average_count", std::int64_t{4}}, {"sweep.points", std::int64_t{1001}}});
  ASSERT_TRUE(report.has_value());
  for (auto const &result : report.value().results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  Commands const sent = session.gui->commands_from(before);
  EXPECT_EQ(std::vector<std::string>(sent.begin(), sent.begin() + 5), (Commands{"SA:ACQ:RBW 100000", "SA:ACQ:DET -PEAK", "SA:ACQ:WIND FLATTOP", "SA:TRAC:TYPE PORT1 MAXHOLD", "SA:ACQ:AVG 4"}));
  EXPECT_EQ(sent.size(), 5U + 11U); // the 11 settings queries of the analyzer
  EXPECT_EQ(session.gui->detector, "-PEAK");
  EXPECT_EQ(std::get<std::string>(result_of(report.value(), "detector")->value), "neg_peak");
}

TEST(LibreVna, ALibreVnaRejectsEverythingItCannotApply) {
  Session session;
  attach(session);
  auto const before = session.gui->command_count();
  auto const report = session.write({{"no.such", 1.0},
                                     {"sweeping", true},
                                     {"if_bandwidth", text("fast")},
                                     {"sweep.start", std::numeric_limits<double>::quiet_NaN()},
                                     {"s_parameters.select", text("other")},
                                     {"s_parameters.select2", text("x")},
                                     {"rbw", 1000.0},
                                     {"detector", text("peak")},
                                     {"sweep.points", 10.5}});
  ASSERT_TRUE(report.has_value());
  for (auto const &result : report.value().results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
    EXPECT_NE(result.message.find(result.id), std::string::npos) << result.message;
  }
  EXPECT_NE(result_of(report.value(), "rbw")->message.find("network analyzer mode"), std::string::npos);
  EXPECT_EQ(session.gui->command_count(), before);
  EXPECT_EQ(report.value().settings_sequence, 1U);
}

TEST(LibreVna, TheAnalyzerRejectsAPointCountOtherThan1001) {
  Session session;
  attach(session, "SA");
  auto const report = session.write({{"sweep.points", std::int64_t{501}}});
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(result_of(report.value(), "sweep.points")->outcome, Outcome::rejected);
}

TEST(LibreVna, ARefusedCommandRejectsItsEntriesWithTheGuiMessage) {
  Session session;
  attach(session);
  session.gui->refused.insert("VNA:ACQ:IFBW");
  auto const report = session.write({{"if_bandwidth", 20e3}, {"sweep.points", std::int64_t{101}}});
  ASSERT_TRUE(report.has_value());
  auto const *bandwidth = result_of(report.value(), "if_bandwidth");
  EXPECT_EQ(bandwidth->outcome, Outcome::rejected);
  EXPECT_NE(bandwidth->message.find("a command error"), std::string::npos);
  EXPECT_EQ(result_of(report.value(), "sweep.points")->outcome, Outcome::applied);
}

TEST(LibreVna, AWriteThatLosesTheConnectionIsAnError) {
  Session session;
  attach(session);
  session.gui->end_of_stream = true;
  auto const report = session.write({{"sweep.start", 150e6}});
  ASSERT_FALSE(report.has_value());
  EXPECT_EQ(report.error().code, Code::disconnected);
}

TEST(LibreVna, ALibreVnaSwitchesModesAndTheSchemaChanges) {
  Session session;
  attach(session, "SA");
  auto const analyzer_schema = session.device->schema();
  EXPECT_NE(find_parameter(analyzer_schema, "rbw"), nullptr);
  auto const before = session.gui->command_count();
  auto const report = session.write({{"mode", text("network_analyzer")}});
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report.value().schema_changed);
  EXPECT_EQ(result_of(report.value(), "mode")->outcome, Outcome::applied);
  Commands const sent = session.gui->commands_from(before);
  EXPECT_EQ(std::vector<std::string>(sent.begin(), sent.begin() + 3), (Commands{"DEV:MODE VNA", "VNA:ACQ:STOP", "VNA:TRAC:LIST?"}));
  auto const vna_schema = session.device->schema();
  EXPECT_NE(find_parameter(vna_schema, "if_bandwidth"), nullptr);
  EXPECT_EQ(find_parameter(vna_schema, "rbw"), nullptr);
  EXPECT_EQ(vna_schema.streams.front().id, "s_parameters");
  EXPECT_NE(find_value(report.value().changed, "if_bandwidth"), nullptr);
  EXPECT_EQ(report.value().settings_sequence, 2U);
  auto const generator = session.write({{"mode", text("generator")}});
  ASSERT_TRUE(generator.has_value());
  EXPECT_TRUE(generator.value().schema_changed);
  EXPECT_NE(find_parameter(session.device->schema(), "generator.frequency"), nullptr);
  EXPECT_TRUE(session.device->schema().streams.empty());
  auto const same = session.write({{"mode", text("generator")}});
  ASSERT_TRUE(same.has_value());
  EXPECT_FALSE(same.value().schema_changed);
}

TEST(LibreVna, ALibreVnaDrivesTheGeneratorMode) {
  Session session;
  attach(session, "GEN");
  auto const before = session.gui->command_count();
  auto const report = session.write({{"generator.output", true}, {"generator.port", text("port2")}, {"generator.level", -30.0}, {"generator.frequency", 433.92e6}});
  ASSERT_TRUE(report.has_value());
  for (auto const &result : report.value().results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  // frequency, level, port, output: the output last, on the port chosen first
  Commands const sent = session.gui->commands_from(before);
  EXPECT_EQ(std::vector<std::string>(sent.begin(), sent.begin() + 3), (Commands{"GEN:FREQ 433920000", "GEN:LVL -30", "GEN:PORT 2"}));
  EXPECT_EQ(session.gui->gen_port, 2);
  EXPECT_TRUE(std::get<bool>(result_of(report.value(), "generator.output")->value));
  auto const off = session.write({{"generator.output", false}});
  ASSERT_TRUE(off.has_value());
  EXPECT_EQ(session.gui->gen_port, 0);
  auto const again = session.write({{"generator.port", text("port1")}});
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(session.gui->gen_port, 0); // no output, no command: the port is kept for the next switch on
  auto const switched_on = session.write({{"generator.output", true}});
  ASSERT_TRUE(switched_on.has_value());
  EXPECT_EQ(session.gui->gen_port, 1);
  auto const high = session.write({{"generator.level", 3.0}});
  EXPECT_EQ(result_of(high.value(), "generator.level")->outcome, Outcome::coerced);
  EXPECT_EQ(session.gui->gen_level, 0);
}

TEST(LibreVna, ALibreVnaDrivesTheTrackingGeneratorOfTheAnalyzer) {
  Session session;
  attach(session, "SA");
  auto const before = session.gui->command_count();
  auto const report = session.write({{"generator.output", true}, {"generator.offset", 1000.0}, {"generator.port", text("port2")}, {"generator.level", -20.0}});
  ASSERT_TRUE(report.has_value());
  for (auto const &result : report.value().results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  Commands const sent = session.gui->commands_from(before);
  EXPECT_EQ(std::vector<std::string>(sent.begin(), sent.begin() + 4), (Commands{"SA:TRACK:LVL -20", "SA:TRACK:OFF 1000", "SA:TRACK:PORT 2", "SA:TRACK:EN TRUE"}));
  EXPECT_TRUE(session.gui->tracking);
  EXPECT_EQ(session.gui->tracking_port, 2);
  auto const off = session.write({{"generator.output", false}});
  ASSERT_TRUE(off.has_value());
  EXPECT_FALSE(session.gui->tracking);
  EXPECT_EQ(find_parameter(session.device->schema(), "generator.frequency"), nullptr);
}

TEST(LibreVna, ALibreVnaWritesBackTheTracesOfAnSParameterSet) {
  Session session;
  attach(session);
  auto const before = session.gui->command_count();
  auto const forward = session.write({{"s_parameters.select", text("forward")}});
  ASSERT_TRUE(forward.has_value());
  EXPECT_TRUE(forward.value().schema_changed);
  Commands const deleted = session.gui->commands_from(before);
  EXPECT_EQ(std::vector<std::string>(deleted.begin(), deleted.begin() + 2), (Commands{"VNA:TRAC:DEL S12", "VNA:TRAC:DEL S22"}));
  EXPECT_EQ(session.gui->vna_traces.size(), 2U);
  EXPECT_EQ(session.device->schema().streams.front().channels, (std::vector<std::string>{"s11", "s21"}));
  EXPECT_EQ(std::get<std::string>(find_parameter(session.device->schema(), "s_parameters.select") != nullptr ? *find_value(session.read_all().value(), "s_parameters.select") : Value{}), "forward");
  auto const mid = session.gui->command_count();
  auto const full = session.write({{"s_parameters.select", text("full")}});
  ASSERT_TRUE(full.has_value());
  EXPECT_TRUE(full.value().schema_changed);
  Commands const created = session.gui->commands_from(mid);
  EXPECT_EQ(std::vector<std::string>(created.begin(), created.begin() + 4), (Commands{"VNA:TRAC:NEW S12", "VNA:TRAC:PARAM S12 S12", "VNA:TRAC:NEW S22", "VNA:TRAC:PARAM S22 S22"}));
  EXPECT_EQ(session.device->schema().streams.front().channels, (std::vector<std::string>{"s11", "s21", "s12", "s22"}));
  auto const same = session.write({{"s_parameters.select", text("full")}});
  EXPECT_FALSE(same.value().schema_changed);
}

TEST(LibreVna, ContinuousIsACopyThatSendsNothing) {
  Session session;
  attach(session);
  auto const before = session.gui->command_count();
  auto const report = session.write({{"continuous", false}});
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(result_of(report.value(), "continuous")->outcome, Outcome::applied);
  EXPECT_EQ(session.gui->command_count(), before);
  EXPECT_EQ(report.value().settings_sequence, 1U);
  auto const wrong = session.write({{"continuous", text("yes")}});
  EXPECT_EQ(result_of(wrong.value(), "continuous")->outcome, Outcome::rejected);
}

TEST(LibreVna, AReadAsksTheDeviceForWhatItReports) {
  Session session;
  attach(session);
  auto const before = session.gui->command_count();
  std::vector<Id> const ids{"sweeping", "status.pll_unlocked", "mode"};
  auto const values = session.device->read(ids, session.sink);
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ(session.gui->commands_from(before), (Commands{"DEV:MODE?", "VNA:ACQ:RUN?", "DEV:STA:UNLO?"}));
  ASSERT_EQ(values.value().size(), 3U);
  EXPECT_EQ(values.value().front().first, "sweeping");
  std::vector<Id> const unknown{"no.such"};
  EXPECT_EQ(session.device->read(unknown, session.sink).error().code, Code::invalid_argument);
}

TEST(LibreVna, AReadOfEverythingReadsTheSettingsAndTheTraceTableAgain) {
  Session session;
  attach(session);
  auto const before = session.gui->command_count();
  auto const values = session.read_all();
  ASSERT_TRUE(values.has_value());
  Commands const sent = session.gui->commands_from(before);
  EXPECT_EQ(std::ranges::count(sent, std::string{"VNA:TRAC:LIST?"}), 1);
  EXPECT_EQ(std::ranges::count(sent, std::string{"VNA:FREQ:START?"}), 1);
  EXPECT_EQ(std::ranges::count(sent, std::string{"DEV:STA:ADCOVER?"}), 1);
  for (Parameter const &parameter : session.device->schema().parameters) {
    EXPECT_NE(find_value(values.value(), parameter.id), nullptr) << parameter.id;
  }
}

TEST(LibreVna, TheSingleSweepActionArmsAndOtherActionsAreRefused) {
  Session session;
  attach(session);
  EXPECT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  auto const other = session.device->run("calibrate", {}, session.sink);
  ASSERT_FALSE(other.has_value());
  EXPECT_EQ(other.error().code, Code::invalid_argument);
}

} // namespace
