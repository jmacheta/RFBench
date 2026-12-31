#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "fake.hpp"
#include "tinysa_fixture.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/plugins/tinysa/tinysa_device.hpp"
#include "rfbench/test_support/quiet_host.hpp"

namespace {

using namespace tinysa_test;

// The firmware answers arguments it does not take with its usage line.
TEST(TinySa, ATinySaUsageReplyRejectsTheSetting) {
  GeneratorSession session;
  ASSERT_NE(session.device, nullptr);
  session.set("mode", Value{std::string{"generator"}});
  session.stream->answers["modulation fm"] = "modulation fm\r\nusage: modulation off|am\r\n";
  EXPECT_EQ(session.set("generator.modulation", Value{std::string{"fm"}}).outcome, Outcome::rejected);
  EXPECT_EQ(session.value("generator.modulation").index(), 0U);
}

TEST(TinySa, ATinySaWritesAndReadsBackTheMatrix) {
  auto matrix = open_matrix();
  ASSERT_TRUE(matrix.report.has_value());
  struct Expected {
    char const *id;
    Value value;
    bool may_coerce = false;
  };
  // sweep.center derives from start and stop; rbw and attenuation are the device's answers
  for(auto const &[id, value, may_coerce] :
      {Expected{.id = "sweep.start", .value = Value{88e6}}, Expected{.id = "sweep.stop", .value = Value{108e6}},
       Expected{.id = "sweep.center", .value = Value{98e6}}, Expected{.id = "sweep.span", .value = Value{20e6}},
       Expected{.id = "sweep.points", .value = Value{std::int64_t{450}}}, Expected{.id = "rbw", .value = Value{10e3}, .may_coerce = true},
       Expected{.id = "rbw.auto", .value = Value{false}}, Expected{.id = "attenuation", .value = Value{0.0}, .may_coerce = true},
       Expected{.id = "attenuation.auto", .value = Value{false}}, Expected{.id = "preamp", .value = Value{false}},
       Expected{.id = "spur_removal", .value = Value{std::string{"auto"}}}, Expected{.id = "continuous", .value = Value{true}}}) {
    SCOPED_TRACE(id);
    auto const *result = result_for(*matrix.report, id);
    ASSERT_TRUE(result != nullptr);
    if(may_coerce) {
      EXPECT_NE(result->outcome, Outcome::rejected);
    } else {
      EXPECT_EQ(result->outcome, Outcome::applied);
    }
    EXPECT_EQ(result->value, value);
  }
  auto const *sweep_time = result_for(*matrix.report, "sweep_time");
  ASSERT_TRUE(sweep_time != nullptr);
  EXPECT_NE(sweep_time->outcome, Outcome::rejected);
  EXPECT_GT(std::get<double>(sweep_time->value), 0.0); // the device raises 0.5 s to its minimum for the span
}

TEST(TinySa, ATinySaCoercesAWindowWithStartAboveStop) {
  auto session = open_session("ATinySaCoercesAWindowWithStartAboveStop");
  ASSERT_TRUE(session->ok());
  auto const before = session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}}, session->progress());
  ASSERT_TRUE(before.has_value()) << before.error().message;
  auto const start0 = std::get<double>(before->at(0).second);
  auto const stop0 = std::get<double>(before->at(1).second);

  auto const above = session->device().write({{Id{"sweep.start"}, Value{stop0 + 10e6}}}, session->progress());
  ASSERT_TRUE(above.has_value()) << above.error().message;
  ASSERT_EQ(above->results.size(), 1U);
  EXPECT_EQ(above->results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(above->results[0].value), stop0 + 10e6);
  auto const collapsed = session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}}, session->progress());
  ASSERT_TRUE(collapsed.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(collapsed->at(0).second), stop0 + 10e6);
  EXPECT_DOUBLE_EQ(std::get<double>(collapsed->at(1).second), stop0 + 10e6); // the span is 0, the device's smallest

  auto const below = session->device().write({{Id{"sweep.stop"}, Value{start0}}}, session->progress());
  ASSERT_TRUE(below.has_value()) << below.error().message;
  EXPECT_EQ(below->results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(below->results[0].value), start0);
  auto const low = session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}}, session->progress());
  ASSERT_TRUE(low.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(low->at(0).second), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(low->at(1).second), start0);

  // as the session found it
  auto const restore = session->device().write({{Id{"sweep.start"}, Value{start0}}, {Id{"sweep.stop"}, Value{stop0}}}, session->progress());
  ASSERT_TRUE(restore.has_value()) << restore.error().message;
  for(auto const &result : restore->results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id;
  }
  auto const back = session->device().read({Id{"sweep.start"}, Id{"sweep.stop"}}, session->progress());
  ASSERT_TRUE(back.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(0).second), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(back->at(1).second), stop0);
}

TEST(TinySa, ATinySaCoercesAPointCountOutsideItsRange) {
  auto session = open_session("ATinySaSweepsTheFmBand");
  ASSERT_TRUE(session->ok());
  auto const report = session->device().write({{Id{"sweep.points"}, Value{std::int64_t{1000}}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  ASSERT_EQ(report->results.size(), 1U);
  EXPECT_EQ(report->results[0].outcome, Outcome::coerced);
  ASSERT_TRUE(std::get_if<std::int64_t>(&report->results[0].value) != nullptr);
  EXPECT_EQ(std::get<std::int64_t>(report->results[0].value), 450); // the model's maximum
  auto const points_back = session->device().read({Id{"sweep.points"}}, session->progress());
  ASSERT_TRUE(points_back.has_value());
  EXPECT_EQ(std::get<std::int64_t>(points_back->at(0).second), 450);
}

// The device rounds the scale up to its ladder: 80 dB reads back 100.
TEST(TinySa, ATinySaWritesAndReadsBackTheDisplayValues) {
  auto session = open_session("ATinySaWritesAndReadsBackTheDisplayValues");
  ASSERT_TRUE(session->ok());
  auto const before = session->device().read({Id{"ref_level"}, Id{"display.range"}}, session->progress());
  ASSERT_TRUE(before.has_value()) << before.error().message;
  auto const ref0 = std::get<double>(before->at(0).second);
  auto const range0 = std::get<double>(before->at(1).second);

  auto const report = session->device().write({{Id{"ref_level"}, Value{-30.0}}, {Id{"display.range"}, Value{80.0}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  auto const *ref = result_for(*report, "ref_level");
  auto const *range = result_for(*report, "display.range");
  ASSERT_TRUE(ref != nullptr && range != nullptr);
  EXPECT_EQ(ref->outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(ref->value), -30);
  EXPECT_EQ(range->outcome, Outcome::coerced); // 8 rounds up to 10
  EXPECT_DOUBLE_EQ(std::get<double>(range->value), 100);

  // as the session found them
  auto const restore = session->device().write({{Id{"ref_level"}, Value{ref0}}, {Id{"display.range"}, Value{range0}}}, session->progress());
  ASSERT_TRUE(restore.has_value()) << restore.error().message;
  auto const *ref_back = result_for(*restore, "ref_level");
  auto const *range_back = result_for(*restore, "display.range");
  ASSERT_TRUE(ref_back != nullptr && range_back != nullptr);
  EXPECT_EQ(ref_back->outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(ref_back->value), ref0);
  EXPECT_EQ(range_back->outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(range_back->value), range0);
  auto const values = session->device().read({Id{"ref_level"}, Id{"display.range"}}, session->progress());
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), ref0);
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(1).second), range0);
}

// The device recomputes the auto RBW from the span, and the sweep time from the span and RBW.
TEST(TinySa, ATinySaWindowWriteInRbwAutoReportsTheRecomputedRbwAndSweepTime) {
  auto session = open_session("ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime");
  ASSERT_TRUE(session->ok());
  auto const wide = session->device().write(
      {{Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw.auto"}, Value{true}}, {Id{"sweep_time"}, Value{0.003}}},
      session->progress());
  ASSERT_TRUE(wide.has_value()) << wide.error().message;
  // The auto RBW moves to 1 kHz and the sweep time to what 1 kHz needs.
  auto const narrow = session->device().write({{Id{"sweep.start"}, Value{98e6}}, {Id{"sweep.stop"}, Value{98.1e6}}}, session->progress());
  ASSERT_TRUE(narrow.has_value()) << narrow.error().message;
  auto const *rbw = find_value(narrow->changed, "rbw");
  ASSERT_TRUE(rbw != nullptr) << "the window write did not report the RBW the device recomputed";
  EXPECT_DOUBLE_EQ(std::get<double>(*rbw), 1000.0);
  auto const *sweep_time = find_value(narrow->changed, "sweep_time");
  ASSERT_TRUE(sweep_time != nullptr) << "the window write did not report the sweep time the device recomputed";
  EXPECT_DOUBLE_EQ(std::get<double>(*sweep_time), 1.857); // the recorded value at RBW 1 kHz over the 100 kHz span
}

// The device sets the sweep time from the span and the new RBW.
TEST(TinySa, ATinySaRbwWriteReportsTheRecomputedSweepTime) {
  auto session = open_session("ATinySaWindowAndRbwWritesReportTheRecomputedRbwAndSweepTime");
  ASSERT_TRUE(session->ok());
  auto const wide = session->device().write(
      {{Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw.auto"}, Value{true}}, {Id{"sweep_time"}, Value{0.003}}},
      session->progress());
  ASSERT_TRUE(wide.has_value()) << wide.error().message;
  auto const narrow = session->device().write({{Id{"sweep.start"}, Value{98e6}}, {Id{"sweep.stop"}, Value{98.1e6}}}, session->progress());
  ASSERT_TRUE(narrow.has_value()) << narrow.error().message;
  // The sweep time falls below half a second.
  auto const report = session->device().write({{Id{"rbw"}, Value{100e3}}}, session->progress());
  ASSERT_TRUE(report.has_value()) << report.error().message;
  auto const *sweep_time = find_value(report->changed, "sweep_time");
  ASSERT_TRUE(sweep_time != nullptr) << "the RBW write did not report the sweep time the device recomputed";
  EXPECT_LT(std::get<double>(*sweep_time), 0.5);
}

TEST(TinySa, ATinySaRejectsTheControlWritesWithoutSendingAnything) {
  auto stream = std::make_unique<ScriptedStream>();
  stream->answers = open_answers();
  ScriptedStream const *const spy = stream.get();
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::move(stream), host, progress);
  ASSERT_TRUE(device.has_value()) << (device.has_value() ? "" : device.error().message);
  auto const open_writes = spy->writes.size();
  struct Case {
    Id id;
    Value value;
    char const *message;
  };
  std::vector<Case> const cases = {{Id{"ext_gain"}, Value{std::string{"x"}}, "a finite number is required"},
                                   {Id{"ext_gain"}, Value{std::nan("")}, "a finite number is required"},
                                   {Id{"lna2"}, Value{std::string{"8"}}, "not one of the choices"},
                                   {Id{"agc"}, Value{true}, "not one of the choices"},
                                   {Id{"avoid"}, Value{std::string{"maybe"}}, "not one of the choices"},
                                   {Id{"ultra"}, Value{std::string{"start"}}, "not one of the choices"},
                                   {Id{"trace[1].mode"}, Value{std::string{"bogus"}}, "not one of the choices"},
                                   {Id{"trigger.mode"}, Value{std::string{"bogus"}}, "not one of the choices"},
                                   {Id{"trigger.level"}, Value{std::nan("")}, "a finite number is required"}};
  for(auto const &item : cases) {
    auto report = (*device)->write({{item.id, item.value}}, progress);
    ASSERT_TRUE(report.has_value()) << report.error().message;
    auto const *result = result_for(*report, item.id);
    EXPECT_EQ(result->outcome, Outcome::rejected) << item.id;
    EXPECT_EQ(result->message, item.message) << item.id;
  }
  EXPECT_EQ(spy->writes.size(), open_writes) << "a rejected entry sends nothing";
}

TEST(TinySa, ATinySaTheControlParametersCarryTheirTags) {
  auto session = open_session("ATinySaOpens");
  ASSERT_TRUE(session->ok());
  auto const tag_of = [&](std::string_view id) -> std::string {
    for(auto const &parameter : session->device().schema().parameters) {
      if(parameter.id == id) {
        return parameter.tag;
      }
    }
    return "<no such parameter>";
  };
  EXPECT_EQ(tag_of("trigger.mode"), "spectrum.trigger");
  EXPECT_EQ(tag_of("trigger.level"), "spectrum.trigger");
  EXPECT_EQ(tag_of("trace[1].mode"), ""); // the scanned levels do not carry the mode
  EXPECT_EQ(tag_of("ext_gain"), "");
  EXPECT_EQ(tag_of("lna2"), "");
  EXPECT_EQ(tag_of("agc"), "");
  EXPECT_EQ(tag_of("avoid"), "");
  EXPECT_EQ(tag_of("ultra"), "");
}

// As the hardware test writes them: every setting twice but trigger.level.
struct ControlWrite {
  Id id;
  Value value;
};
// NOLINTNEXTLINE(cert-err58-cpp): a throw at the start of the test program ends it, which reports it
std::array<ControlWrite, 15> const control_writes = {{
    {.id = Id{"ext_gain"}, .value = Value{5.0}},
    {.id = Id{"ext_gain"}, .value = Value{150.0}},
    {.id = Id{"lna2"}, .value = Value{"3"}},
    {.id = Id{"lna2"}, .value = Value{"auto"}},
    {.id = Id{"agc"}, .value = Value{"2"}},
    {.id = Id{"agc"}, .value = Value{"auto"}},
    {.id = Id{"avoid"}, .value = Value{"on"}},
    {.id = Id{"avoid"}, .value = Value{"auto"}},
    {.id = Id{"ultra"}, .value = Value{"on"}},
    {.id = Id{"ultra"}, .value = Value{"off"}},
    {.id = Id{"trace[1].mode"}, .value = Value{"maxh"}},
    {.id = Id{"trace[1].mode"}, .value = Value{"off"}},
    {.id = Id{"trigger.level"}, .value = Value{-30.0}},
    {.id = Id{"trigger.mode"}, .value = Value{"normal"}},
    {.id = Id{"trigger.mode"}, .value = Value{"auto"}},
}};

struct ControlStep {
  Id id;
  Result<WriteReport> report;
  Result<Values> back;
};

// Replays the control session up to the last write of `setting`; the steps before it keep the recording aligned.
std::vector<ControlStep> replay_control_writes_up_to(Session &session, Id const &setting) {
  std::size_t through = 0;
  for(std::size_t i = 0; i < control_writes.size(); ++i) {
    if(control_writes[i].id == setting) {
      through = i;
    }
  }
  std::vector<ControlStep> steps;
  auto const before = session.device().read(
      {Id{"ext_gain"}, Id{"lna2"}, Id{"agc"}, Id{"avoid"}, Id{"ultra"}, Id{"trace[1].mode"}, Id{"trigger.level"}}, session.progress());
  (void)before; // the read-before only aligns the replay with the recording
  for(std::size_t i = 0; i <= through; ++i) {
    auto const &[id, value] = control_writes[i];
    auto report = session.device().write({{id, value}}, session.progress());
    auto back = session.device().read({id}, session.progress());
    steps.push_back(ControlStep{.id = id, .report = std::move(report), .back = std::move(back)});
  }
  return steps;
}

std::vector<ControlStep const *> control_steps_for(std::vector<ControlStep> const &steps, Id const &id) {
  std::vector<ControlStep const *> out;
  for(auto const &step : steps) {
    if(step.id == id) {
      out.push_back(&step);
    }
  }
  return out;
}

TEST(TinySa, ATinySaWritesAndReadsBackExtGain) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const all = replay_control_writes_up_to(*session, Id{"ext_gain"});
  auto const steps = control_steps_for(all, Id{"ext_gain"});
  ASSERT_EQ(steps.size(), 2U);
  ASSERT_TRUE(steps[0]->report.has_value()) << steps[0]->report.error().message;
  EXPECT_EQ(steps[0]->report->results[0].outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(steps[0]->report->results[0].value), 5.0);
  ASSERT_TRUE(steps[0]->back.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(steps[0]->back->at(0).second), 5.0);
  ASSERT_TRUE(steps[1]->report.has_value()) << steps[1]->report.error().message;
  EXPECT_EQ(steps[1]->report->results[0].outcome, Outcome::coerced) << "150 clamps to 100";
  EXPECT_DOUBLE_EQ(std::get<double>(steps[1]->report->results[0].value), 100.0);
  ASSERT_TRUE(steps[1]->back.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(steps[1]->back->at(0).second), 100.0);
}

TEST(TinySa, ATinySaWritesAndReadsBackLna2) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const all = replay_control_writes_up_to(*session, Id{"lna2"});
  auto const steps = control_steps_for(all, Id{"lna2"});
  ASSERT_EQ(steps.size(), 2U);
  for(auto const *step : steps) {
    ASSERT_TRUE(step->report.has_value()) << step->report.error().message;
    EXPECT_EQ(step->report->results[0].outcome, Outcome::applied); // the device prints none; the copy answers
    ASSERT_TRUE(step->back.has_value());
    EXPECT_EQ(std::get<std::string>(step->report->results[0].value), std::get<std::string>(step->back->at(0).second));
  }
  EXPECT_EQ(std::get<std::string>(steps[0]->back->at(0).second), "3");
  EXPECT_EQ(std::get<std::string>(steps[1]->back->at(0).second), "auto");
}

TEST(TinySa, ATinySaWritesAndReadsBackAgc) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const all = replay_control_writes_up_to(*session, Id{"agc"});
  auto const steps = control_steps_for(all, Id{"agc"});
  ASSERT_EQ(steps.size(), 2U);
  for(auto const *step : steps) {
    ASSERT_TRUE(step->report.has_value()) << step->report.error().message;
    EXPECT_EQ(step->report->results[0].outcome, Outcome::applied);
  }
  EXPECT_EQ(std::get<std::string>(steps[0]->back->at(0).second), "2");
  EXPECT_EQ(std::get<std::string>(steps[1]->back->at(0).second), "auto");
}

TEST(TinySa, ATinySaWritesAndReadsBackAvoid) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const all = replay_control_writes_up_to(*session, Id{"avoid"});
  auto const steps = control_steps_for(all, Id{"avoid"});
  ASSERT_EQ(steps.size(), 2U);
  for(auto const *step : steps) {
    ASSERT_TRUE(step->report.has_value()) << step->report.error().message;
    EXPECT_EQ(step->report->results[0].outcome, Outcome::applied);
  }
  EXPECT_EQ(std::get<std::string>(steps[0]->back->at(0).second), "on");
  EXPECT_EQ(std::get<std::string>(steps[1]->back->at(0).second), "auto");
}

TEST(TinySa, ATinySaWritesAndReadsBackUltra) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const all = replay_control_writes_up_to(*session, Id{"ultra"});
  auto const steps = control_steps_for(all, Id{"ultra"});
  ASSERT_EQ(steps.size(), 2U);
  for(auto const *step : steps) {
    ASSERT_TRUE(step->report.has_value()) << step->report.error().message;
    EXPECT_EQ(step->report->results[0].outcome, Outcome::applied);
  }
  EXPECT_EQ(std::get<std::string>(steps[0]->back->at(0).second), "on");
  EXPECT_EQ(std::get<std::string>(steps[1]->back->at(0).second), "off");
}

TEST(TinySa, ATinySaWritesAndReadsBackCalcMode) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const all = replay_control_writes_up_to(*session, Id{"trace[1].mode"});
  auto const steps = control_steps_for(all, Id{"trace[1].mode"});
  ASSERT_EQ(steps.size(), 2U);
  for(auto const *step : steps) {
    ASSERT_TRUE(step->report.has_value()) << step->report.error().message;
    EXPECT_EQ(step->report->results[0].outcome, Outcome::applied); // the device reads the mode back
  }
  EXPECT_EQ(std::get<std::string>(steps[0]->back->at(0).second), "maxh");
  EXPECT_EQ(std::get<std::string>(steps[1]->back->at(0).second), "off");
}

TEST(TinySa, ATinySaWritesAndReadsBackTriggerModeAndLevel) {
  auto session = open_session("ATinySaWritesAndReadsBackTheControlSettings");
  ASSERT_TRUE(session->ok());
  auto const steps = replay_control_writes_up_to(*session, Id{"trigger.mode"});
  auto const level = control_steps_for(steps, Id{"trigger.level"});
  auto const mode = control_steps_for(steps, Id{"trigger.mode"});
  ASSERT_EQ(level.size(), 1U);
  ASSERT_EQ(mode.size(), 2U);
  ASSERT_TRUE(level[0]->report.has_value()) << level[0]->report.error().message;
  EXPECT_EQ(level[0]->report->results[0].outcome, Outcome::applied); // the device reports none; the copy answers
  EXPECT_DOUBLE_EQ(std::get<double>(level[0]->back->at(0).second), -30.0);
  for(auto const *step : mode) {
    ASSERT_TRUE(step->report.has_value()) << step->report.error().message;
    EXPECT_EQ(step->report->results[0].outcome, Outcome::applied);
  }
  EXPECT_EQ(std::get<std::string>(mode[0]->back->at(0).second), "normal");
  EXPECT_EQ(std::get<std::string>(mode[1]->back->at(0).second), "auto");
}

TEST(TinySa, ATinySaWriteOrReadThatFailsHalfWayStillMovesTheSettingsSequence) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  auto const sequence = [&] { return session.device->write({}, session.progress).value().settings_sequence; };
  auto const at_open = sequence();
  session.stream->answers["attenuate 10"] = "attenuate 10\r\n";
  session.stream->answers["attenuate"] = "attenuate\r\n10\r\n";
  EXPECT_FALSE(session.device->write({{Id{"attenuation"}, Value{10.0}}, {Id{"ext_gain"}, Value{5.0}}}, session.progress).has_value());
  EXPECT_EQ(sequence(), at_open + 1);
  session.stream->answers["rbw"] = "rbw\r\n10kHz\r\n"; // from the front panel
  session.stream->answers.erase("vbat");
  EXPECT_FALSE(session.device->read(std::vector<Id>{"rbw", "battery"}, session.progress).has_value());
  EXPECT_EQ(sequence(), at_open + 2);
}

TEST(TinySa, ATinySaRejectsUnusableValuesWithoutSendingAnything) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  double const infinity = std::numeric_limits<double>::infinity();
  Values const bad{{Id{"sweep.start"}, Value{std::string{"low"}}},
                   {Id{"sweep.stop"}, Value{infinity}},
                   {Id{"sweep.span"}, Value{-1.0}},
                   {Id{"sweep.points"}, Value{10.5}},
                   {Id{"rbw"}, Value{-1.0}},
                   {Id{"rbw.auto"}, Value{1.0}},
                   {Id{"attenuation"}, Value{std::string{"x"}}},
                   {Id{"attenuation.auto"}, Value{1.0}},
                   {Id{"sweep_time"}, Value{infinity}},
                   {Id{"ref_level"}, Value{std::string{"x"}}},
                   {Id{"display.range"}, Value{infinity}},
                   {Id{"preamp"}, Value{std::string{"x"}}},
                   {Id{"spur_removal"}, Value{std::string{"maybe"}}},
                   {Id{"ext_gain"}, Value{infinity}},
                   {Id{"lna2"}, Value{true}},
                   {Id{"trace[1].mode"}, Value{std::string{"nope"}}},
                   {Id{"trigger.mode"}, Value{std::string{"external"}}},
                   {Id{"trigger.level"}, Value{infinity}},
                   {Id{"continuous"}, Value{1.0}},
                   {Id{"mode"}, Value{std::string{"high"}}},
                   {Id{"generator.frequency"}, Value{std::string{"x"}}},
                   {Id{"generator.level"}, Value{infinity}},
                   {Id{"generator.output"}, Value{1.0}}};
  ASSERT_TRUE(session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress).has_value());
  auto const sent_before = session.stream->writes.size();
  for(auto const &entry : bad) {
    auto const report = session.device->write({entry}, session.progress);
    ASSERT_TRUE(report.has_value()) << entry.first << ": " << report.error().message;
    EXPECT_EQ(report->results.at(0).outcome, Outcome::rejected) << entry.first;
    EXPECT_FALSE(report->results.at(0).message.empty()) << entry.first;
    EXPECT_TRUE(report->changed.empty()) << entry.first;
  }
  EXPECT_EQ(session.stream->writes.size(), sent_before) << "a rejected value reached the device";
}

// Never sent bare: without a number it is one sample.
TEST(TinySa, ATinySaRepeatAndDirectSendTheirCommands) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  for(auto const *command : {"repeat 8", "direct on", "direct start 965000000", "direct stop 985000000"}) {
    session.stream->answers[command] = std::string{command} + "\r\n";
  }
  auto const report = session.device->write(
      {{Id{"repeat"}, Value{std::int64_t{8}}}, {Id{"direct"}, Value{true}}, {Id{"direct.start"}, Value{965e6}}, {Id{"direct.stop"}, Value{985e6}}},
      session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  for(auto const &result : report->results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  for(auto const *command : {"repeat 8", "direct on", "direct start 965000000", "direct stop 985000000"}) {
    EXPECT_EQ(std::ranges::count(session.stream->writes, std::string{command} + "\r"), 1) << command;
  }
  auto const read = session.device->read(std::vector<Id>{"repeat", "direct"}, session.progress);
  ASSERT_TRUE(read.has_value()) << read.error().message;
  EXPECT_EQ(std::ranges::count(session.stream->writes, std::string{"repeat\r"}), 0);
}

TEST(TinySa, ATinySaCommandTheDeviceDoesNotKnowRejectsItsEntry) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["rbw 10"] = "rbw 10\r\n?\r\n";
  ASSERT_TRUE(session.device->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, session.progress).has_value());
  auto const report = session.device->write({{Id{"rbw"}, Value{10e3}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.at(0).outcome, Outcome::rejected);
  EXPECT_FALSE(report->results.at(0).message.empty());
  EXPECT_TRUE(report->changed.empty());
}

TEST(TinySa, ATinySaDeviceSilentOnTheSecondWindowEdgeTimesOutWithTheWindowReadBack) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["sweep stop 100000000"] = "sweep stop 100000000\r\n"; // the start edge gets no answer
  session.stream->answers["sweep"] = "sweep\r\n88000000 100000000 450\r\n";     // what the device holds after it
  auto const report = session.device->write({{Id{"sweep.start"}, Value{90e6}}, {Id{"sweep.stop"}, Value{100e6}}}, session.progress);
  ASSERT_FALSE(report.has_value());
  EXPECT_EQ(report.error().code, Code::timeout);
  auto const values = session.device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, session.progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), 88e6);
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(1).second), 100e6);
}

TEST(TinySa, ATinySaChannelWidthShapesNoDataUntilItIsMeasured) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  auto const report = session.device->write({{Id{"measurement.channel_width"}, Value{100e3}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->settings_sequence, 1U);
}

TEST(TinySa, ATinySaRefusedMeasureCommandRejectsTheChannelWidth) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["mode low input"] = "mode low input\r\n";
  session.stream->answers["measure channel_power 98000000 200000"] = "measure channel_power 98000000 200000\r\n";
  session.stream->answers["measure channel_power 98000000 100000"] = "measure channel_power 98000000 100000\r\nusage: measure off|channel_power\r\n";
  ASSERT_TRUE(session.device->write({{Id{"measurement"}, Value{std::string{"channel_power"}}}}, session.progress).has_value());
  auto const report = session.device->write({{Id{"measurement.channel_width"}, Value{100e3}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.front().outcome, Outcome::rejected);
  auto const values = session.device->read({Id{"measurement.channel_width"}}, session.progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(values->at(0).second), 200e3);
}

TEST(TinySa, ATinySaRejectedEntryCarriesTheHeldValue) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  auto const report = session.device->write(
      {{Id{"attenuation"}, Value{std::string{"x"}}}, {Id{"enbw_ratio"}, Value{2.0}}, {Id{"generator.level"}, Value{-20.0}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  ASSERT_EQ(report->results.size(), 3U);
  EXPECT_EQ(std::get<double>(report->results[0].value), 30.0);
  EXPECT_EQ(report->results[1].message, "read-only");
  EXPECT_EQ(std::get<double>(report->results[1].value), 1.065);
  EXPECT_EQ(report->results[2].message, "unknown parameter");
  EXPECT_EQ(report->results[2].value.index(), 0U);
}

// What a write sends and in which order, one write after the other on one device.
TEST(TinySa, ATinySaWritesSendTheirCommandsInOrder) {
  auto const log = std::make_shared<std::vector<std::string>>();
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  auto device = open_tinysa(std::make_unique<rfbench::tinysa_fake::FakeTinySa>(log), host, progress, quick);
  ASSERT_TRUE(device.has_value()) << device.error().message;
  auto const sent = [&](Values const &changes) {
    log->clear();
    auto const report = (*device)->write(changes, progress);
    EXPECT_TRUE(report.has_value()) << report.error().message;
    std::string out;
    for(auto const &command : *log) {
      out += (out.empty() ? "" : "; ") + command;
    }
    std::string rejected;
    for(auto const &result : report.has_value() ? report->results : std::vector<WriteResult>{}) {
      if(result.outcome == Outcome::rejected) {
        rejected += " !" + result.id;
      }
    }
    return out + rejected;
  };
  auto const word = [](char const *text) { return Value{std::string{text}}; };
  struct Step {
    Values changes;
    std::string_view commands;
  };
  std::vector<Step> const steps{
      {{{Id{"sweep.start"}, Value{90e6}}, {Id{"sweep.stop"}, Value{100e6}}},
       "mode low input; sweep stop 100000000; sweep start 90000000; rbw; attenuate; sweeptime"},
      {{{Id{"sweep.start"}, Value{120e6}}, {Id{"sweep.stop"}, Value{130e6}}}, "sweep stop 130000000; sweep start 120000000; rbw; sweeptime"},
      {{{Id{"rbw"}, Value{11e3}}, {Id{"sweep_time"}, Value{0.5}}, {Id{"sweep.span"}, Value{2e6}}, {Id{"sweep.center"}, Value{98e6}}},
       "sweep start 97000000; sweep stop 99000000; rbw 10; sweeptime 0.5; rbw; sweeptime"},
      {{{Id{"sweep.span"}, Value{-1.0}}, {Id{"sweep.start"}, Value{90e6}}}, " !sweep.span !sweep.start"},
      {{{Id{"sweep.points"}, Value{std::int64_t{200}}}, {Id{"continuous"}, Value{true}}}, ""},
      {{{Id{"rbw.auto"}, Value{true}}}, "rbw auto; rbw; sweeptime"},
      {{{Id{"rbw.auto"}, Value{false}}}, "rbw 100; rbw; sweeptime"},
      {{{Id{"attenuation"}, Value{3.4}}}, "attenuate 3; attenuate"},
      {{{Id{"attenuation.auto"}, Value{true}}}, "attenuate auto; attenuate"},
      {{{Id{"attenuation.auto"}, Value{false}}}, "attenuate 30; attenuate"},
      {{{Id{"sweep_time"}, Value{0.25}}}, "sweeptime 0.25; sweeptime"},
      {{{Id{"ref_level"}, Value{-30.0}}, {Id{"display.range"}, Value{60.0}}}, "trace reflevel -30; trace scale 6; trace"},
      {{{Id{"ref_level"}, Value{1e300}}}, "trace reflevel 100; trace"}, // the shell's line is short
      {{{Id{"preamp"}, Value{true}}}, "lna on"},
      {{{Id{"spur_removal"}, word("off")}}, "spur off"},
      {{{Id{"ext_gain"}, Value{3.0}}}, "ext_gain 3; ext_gain"},
      {{{Id{"lna2"}, word("3")}}, "lna2 3"},
      {{{Id{"agc"}, word("auto")}}, "agc auto"},
      {{{Id{"avoid"}, word("on")}}, "avoid on"},
      {{{Id{"ultra"}, word("off")}}, "ultra off"},
      {{{Id{"repeat"}, Value{std::int64_t{4}}}}, "repeat 4; sweeptime"},
      {{{Id{"direct"}, Value{true}}, {Id{"direct.start"}, Value{9e8}}, {Id{"direct.stop"}, Value{1e9}}},
       "direct on; direct start 900000000; direct stop 1000000000"},
      {{{Id{"trigger.mode"}, word("normal")}, {Id{"trigger.level"}, Value{-40.0}}}, "trigger -40; trigger normal"},
      {{{Id{"trigger.level"}, Value{-1e300}}}, "trigger -200"},
      {{{Id{"trace[1].mode"}, word("maxh")}}, "calc 1 maxh; calc 1"},
      {{{Id{"calibration.output"}, word("10")}}, "caloutput 10"},
      {{{Id{"measurement"}, word("channel_power")}}, "measure channel_power 98000000 200000; rbw; attenuate; sweeptime; trace"},
      {{{Id{"measurement.channel_width"}, Value{1e5}}}, "measure channel_power 98000000 100000; rbw; sweeptime"},
      {{{Id{"sweep.center"}, Value{99e6}}}, "sweep stop 100000000; sweep start 98000000; measure channel_power 99000000 100000; rbw; sweeptime"},
      {{{Id{"measurement"}, word("off")}}, "measure off; sweep start 98000000; sweep stop 100000000"},
      {{{Id{"measurement.channel_width"}, Value{2e5}}}, ""},
      {{{Id{"sweep.start"}, Value{95e6}}, {Id{"mode"}, word("generator")}, {Id{"generator.frequency"}, Value{433e6}}},
       "mode low output; level; modulation; modulation ctcss; freq 433000000; rbw; attenuate; sweeptime !sweep.start"},
      {{{Id{"generator.level"}, Value{-30.0}}, {Id{"generator.output"}, Value{true}}}, "level -30; output on"},
      {{{Id{"generator.output"}, Value{false}}}, "output off"},
      {{{Id{"generator.output"}, Value{true}}, {Id{"generator.level"}, Value{-30.0}}}, "level -30; output on"},
      {{{Id{"generator.frequency"}, Value{433e6}}, {Id{"generator.output"}, Value{false}}}, "output off; freq 433000000"},
      {{{Id{"calibration.output"}, word("30")}, {Id{"generator.level"}, Value{-30.0}}}, "level -30; caloutput 30"},
      {{{Id{"generator.modulation"}, word("burst")}}, "modulation burst"},
      {{{Id{"generator.modulation.period"}, Value{2e-3}},
        {Id{"generator.modulation.on_time"}, Value{5e-4}},
        {Id{"generator.modulation.count"}, Value{std::int64_t{3}}}},
       "modulation period 0.002; modulation count 3; modulation ontime 0.0005"},
      {{{Id{"generator.modulation.on_time"}, Value{5e-3}}, {Id{"generator.modulation.period"}, Value{1e-2}}},
       "modulation period 0.01; modulation ontime 0.005"},
      {{{Id{"generator.modulation.period"}, Value{1e-3}}, {Id{"generator.modulation.on_time"}, Value{5e-4}}},
       "modulation ontime 0.0005; modulation period 0.001"},
      {{{Id{"generator.modulation"}, word("fm")}}, "modulation fm"},
      {{{Id{"generator.modulation.frequency"}, Value{1000.4}},
        {Id{"generator.modulation.deviation"}, Value{3000.0}},
        {Id{"generator.modulation.ctcss"}, Value{true}}},
       "modulation freq 1000; modulation deviation 3000; modulation ctcss on; modulation ctcss"},
      {{{Id{"generator.modulation.depth"}, Value{80.0}}}, "modulation depth 80"},
      {{{Id{"generator.sweep.start"}, Value{1e8}},
        {Id{"generator.sweep.stop"}, Value{2e8}},
        {Id{"generator.sweep.span"}, Value{5e7}},
        {Id{"generator.sweep.time"}, Value{2.0}}},
       "sweep start 100000000; sweep; sweep stop 200000000; sweep; sweep span 50000000; sweep; sweeptime 2; sweeptime"},
      {{{Id{"generator.level_change"}, Value{-10.5}}}, "levelchange -10.5"},
      {{{Id{"sweep.start"}, Value{90e6}}, {Id{"calibration.output"}, word("off")}}, "caloutput off !sweep.start"},
      {{{Id{"generator.output"}, Value{false}}, {Id{"mode"}, word("analyzer")}, {Id{"sweep.start"}, Value{91e6}}, {Id{"sweep.stop"}, Value{92e6}}},
       "output off; mode low input; sweep start 91000000; sweep stop 92000000; rbw; attenuate; sweeptime"},
  };
  for(auto const &step : steps) {
    EXPECT_EQ(sent(step.changes), step.commands) << step.changes.front().first;
  }
}

TEST(TinySa, ATinySaRefusesAWindowEntryThatFailsTheCheckAlone) {
  ScriptedSession session;
  ASSERT_NE(session.device, nullptr);
  session.stream->answers["sweep stop 100000000"] = "sweep stop 100000000\r\n";
  session.stream->answers["sweep start 88000000"] = "sweep start 88000000\r\n";
  auto const report = session.device->write({{Id{"sweep.start"}, Value{std::string{"low"}}}, {Id{"sweep.stop"}, Value{100e6}}}, session.progress);
  ASSERT_TRUE(report.has_value()) << report.error().message;
  EXPECT_EQ(report->results.at(0).outcome, Outcome::rejected);
  EXPECT_EQ(report->results.at(1).outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(report->results.at(1).value), 100e6);
}

} // namespace
