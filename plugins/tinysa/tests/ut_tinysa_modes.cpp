#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "fake.hpp"
#include "tinysa_fixture.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/plugins/tinysa/tinysa_device.hpp"
#include "rfbench/test_support/quiet_host.hpp"

namespace {

using namespace tinysa_test;

// The generator mode answers `sweep` with its own window, 10 MHz to 10 MHz; the analyzer's comes back with its mode.
TEST(TinySa, ATinySaOpenedInItsGeneratorModeTakesTheAnalyzersWindow) {
  for(bool const written : {true, false}) {
    ScriptedSession session{quick, "10000000 10000000 450"};
    ASSERT_NE(session.device, nullptr);
    session.stream->answers["mode low input"] = "mode low input\r\n";
    session.stream->answers["sweep"] = "sweep\r\n100000000 200000000 450\r\n";
    if(written) {
      ASSERT_TRUE(session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress).has_value());
    } else {
      session.stream->answers["scanraw 100000000 200000000 450"] =
          "scanraw 100000000 200000000 450\r\n" + scan_reply().substr(scan_reply().find('{'));
      session.progress.pause_after_frames(1);
      auto const acquired = session.device->acquire(session.progress);
      ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
      auto const reported = session.progress.changes();
      EXPECT_TRUE(std::ranges::any_of(reported | std::views::join, [](auto const &change) { return change.first == "sweep.start"; }));
    }
    auto const read = session.device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, session.progress);
    ASSERT_TRUE(read.has_value()) << read.error().message;
    EXPECT_DOUBLE_EQ(std::get<double>(read->at(0).second), 100e6);
    EXPECT_DOUBLE_EQ(std::get<double>(read->at(1).second), 200e6);
  }
}

// The device resets its RBW and attenuation with a mode change.
TEST(TinySa, ATinySaReadsTheRbwAndAttenuationAgainAfterAModeCommand) {
  for(bool const written : {true, false}) {
    ScriptedSession session;
    ASSERT_NE(session.device, nullptr);
    session.stream->answers["mode low input"] = "mode low input\r\n";
    session.stream->answers["rbw"] = "rbw\r\n850kHz\r\n";
    session.stream->answers["attenuate"] = "attenuate\r\n0\r\n";
    Values changed;
    if(written) {
      auto const report = session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress);
      ASSERT_TRUE(report.has_value()) << report.error().message;
      changed = report->changed;
    } else {
      session.stream->answers[open_window_scan] = scan_reply();
      session.progress.pause_after_frames(1);
      auto const acquired = session.device->acquire(session.progress);
      ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
      auto const changes = session.progress.changes();
      ASSERT_EQ(changes.size(), 1U);
      changed = changes[0];
      auto const frames = session.progress.frames();
      ASSERT_EQ(frames.size(), 1U);
      EXPECT_EQ(std::get<double>(*provenance_value(*frames[0], "rbw")), 850e3);
    }
    auto const *rbw = find_value(changed, "rbw");
    auto const *attenuation = find_value(changed, "attenuation");
    ASSERT_TRUE(rbw != nullptr && attenuation != nullptr) << written;
    EXPECT_DOUBLE_EQ(std::get<double>(*rbw), 850e3);
    EXPECT_DOUBLE_EQ(std::get<double>(*attenuation), 0.0);
  }
}

TEST(TinySa, ATinySaStoppedReportsWhatTheFrontPanelChanged) {
  ScriptedSession session{TinySaOptions{.vbat_every = 100ms}};
  ASSERT_NE(session.device, nullptr);
  auto const stopped = session.device->write({{Id{"continuous"}, Value{false}}}, session.progress);
  ASSERT_TRUE(stopped.has_value()) << stopped.error().message;
  session.stream->answers["vbat"] = "vbat\r\n4100 mV\r\n";
  session.stream->answers["trace"] = "trace\r\n1: dBm -30.000000000 5.000000000 \r\n";
  std::this_thread::sleep_for(150ms);
  auto const acquired = session.device->acquire(session.progress);
  ASSERT_TRUE(acquired.has_value()) << acquired.error().message;
  auto const changes = session.progress.changes();
  ASSERT_EQ(changes.size(), 1U);
  auto const *battery = find_value(changes[0], "battery");
  auto const *level = find_value(changes[0], "ref_level");
  auto const *range = find_value(changes[0], "display.range");
  ASSERT_TRUE(battery != nullptr && level != nullptr && range != nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*battery), 4.1);
  EXPECT_DOUBLE_EQ(std::get<double>(*level), -30.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*range), 50.0);
}

TEST(TinySa, ATinySaPollInTheGeneratorModeReportsTheBatteryAlone) {
  ScriptedSession session{TinySaOptions{.command_timeout = 200ms, .vbat_every = 100ms}};
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low output"] = "mode low output\r\n";
  ASSERT_TRUE(session.device->write({{Id{"mode"}, Value{std::string{"generator"}}}}, session.progress).has_value());
  session.stream->answers["vbat"] = "vbat\r\n4100 mV\r\n";
  session.stream->answers["trace"] = "trace\r\n1: dBm -30.000000000 5.000000000 \r\n";
  std::this_thread::sleep_for(150ms);
  ASSERT_TRUE(session.device->acquire(session.progress).has_value());
  auto const changes = session.progress.changes();
  ASSERT_EQ(changes.size(), 1U);
  ASSERT_EQ(changes[0].size(), 1U);
  EXPECT_EQ(changes[0][0].first, "battery");
}

std::vector<Id> parameter_ids(Device &device) {
  std::vector<Id> ids;
  for(auto const &parameter : device.schema().parameters) {
    ids.push_back(parameter.id);
  }
  return ids;
}

TEST(TinySa, ATinySaSchemaHoldsOnlyWhatItsModeHas) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  auto const analyzer = parameter_ids(*session.device);
  auto const same = session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress);
  ASSERT_TRUE(same.has_value()) << same.error().message;
  EXPECT_FALSE(same->schema_changed) << "the schema of an unknown mode is the analyzer's";
  auto const report = session.device->write({{Id{"mode"}, Value{std::string{"generator"}}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_TRUE(report->schema_changed);
  EXPECT_EQ(parameter_ids(*session.device), (std::vector<Id>{"mode",
                                                             "generator.frequency",
                                                             "generator.level",
                                                             "generator.output",
                                                             "generator.modulation",
                                                             "generator.modulation.frequency",
                                                             "generator.modulation.depth",
                                                             "generator.modulation.deviation",
                                                             "generator.modulation.ctcss",
                                                             "generator.modulation.period",
                                                             "generator.modulation.on_time",
                                                             "generator.modulation.count",
                                                             "generator.sweep.start",
                                                             "generator.sweep.stop",
                                                             "generator.sweep.span",
                                                             "generator.sweep.time",
                                                             "generator.level_change",
                                                             "calibration.output",
                                                             "battery",
                                                             "status"}));
  ASSERT_EQ(session.device->schema().actions.size(), 1U);
  EXPECT_EQ(session.device->schema().actions[0].id, "screen.capture");
  EXPECT_TRUE(session.device->schema().streams.empty());
  auto const ran = session.device->run("single_sweep", {}, session.progress);
  ASSERT_FALSE(ran.has_value());
  EXPECT_EQ(ran.error().code, Code::invalid_argument);
  EXPECT_FALSE(session.device->read({Id{"rbw"}}, session.progress).has_value());
  auto const back = session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_TRUE(back->schema_changed);
  EXPECT_EQ(parameter_ids(*session.device), analyzer);
}

TEST(TinySa, ATinySaTellsOfTheNewSchemaWhateverFollowsTheMode) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["modulation"] = "modulation\r\nusage: modulation off|am|fm|freq|depth|deviation [value]\r\n";
  auto const report = session.device->write({{Id{"mode"}, Value{std::string{"generator"}}}, {Id{"generator.modulation"}, Value{std::string{"am"}}}},
                                            session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.at(1).outcome, Outcome::applied);
  EXPECT_TRUE(report->schema_changed);
}

TEST(TinySa, ATinySaWindowFollowsTheModeWrittenBeforeIt) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["sweep start 90000000"] = "sweep start 90000000\r\n";
  session.stream->answers["sweep stop 108000000"] = "sweep stop 108000000\r\n";
  session.set("mode", Value{std::string{"generator"}});
  EXPECT_EQ(session.set("sweep.start", Value{90e6}).message, "unknown parameter");
  EXPECT_EQ(session.sent("sweep start 90000000"), 0U);
  auto const report = session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}, {Id{"sweep.start"}, Value{90e6}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.at(1).outcome, Outcome::applied);
  EXPECT_EQ(session.sent("sweep start 90000000"), 1U);
}

// Opened in the generator mode, the device tells that mode's one frequency.
TEST(TinySa, ATinySaPlansTheWindowOnceTheAnalyzersIsKnown) {
  ScriptedSession session{quick, "10000000 10000000 450"};
  ASSERT_NE(session.device, nullptr);
  auto &answers = session.stream->answers;
  answers["mode low input"] = "mode low input\r\n";
  answers["sweep"] = "sweep\r\n0 900000000 450\r\n";
  for(char const *const command : {"sweep start 50000000", "sweep stop 900000000", "sweep stop 50000000"}) {
    answers[command] = std::string{command} + "\r\n";
  }
  auto const report = session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}, {Id{"sweep.start"}, Value{50e6}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(std::ranges::count(session.stream->writes, std::string{"sweep stop 50000000\r"}), 0);
  EXPECT_EQ(std::ranges::count(session.stream->writes, std::string{"sweep stop 900000000\r"}), 1);
}

TEST(TinySa, ATinySaAsksForTheWindowAgainWhenTheFirstQueryFailed) {
  ScriptedSession session{quick, "10000000 10000000 450"};
  ASSERT_NE(session.device, nullptr);
  auto &answers = session.stream->answers;
  answers["mode low input"] = "mode low input\r\n";
  answers.erase("sweep");
  EXPECT_FALSE(session.device->acquire(session.progress).has_value());
  answers["sweep"] = "sweep\r\n0 900000000 450\r\n";
  session.progress.pause_after_checks(20);
  EXPECT_TRUE(session.device->acquire(session.progress).has_value());
  EXPECT_EQ(std::ranges::count(session.stream->writes, std::string{"scanraw 0 900000000 450\r"}), 1);
}

// The device has one sweep time.
TEST(TinySa, ATinySaReadOfTheGeneratorSweepTimeAsksTheDevice) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.set("mode", Value{std::string{"generator"}});
  session.stream->answers["sweeptime"] = "sweeptime\r\n3s\r\n";
  EXPECT_EQ(std::get<double>(session.value("generator.sweep.time")), 3.0);
}

TEST(TinySa, ATinySaModeWriteThatResetsAKnownSettingMovesTheSettingsSequence) {
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::make_unique<rfbench::tinysa_fake::FakeTinySa>(), host, progress, quick);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  auto const sequence = [&](Values const &changes) {
    auto const report = (*device)->write(changes, progress);
    EXPECT_TRUE(report.has_value()) << report.error().message;
    return report.has_value() ? report->settings_sequence : 0;
  };
  sequence({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  auto const before = sequence({{Id{"rbw.auto"}, Value{true}}});
  // `mode low input` again: the device picks the RBW's state anew
  EXPECT_GT(sequence({{Id{"mode"}, Value{std::string{"analyzer"}}}}), before);
}

} // namespace
