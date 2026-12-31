#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "fake.hpp"
#include "tinysa_fixture.hpp"

#include "rfbench/plugins/tinysa/tinysa_device.hpp"
#include "rfbench/test_support/quiet_host.hpp"

namespace {

using namespace tinysa_test;

TEST(TinySa, ATinySaSwitchOnWhoseReplyIsLostSwitchesTheOutputOffAgain) {
  auto stream = std::make_unique<ScriptedStream>();
  stream->answers = open_answers();
  stream->answers.insert({{"mode low output", "mode low output\r\n"}, {"output off", "output off\r\n"}}); // no answer to output on
  ScriptedStream *const spy = stream.get();
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::move(stream), host, progress, quick);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  ASSERT_TRUE((*device)->write({{Id{"mode"}, Value{std::string{"generator"}}}}, progress).has_value());
  auto const report = (*device)->write({{Id{"generator.output"}, Value{true}}}, progress);
  ASSERT_FALSE(report.has_value());
  EXPECT_EQ(report.error().code, Code::timeout);
  ASSERT_FALSE(spy->writes.empty());
  EXPECT_EQ(spy->writes.back(), "output off\r");
}

TEST(TinySa, ATinySaLostSwitchOnWhoseOffFailsReadsOn) {
  auto stream = std::make_unique<ScriptedStream>();
  stream->answers = open_answers();
  stream->answers.insert({{"mode low output", "mode low output\r\n"}}); // no answer to output on, none to output off
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::move(stream), host, progress, quick);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  ASSERT_TRUE((*device)->write({{Id{"mode"}, Value{std::string{"generator"}}}}, progress).has_value());
  ASSERT_FALSE((*device)->write({{Id{"generator.output"}, Value{true}}}, progress).has_value());
  auto const read = (*device)->read({Id{"generator.output"}}, progress);
  ASSERT_TRUE(read.has_value());
  ASSERT_EQ(read->size(), 1U);
  EXPECT_TRUE(std::get<bool>(read->front().second));
}

// The reply to `output on` that comes after its time limit is the next thing read.
TEST(TinySa, ATinySaLateReplyToSwitchOnDoesNotConfirmTheSwitchOff) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low output"] = "mode low output\r\n";
  session.stream->answers["output off"] = "output on\r\n"; // the late reply, and none to the off itself
  ASSERT_TRUE(session.device->write({{Id{"mode"}, Value{std::string{"generator"}}}}, session.progress).has_value());
  ASSERT_FALSE(session.device->write({{Id{"generator.output"}, Value{true}}}, session.progress).has_value());
  auto const read = session.device->read({Id{"generator.output"}}, session.progress);
  ASSERT_TRUE(read.has_value()) << read.error().message;
  EXPECT_TRUE(std::get<bool>(read->front().second));
}

// An earlier command's reply that comes first is skipped, so no value shifts to the next read.
TEST(TinySa, ATinySaSkipsTheLateReplyOfAnEarlierCommand) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["rbw"] = "attenuate\r\n5\r\nch> {}rbw\r\n30kHz\r\n";
  session.stream->answers["attenuate"] = "attenuate\r\n10\r\n";
  auto const values = session.device->read({Id{"rbw"}, Id{"attenuation"}}, session.progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), 30e3);
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(1).second), 10.0);
}

TEST(TinySa, ATinySaGeneratorModeWrites) {
  auto stream = std::make_unique<ScriptedStream>();
  stream->answers = open_answers();
  stream->answers.insert({{"mode low output", "mode low output\r\n"},
                          {"freq 433000000", "freq 433000000\r\n"},
                          {"level -20", "level -20\r\n"},
                          {"level -19", "level -19\r\n"}, // the coerced limit of the write below
                          {"output on", "output on\r\n"},
                          {"output off", "output off\r\n"}});
  ScriptedStream *const spy = stream.get();
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::move(stream), host, progress);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  auto report = (*device)->write({{Id{"generator.frequency"}, Value{433e6}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(result_for(*report, "generator.frequency")->outcome, Outcome::rejected);
  report = (*device)->write({{Id{"mode"}, Value{std::string{"generator"}}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(result_for(*report, "mode")->outcome, Outcome::applied);
  EXPECT_TRUE(report->schema_changed);
  EXPECT_EQ(std::ranges::count(spy->writes, std::string{"mode low output\r"}), 1);
  EXPECT_FALSE((*device)->run("single_sweep", {}, progress).has_value());
  report = (*device)->write({{Id{"generator.frequency"}, Value{433e6}}, {Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}},
                            progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(result_for(*report, "generator.frequency")->outcome, Outcome::applied);
  EXPECT_EQ(result_for(*report, "generator.level")->outcome, Outcome::applied);
  EXPECT_EQ(result_for(*report, "generator.output")->outcome, Outcome::applied);
  auto const &writes = spy->writes;
  EXPECT_NE(std::ranges::find(writes, std::string{"freq 433000000\r"}), writes.end());
  EXPECT_NE(std::ranges::find(writes, std::string{"level -20\r"}), writes.end());
  EXPECT_NE(std::ranges::find(writes, std::string{"output on\r"}), writes.end());
  report = (*device)->write({{Id{"generator.level"}, Value{0.0}}}, progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(result_for(*report, "generator.level")->outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result_for(*report, "generator.level")->value), -19.0);
  // No mode command, no scan, no frame.
  auto const sent_before = spy->writes.size();
  auto const acquired = (*device)->acquire(progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  EXPECT_TRUE(progress.frames().empty());
  EXPECT_TRUE(std::all_of(spy->writes.begin() + static_cast<std::ptrdiff_t>(sent_before), spy->writes.end(), [](std::string const &write) {
    return write == "vbat\r";
  })) << "the acquisition sent a command that changes the device";
}

TEST(TinySa, ATinySaGeneratorSettingsSendTheirCommands) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  EXPECT_EQ(session.set("generator.modulation", Value{std::string{"am"}}).outcome, Outcome::rejected);
  EXPECT_EQ(session.sent("modulation am"), 0U) << "a generator setting was sent in the analyzer mode";
  session.set("mode", Value{std::string{"generator"}});
  EXPECT_EQ(session.value("generator.modulation").index(), 0U) << "unknown until written";

  EXPECT_EQ(session.set("generator.modulation", Value{std::string{"am"}}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.modulation", Value{std::string{"nfm"}}).outcome, Outcome::rejected) << "the Ultra has no NFM";
  EXPECT_EQ(session.set("generator.modulation.frequency", Value{1000.0}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.modulation.depth", Value{80.0}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.modulation.deviation", Value{3000.0}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.level_change", Value{-10.0}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.sweep.time", Value{2.0}).outcome, Outcome::coerced) << "the device still prints 192 ms";
  for(auto const *command :
      {"modulation am", "modulation freq 1000", "modulation depth 80", "modulation deviation 3000", "levelchange -10", "sweeptime 2"}) {
    EXPECT_EQ(session.sent(command), 1U) << command;
  }

  session.stream->answers["sweep"] = "sweep\r\n100000000 200000000 450\r\n";
  EXPECT_EQ(session.set("generator.sweep.start", Value{100e6}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.sweep.stop", Value{200e6}).outcome, Outcome::applied);
  EXPECT_EQ(std::get<double>(session.value("generator.sweep.span")), 100e6);
  session.stream->answers["sweep"] = "sweep\r\n150000000 150000000 450\r\n";
  EXPECT_EQ(session.set("generator.sweep.span", Value{0.0}).outcome, Outcome::applied);
  EXPECT_EQ(std::get<double>(session.value("generator.sweep.stop")), 150e6) << "the window as the device reports it";
  session.set("generator.frequency", Value{433e6});
  EXPECT_EQ(session.value("generator.sweep.start").index(), 0U) << "one frequency ends the sweep";

  // A mode change resets the device's generator settings; the copies go with them.
  session.set("mode", Value{std::string{"analyzer"}});
  EXPECT_EQ(std::get<double>(session.value("sweep.start")), 88e6) << "the analyzer's window moved";
  session.set("mode", Value{std::string{"generator"}});
  EXPECT_EQ(session.value("generator.modulation").index(), 0U);
  EXPECT_EQ(session.value("generator.level_change").index(), 0U);
}

TEST(TinySa, ATinySaCalibrationOutputIsUnknownUntilWritten) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  EXPECT_EQ(session.value("calibration.output").index(), 0U);
  EXPECT_EQ(session.set("calibration.output", Value{std::string{"5"}}).outcome, Outcome::rejected);
  EXPECT_EQ(session.set("calibration.output", Value{std::string{"30"}}).outcome, Outcome::applied);
  EXPECT_EQ(session.sent("caloutput 30"), 1U);
  EXPECT_EQ(std::get<std::string>(session.value("calibration.output")), "30");
  // An off that is not confirmed keeps reading on.
  session.stream->answers.erase("caloutput off");
  EXPECT_FALSE(session.device->write({{Id{"calibration.output"}, Value{std::string{"off"}}}}, session.progress).has_value());
  EXPECT_EQ(std::get<std::string>(session.value("calibration.output")), "30");
}

TEST(TinySa, ATinySaLostCalibrationSwitchOnSendsOff) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers.erase("caloutput 10");
  EXPECT_FALSE(session.device->write({{Id{"calibration.output"}, Value{std::string{"10"}}}}, session.progress).has_value());
  EXPECT_EQ(session.stream->writes.back(), "caloutput off\r");
  EXPECT_EQ(std::get<std::string>(session.value("calibration.output")), "off");
  session.stream->answers.erase("caloutput off");
  EXPECT_FALSE(session.device->write({{Id{"calibration.output"}, Value{std::string{"10"}}}}, session.progress).has_value());
  EXPECT_EQ(std::get<std::string>(session.value("calibration.output")), "10");
}

TEST(TinySa, ATinySaSettingsAndTheModeSwitchNoOutputOn) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  ASSERT_TRUE(session.device->read({}, session.progress).has_value());
  session.set("mode", Value{std::string{"generator"}});
  session.stream->answers["sweep"] = "sweep\r\n100000000 200000000 450\r\n";
  for(auto const &[id, value] : Values{{Id{"generator.frequency"}, Value{433e6}},
                                       {Id{"generator.modulation"}, Value{std::string{"am"}}},
                                       {Id{"generator.modulation.frequency"}, Value{1000.0}},
                                       {Id{"generator.modulation.depth"}, Value{80.0}},
                                       {Id{"generator.modulation.deviation"}, Value{3000.0}},
                                       {Id{"generator.level_change"}, Value{-10.0}},
                                       {Id{"generator.sweep.start"}, Value{100e6}},
                                       {Id{"generator.sweep.time"}, Value{2.0}}}) {
    EXPECT_NE(session.set(id.c_str(), value).outcome, Outcome::rejected) << id;
  }
  ASSERT_TRUE(session.device->read({}, session.progress).has_value());
  session.set("mode", Value{std::string{"analyzer"}});
  session.set("continuous", Value{false});
  ASSERT_TRUE(session.device->acquire(session.progress).has_value());
  auto const writes = session.stream->writes; // the device owns the stream and takes it with it
  session.device.reset();
  for(auto const &write : writes) {
    EXPECT_NE(write, "output on\r");
    EXPECT_TRUE(!write.starts_with("caloutput") || write == "caloutput off\r") << write;
  }
}

// The range the device prints in the generator mode, not the model table's.
TEST(TinySa, ATinySaTakesTheGeneratorLevelRangeFromTheDevice) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["level"] = "level\r\nusage: level -76..-6\r\n";
  session.stream->answers["level -6"] = "level -6\r\n";
  session.set("mode", Value{std::string{"generator"}});
  auto const schema = session.device->schema();
  auto const level = std::ranges::find(schema.parameters, Id{"generator.level"}, &Parameter::id);
  ASSERT_NE(level, schema.parameters.end());
  EXPECT_DOUBLE_EQ(level->ranges.at(0).min, -76.0);
  EXPECT_DOUBLE_EQ(level->ranges.at(0).max, -6.0);
  auto const result = session.set("generator.level", Value{3.0});
  EXPECT_EQ(result.outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(result.value), -6.0);
}

TEST(TinySa, ATinySaGeneratesWithEverySetting) {
  auto const session = open_session("ATinySaGeneratesWithEverySetting");
  ASSERT_TRUE(session->ok());
  Device &device = session->device();
  Progress &progress = session->progress();
  ASSERT_TRUE(device.read(std::vector<Id>{"sweep.start", "sweep.stop"}, progress).has_value());
  ASSERT_TRUE(device.write({{Id{"mode"}, Value{std::string{"generator"}}}}, progress).has_value());
  auto const off = device.read({Id{"generator.output"}}, progress);
  ASSERT_TRUE(off.has_value()) << off.error().message;
  EXPECT_FALSE(std::get<bool>(off->at(0).second));
  ASSERT_TRUE(device.write({{Id{"generator.frequency"}, Value{433.92e6}}}, progress).has_value());
  ASSERT_TRUE(device.write({{Id{"generator.level"}, Value{-30.0}}}, progress).has_value());
  auto const switched_on = device.write({{Id{"generator.output"}, Value{true}}}, progress);
  ASSERT_TRUE(switched_on.has_value()) << switched_on.error().message;
  EXPECT_EQ(switched_on->results.at(0).outcome, Outcome::applied);
}

TEST(TinySa, ATinySaBurstSettingsSendTheirCommandsOnlyUnderBurst) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  for(auto const *command : {"modulation burst", "modulation period 0.002", "modulation ontime 0.0005", "modulation ontime 0.000999",
                             "modulation period 0.001", "modulation count 3", "modulation trigger"}) {
    session.stream->answers[command] = std::string{command} + "\r\n";
  }
  session.set("mode", Value{std::string{"generator"}});
  auto const has_trigger = [&] { return std::ranges::contains(session.device->schema().actions, Id{"generator.burst_trigger"}, &Action::id); };
  EXPECT_FALSE(has_trigger()) << "a trigger without burst";
  EXPECT_FALSE(session.device->run("generator.burst_trigger", {}, session.progress).has_value());

  EXPECT_EQ(session.set("generator.modulation", Value{std::string{"burst"}}).outcome, Outcome::applied);
  EXPECT_TRUE(has_trigger());
  EXPECT_EQ(session.set("generator.modulation.period", Value{2e-3}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.modulation.on_time", Value{5e-4}).outcome, Outcome::applied);
  EXPECT_EQ(session.set("generator.modulation.count", Value{std::int64_t{3}}).outcome, Outcome::applied);
  // the on time ends a microsecond inside the period, whichever of the two is written
  EXPECT_EQ(session.set("generator.modulation.period", Value{1e-3}).outcome, Outcome::applied);
  auto const clamped = session.set("generator.modulation.on_time", Value{5e-3});
  EXPECT_EQ(clamped.outcome, Outcome::coerced);
  EXPECT_NEAR(std::get<double>(clamped.value), 999e-6, 1e-12);
  EXPECT_TRUE(session.device->run("generator.burst_trigger", {}, session.progress).has_value());
  for(auto const *command : {"modulation burst", "modulation period 0.002", "modulation ontime 0.0005", "modulation count 3",
                             "modulation ontime 0.000999", "modulation trigger"}) {
    EXPECT_EQ(session.sent(command), 1U) << command;
  }
}

TEST(TinySa, ATinySaFirmwareWithoutBurstOffersNone) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["modulation"] = "modulation\r\nusage: modulation off|am|fm|freq|depth|deviation\r\n";
  session.set("mode", Value{std::string{"generator"}});
  Schema const schema = session.device->schema();
  EXPECT_FALSE(std::ranges::contains(schema.parameters, Id{"generator.modulation.period"}, &Parameter::id));
  EXPECT_FALSE(std::ranges::contains(schema.parameters, Id{"generator.modulation.ctcss"}, &Parameter::id));
  EXPECT_EQ(session.sent("modulation ctcss"), 0U);
  EXPECT_EQ(session.set("generator.modulation", Value{std::string{"burst"}}).outcome, Outcome::rejected);
}

TEST(TinySa, ATinySaCtcssToneIsReadBack) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["modulation ctcss on"] = "modulation ctcss on\r\n";
  session.set("mode", Value{std::string{"generator"}});
  EXPECT_FALSE(std::get<bool>(session.value("generator.modulation.ctcss")));
  session.stream->answers["modulation ctcss"] = "modulation ctcss\r\non\r\n";
  auto const result = session.set("generator.modulation.ctcss", Value{true});
  EXPECT_EQ(result.outcome, Outcome::applied);
  EXPECT_TRUE(std::get<bool>(result.value));
  EXPECT_EQ(session.sent("modulation ctcss on"), 1U);
}

TEST(TinySa, ATinySaGeneratorOutputEndsWithItsMode) {
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto stream = std::make_unique<rfbench::tinysa_fake::FakeTinySa>();
  auto *const fake = stream.get();
  auto device = open_tinysa(std::move(stream), host, progress, quick);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  auto const write = [&](char const *id, Value value) { ASSERT_TRUE((*device)->write({{Id{id}, std::move(value)}}, progress).has_value()); };
  write("mode", std::string{"generator"});
  write("generator.output", true);
  write("mode", std::string{"analyzer"});
  write("mode", std::string{"generator"});
  EXPECT_FALSE(fake->emitting());
  auto const read = (*device)->read(std::vector<Id>{"generator.output"}, progress);
  ASSERT_TRUE(read.has_value());
  EXPECT_FALSE(std::get<bool>(read->at(0).second));
}

TEST(TinySa, ATinySaSwitchOnAfterAModeTripWhoseReplyIsLostSendsOff) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.set("mode", Value{std::string{"generator"}});
  session.stream->answers["output on"] = "output on\r\n";
  session.set("generator.output", Value{true});
  session.set("mode", Value{std::string{"analyzer"}});
  session.set("mode", Value{std::string{"generator"}});
  session.stream->answers.erase("output on");
  EXPECT_FALSE(session.device->write({{Id{"generator.output"}, Value{true}}}, session.progress).has_value());
  EXPECT_EQ(session.stream->writes.back(), "output off\r");
}

// The fake starts as a device that was left a generator: no mode is read, so the write sends it first.
TEST(TinySa, ATinySaLeftInTheGeneratorModeGetsItsModeBeforeTheFirstSetting) {
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  for(Values const &changes : {Values{{Id{"preamp"}, true}}, Values{{Id{"sweep.stop"}, 100e6}}}) {
    auto const log = std::make_shared<std::vector<std::string>>();
    auto stream = std::make_unique<rfbench::tinysa_fake::FakeTinySa>(log);
    ASSERT_TRUE(stream->write("mode low output\r").has_value());
    stream->discard_input();
    auto device = open_tinysa(std::move(stream), host, progress, quick);
    ASSERT_TRUE(device.has_value()) << device.error().message;
    log->clear();
    ASSERT_TRUE((*device)->write(changes, progress).has_value());
    ASSERT_FALSE(log->empty());
    EXPECT_EQ(log->front(), "mode low input") << changes[0].first;
    auto const start = (*device)->read(std::vector<Id>{"sweep.start"}, progress);
    ASSERT_TRUE(start.has_value());
    EXPECT_DOUBLE_EQ(std::get<double>(start->at(0).second), 0.0) << "the analyzer's window, not the generator's 10 MHz";
  }
}

// The device may have taken it: the next scan sends its mode again.
TEST(TinySa, ATinySaLostReplyToTheGeneratorModeSendsTheAnalyzerModeAgain) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  ASSERT_TRUE(session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress).has_value());
  EXPECT_FALSE(session.device->write({{Id{"mode"}, Value{std::string{"generator"}}}}, session.progress).has_value());
  auto const before = std::ranges::count(session.stream->writes, std::string{"mode low input\r"});
  session.progress.close_after_checks(20);
  auto const acquired = session.device->acquire(session.progress); // no answer to the scan
  EXPECT_FALSE(acquired.has_value());
  EXPECT_EQ(std::ranges::count(session.stream->writes, std::string{"mode low input\r"}), before + 1);
}

} // namespace
