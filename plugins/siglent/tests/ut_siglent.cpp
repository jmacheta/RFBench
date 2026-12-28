#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "fake_siglent.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/plugins/siglent/siglent_device.hpp"

namespace {

using namespace rfbench::device;
using namespace rfbench::plugins::siglent;
using namespace std::chrono_literals;
using namespace std::string_literals;
using rfbench::siglent_fake::Instrument;
using SteadyTime = std::chrono::steady_clock::time_point;

class QuietHost final : public Host {
public:
  void log([[maybe_unused]] Level level, [[maybe_unused]] std::string message) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return {}; }
};

/** Stops an acquire when the test has seen what it waits for, at the latest after 30 s. */
class TestSink final : public Sink {
public:
  std::vector<Frame> frames;
  Values told;
  std::string note;
  double part = 0;
  StopReason reason = StopReason::pause;
  std::function<bool(TestSink const &)> done = [](TestSink const &) { return false; };

  void report(double fraction, std::string_view text) override {
    part = fraction;
    note = text;
  }
  void busy_until([[maybe_unused]] SteadyTime expected_end, [[maybe_unused]] std::string_view text) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override {
    return done(*this) || std::chrono::steady_clock::now() > deadline ? reason : StopReason::none;
  }
  void frame(Frame frame) override { frames.push_back(std::move(frame)); }
  void changed(Values values, [[maybe_unused]] std::uint64_t settings_sequence) override { told.append_range(std::move(values)); }
  void schema_changed() override {}

private:
  SteadyTime deadline = std::chrono::steady_clock::now() + 30s;
};

std::vector<float> levels_of(Frame const &frame, std::size_t channel) { return std::get<std::vector<float>>(frame.channels.at(channel).data); }

class Siglent : public ::testing::Test {
protected:
  std::shared_ptr<Instrument> instrument = std::make_shared<Instrument>();
  QuietHost host;
  TestSink sink;
  std::unique_ptr<Device> device;

  Result<std::unique_ptr<Device>> try_open() {
    SiglentOptions options;
    options.poll_interval = 1ms;
    options.reply_limit = 10s;
    options.refusal_wait = 20ms;
    options.status_interval = 50ms;
    return open_siglent(std::make_unique<rfbench::siglent_fake::Stream>(instrument), host, sink, options);
  }

  void open() {
    auto opened = try_open();
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device = std::move(opened.value());
  }

  WriteResult write(Id const &id, Value value) {
    auto const report = device->write({{id, std::move(value)}}, sink);
    EXPECT_TRUE(report.has_value()) << (report.has_value() ? "" : report.error().message);
    return report.has_value() ? report->results.front() : WriteResult{};
  }

  Value read(Id const &id) {
    auto const values = device->read({id}, sink);
    EXPECT_TRUE(values.has_value()) << id;
    return values.has_value() ? values->front().second : Value{};
  }

  [[nodiscard]] bool offers(Id const &id) const { return find_parameter(device->schema().parameters, id) != nullptr; }

  Frame measure() {
    sink.frames.clear();
    sink.done = [](TestSink const &seen) { return !seen.frames.empty(); };
    EXPECT_TRUE(device->run("single_sweep", {}, sink).has_value());
    auto const ended = device->acquire(sink);
    EXPECT_TRUE(ended.has_value()) << (ended.has_value() ? "" : ended.error().message);
    return sink.frames.empty() ? Frame{} : sink.frames.front();
  }

  /** Starts a sweep and leaves it running. */
  void leave_in_a_sweep() {
    instrument->sweep = 1h;
    ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
    sink.done = [](TestSink const &seen) { return !seen.note.empty(); };
    ASSERT_TRUE(device->acquire(sink).has_value());
    sink.done = [](TestSink const &) { return false; };
  }
};

TEST(SiglentReplies, TheModelGivesTheHighestFrequency) {
  EXPECT_EQ(parse_siglent_identity("Siglent,SVA1015,1234567890,100.01.01.06.01").value().max_frequency_hz, 1.5e9);
  EXPECT_EQ(parse_siglent_identity("Siglent Technologies,SSA3032X,SSA3XLBX1R0001,01.02.08.02").value().max_frequency_hz, 3.2e9);
  EXPECT_EQ(parse_siglent_identity("Siglent Technologies,SSA3075X-R,1,2,3").value().max_frequency_hz, 7.5e9);
  EXPECT_EQ(parse_siglent_identity("Siglent Technologies,SDS1104X-E,1,2").error().code, Code::unsupported);
  for(auto const *const wrong : {"", "Siglent,SSA3", "Siglent,SSA3xxx,1,2", "Rigol,SSA3032X,1,2", "Siglent,SSA3032X,1"}) {
    EXPECT_FALSE(parse_siglent_identity(wrong).has_value()) << wrong;
  }
}

TEST(SiglentReplies, ATraceMayEndWithASeparator) {
  EXPECT_EQ(parse_siglent_trace("-1.5,2e1, 3,").value(), (std::vector<float>{-1.5F, 20, 3}));
  EXPECT_FALSE(parse_siglent_trace("1,,2").has_value());
  EXPECT_FALSE(parse_siglent_trace("").has_value());
}

TEST_F(Siglent, OpensWithoutChangingTheInstrument) {
  auto const before = instrument->analyzer;
  open();
  EXPECT_EQ(instrument->analyzer, before);
  EXPECT_EQ(std::get<std::string>(read("mode")), "analyzer");
  EXPECT_EQ(std::get<std::string>(read("average.type")), "log");
  EXPECT_FALSE(std::get<bool>(read("generator.output")));
  EXPECT_FALSE(offers("trace[2].mode"));
  EXPECT_FALSE(offers("trigger.level"));
}

TEST_F(Siglent, AGreetingIsNoIdentity) {
  instrument->greeting = "Welcome to the SCPI instrument\n";
  open();
  EXPECT_EQ(std::get<std::string>(read("info.model")), "SVA1032X");
}

TEST_F(Siglent, AReplyMayHoldAnyBytes) {
  instrument->of("UNIT:POW") = "DB\xB5V";
  open();
  EXPECT_TRUE(offers("unit.power"));
}

TEST_F(Siglent, RefusesAModeItDoesNotDrive) {
  instrument->mode = "DTF";
  auto const opened = try_open();
  ASSERT_FALSE(opened.has_value());
  EXPECT_TRUE(opened.error().message.contains("DTF"));
}

TEST_F(Siglent, WhatTheInstrumentDoesNotAnswerIsNotOffered) {
  instrument->lacks = {"OUTP", "SOUR:POW", "SOUR:CORR:OFFS", "SYST:OPT"};
  open();
  EXPECT_FALSE(offers("generator.output"));
  EXPECT_TRUE(offers("audio.volume"));
  EXPECT_EQ(write("preamp", true).outcome, Outcome::applied) << "the refused query must not fail the next command";
}

TEST_F(Siglent, ASlowReplyIsNotTakenForARefusal) {
  open();
  instrument->slow_replies = 40;
  EXPECT_EQ(std::get<double>(read("sweep.center")), 1.6e9);
  EXPECT_EQ(std::get<double>(read("sweep.span")), 3.2e9);
}

TEST_F(Siglent, AQueryThatStopsAnsweringIsAnError) {
  open();
  instrument->lacks = {"POW:ATT"};
  EXPECT_FALSE(device->read({}, sink).has_value());
}

TEST_F(Siglent, ASpectrumCarriesEveryTraceThatIsOn) {
  open();
  EXPECT_EQ(write("trace[3].enabled", true).outcome, Outcome::applied);
  EXPECT_EQ(instrument->of("TRAC3:MODE"), "WRIT");
  EXPECT_EQ(write("trace[3].mode", "average"s).outcome, Outcome::applied);
  EXPECT_TRUE(offers("trace[3].average_count"));
  EXPECT_EQ(write("trace[3].enabled", true).outcome, Outcome::applied);
  EXPECT_EQ(instrument->of("TRAC3:MODE"), "AVER") << "a trace that is on keeps its mode";
  write("sweep.start", 1e9);
  write("sweep.stop", 2e9);
  auto const frame = measure();
  auto const grid = std::get<Grid>(frame.x.points);
  EXPECT_EQ(grid.start, 1e9);
  EXPECT_EQ(grid.stop, 2e9);
  EXPECT_EQ(grid.count, 751U);
  ASSERT_EQ(frame.channels.size(), 2U);
  EXPECT_EQ(frame.channels[1].id, "trace[3]");
  EXPECT_EQ(levels_of(frame, 1).at(5), -35);
  EXPECT_EQ(frame.channels[0].unit, "dBm");
  write("trace[3].enabled", false);
  EXPECT_FALSE(offers("trace[3].mode"));
  EXPECT_FALSE(offers("trace[3].average_count"));
}

TEST_F(Siglent, ATraceCanBeSetUpInOneWrite) {
  open();
  auto const report = device->write({{"trace[3].enabled", true}, {"trace[3].mode", "average"s}, {"trace[3].average_count", std::int64_t{7}}}, sink);
  ASSERT_TRUE(report.has_value());
  for(auto const &result : report->results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_EQ(instrument->of("AVER:TRAC3:COUN"), "7");
}

TEST_F(Siglent, ZeroSpanIsTime) {
  open();
  write("sweep.span", 0.0);
  auto const frame = measure();
  EXPECT_EQ(frame.x.unit, "s");
  EXPECT_DOUBLE_EQ(std::get<Grid>(frame.x.points).stop, 0.312416);
}

TEST_F(Siglent, LevelsFollowTheUnit) {
  open();
  EXPECT_EQ(write("unit.power", "dBµV"s).outcome, Outcome::applied);
  EXPECT_EQ(instrument->of("UNIT:POW"), "DBUV");
  EXPECT_EQ(find_parameter(device->schema().parameters, "ref_level")->unit, "dBµV");
  EXPECT_EQ(measure().channels.front().unit, "dBµV");
}

TEST_F(Siglent, AFirstTraceThatIsOffIsSwitchedOnToMeasure) {
  instrument->of("TRAC1:MODE") = "BLANk";
  open();
  EXPECT_EQ(levels_of(measure(), 0).size(), 751U);
  EXPECT_EQ(instrument->of("TRAC1:MODE"), "WRIT");
}

TEST_F(Siglent, TheTriggerHasWhatItsSourceNeeds) {
  open();
  write("trigger.source", "video"s);
  EXPECT_TRUE(offers("trigger.level"));
  EXPECT_FALSE(offers("trigger.slope"));
  leave_in_a_sweep();
  EXPECT_EQ(sink.note, "waiting for trigger");
}

TEST_F(Siglent, AWriteEndsARunningSweepWhichStartsAgain) {
  open();
  leave_in_a_sweep();
  EXPECT_EQ(write("sweep.center", 1e9).outcome, Outcome::applied);
  EXPECT_EQ(instrument->count_of("ABOR"), 1U);
  instrument->sweep = 5ms;
  sink.done = [](TestSink const &seen) { return !seen.frames.empty(); };
  EXPECT_TRUE(device->acquire(sink).has_value());
  ASSERT_EQ(sink.frames.size(), 1U);
  EXPECT_EQ(std::get<double>(*find_value(sink.frames.front().provenance, "sweep.center")), 1e9);
}

TEST_F(Siglent, TheLateEndOfAnAbortedSweepIsNoReply) {
  instrument->abort_takes = 15ms;
  open();
  leave_in_a_sweep();
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  EXPECT_EQ(std::get<double>(read("sweep.center")), 1.6e9);
}

TEST_F(Siglent, AReadDuringASweepAnswersFromWhatIsHeld) {
  open();
  leave_in_a_sweep();
  EXPECT_EQ(std::get<double>(read("sweep.center")), 1.6e9);
  EXPECT_EQ(instrument->count_of("ABOR"), 0U);
}

TEST_F(Siglent, TheProgressFollowsTheTimeOfAllSweeps) {
  open();
  write("sweep.count", std::int64_t{10});
  instrument->sweep = 1h;
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  auto const start = std::chrono::steady_clock::now();
  auto const elapsed_s = [start] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
  sink.done = [&](TestSink const &seen) { return seen.part > 0 && elapsed_s() > 0.1; };
  ASSERT_TRUE(device->acquire(sink).has_value());
  EXPECT_GT(sink.part, 0);
  EXPECT_LE(sink.part, elapsed_s() / 3.12416);
}

TEST_F(Siglent, TheUnitIsWrittenBeforeALevel) {
  open();
  ASSERT_TRUE(device->write({{"ref_level", 87.0}, {"unit.power", "dBµV"s}}, sink).has_value());
  auto const place = [this](std::string_view command) {
    return std::ranges::find_if(instrument->sent, [=](auto const &line) { return line.starts_with(command); });
  };
  EXPECT_LT(place("UNIT:POW D"), place("DISP:WIND:TRAC:Y:RLEV 87"));
  EXPECT_NE(place("DISP:WIND:TRAC:Y:RLEV 87"), instrument->sent.end());
}

TEST_F(Siglent, ASettingOfTheTriggerFoundOnIsRead) {
  instrument->of("TRIG:SOUR") = "VID";
  open();
  EXPECT_TRUE(offers("trigger.level"));
}

TEST_F(Siglent, ACloseEndsTheRunningSweep) {
  open();
  leave_in_a_sweep();
  device.reset();
  EXPECT_EQ(instrument->count_of("ABOR"), 1U);
}

TEST_F(Siglent, IsLeftSweepingAsItWasFound) {
  open();
  measure();
  EXPECT_EQ(instrument->of("INIT:CONT"), "0");
  device.reset();
  EXPECT_EQ(instrument->of("INIT:CONT"), "1");
}

TEST_F(Siglent, ARefusedSettingIsRejected) {
  open();
  instrument->refuses = {"POW:GAIN"};
  auto const refused = write("preamp", true);
  EXPECT_EQ(refused.outcome, Outcome::rejected);
  EXPECT_FALSE(refused.message.empty());
  EXPECT_EQ(write("attenuation", 99.0).outcome, Outcome::coerced);
  EXPECT_EQ(instrument->of("POW:ATT"), "51");
  EXPECT_FALSE(std::get<bool>(read("attenuation.auto")));
}

TEST_F(Siglent, TheEmiFilterHasTheBandwidthsOfCispr) {
  open();
  write("rbw.filter", "emi"s);
  EXPECT_TRUE(std::ranges::contains(find_parameter(device->schema().parameters, "rbw")->allowed, 9e3));
  EXPECT_FALSE(std::ranges::contains(find_parameter(device->schema().parameters, "rbw")->allowed, 10e3));
}

TEST_F(Siglent, AutoTuneAndPresetAreToldByTheNextAcquire) {
  open();
  ASSERT_TRUE(device->run("auto_tune", {}, sink).has_value());
  sink.done = [](TestSink const &seen) { return find_value(seen.told, "sweep.center") != nullptr; };
  EXPECT_TRUE(device->acquire(sink).has_value());
  EXPECT_EQ(std::get<double>(*find_value(sink.told, "sweep.center")), 1e9);
  write("mode", "network_analyzer"s);
  EXPECT_FALSE(device->run("auto_tune", {}, sink).has_value());
  ASSERT_TRUE(device->run("preset", {}, sink).has_value());
  EXPECT_EQ(std::get<std::string>(read("mode")), "analyzer");
}

TEST_F(Siglent, OnlyAnSvaMeasuresNetworks) {
  open();
  EXPECT_EQ(find_parameter(device->schema().parameters, "mode")->choices.size(), 2U);
  instrument->identity = "Siglent Technologies,SSA3021X Plus,1,2";
  open();
  EXPECT_EQ(find_parameter(device->schema().parameters, "mode")->choices.size(), 1U);
}

TEST_F(Siglent, MeasuresBothParametersAndPutsTheScreenBack) {
  open();
  auto const before = instrument->shown.at(1);
  EXPECT_EQ(write("mode", "network_analyzer"s).outcome, Outcome::applied);
  EXPECT_EQ(std::get<std::string>(read("calibration.active")), "One-port");
  auto const frame = measure();
  ASSERT_EQ(frame.channels.size(), 2U);
  auto const s11 = std::get<std::vector<std::complex<float>>>(frame.channels[0].data);
  auto const s21 = std::get<std::vector<std::complex<float>>>(frame.channels[1].data);
  EXPECT_EQ(frame.channels[1].id, "s21");
  ASSERT_EQ(s11.size(), 201U);
  EXPECT_EQ(s11[7], (std::complex<float>{0.5F, 7}));
  EXPECT_EQ(s21[7], (std::complex<float>{0.25F, 7}));
  EXPECT_EQ(std::get<Grid>(frame.x.points).start, 1e5);
  device.reset();
  EXPECT_EQ(instrument->shown.at(1), before);
  EXPECT_EQ(instrument->network.at("CALC:PAR:COUN"), "1");
}

TEST_F(Siglent, AChangeOfTheModePutsBothTracesBackFirst) {
  instrument->mode = "VNA";
  instrument->of("CALC:PAR:COUN") = "2";
  instrument->shown = {{1, {"S21", "SMIT"}}, {2, {"S11", "MLOG"}}};
  auto const before = instrument->shown;
  open();
  measure();
  EXPECT_NE(instrument->shown, before);
  EXPECT_EQ(write("mode", "analyzer"s).outcome, Outcome::applied);
  EXPECT_EQ(instrument->shown, before);
}

TEST_F(Siglent, NothingIsPutBackAfterAPresetOrAModeSetOnTheFrontPanel) {
  for(bool const presets : {true, false}) {
    instrument->mode = "VNA";
    open();
    measure();
    if(presets) {
      ASSERT_TRUE(device->run("preset", {}, sink).has_value());
    } else {
      instrument->mode = "SA";
      ASSERT_TRUE(device->read({}, sink).has_value());
    }
    instrument->sent.clear();
    device.reset();
    EXPECT_TRUE(std::ranges::none_of(instrument->sent, [](auto const &line) { return line.starts_with("CALC:"); })) << presets;
  }
}

TEST_F(Siglent, OneParameterLeavesTheSecondTraceAlone) {
  instrument->mode = "VNA";
  open();
  write("s_parameters.select", "s21"s);
  auto const frame = measure();
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "s21");
  EXPECT_EQ(instrument->network.at("CALC:PAR:COUN"), "1");
  write("s_parameters.select", "s11_s21"s);
  EXPECT_EQ(measure().channels.size(), 2U);
}

} // namespace
