#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "esr_parse.hpp"
#include "fake_esr.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/plugins/esr/esr_device.hpp"
#include "rfbench/test_support/quiet_host.hpp"

namespace {

using namespace rfbench::device;
using namespace rfbench::plugins::esr;
using namespace std::chrono_literals;
using namespace std::string_literals;
using rfbench::esr_fake::Instrument;
using SteadyTime = std::chrono::steady_clock::time_point;

/** Stops an acquire when the test has seen what it waits for, at the latest after 30 s. */
class TestSink final : public Sink {
public:
  std::vector<Frame> frames;
  Values told;
  int schemas = 0;
  double part = 0;
  StopReason reason = StopReason::pause;
  std::function<bool(TestSink const &)> done = [](TestSink const &) { return false; };

  void report(double fraction, [[maybe_unused]] std::string_view note) override { part = fraction; }
  void busy_until([[maybe_unused]] SteadyTime expected_end, [[maybe_unused]] std::string_view note) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override {
    return done(*this) || std::chrono::steady_clock::now() > deadline ? reason : StopReason::none;
  }
  void frame(Frame frame) override { frames.push_back(std::move(frame)); }
  void changed(Values values, [[maybe_unused]] std::uint64_t settings_sequence) override { told.append_range(std::move(values)); }
  void schema_changed() override { ++schemas; }

  [[nodiscard]] Frame const *last_of(std::string_view stream) const {
    auto const found = std::ranges::find_last(frames, stream, &Frame::stream);
    return found.empty() ? nullptr : &found.front();
  }

private:
  SteadyTime deadline = std::chrono::steady_clock::now() + 30s;
};

std::vector<double> points_of(Frame const &frame) { return std::get<std::vector<double>>(frame.x.points); }
std::vector<float> levels_of(Frame const &frame, std::size_t channel) { return std::get<std::vector<float>>(frame.channels.at(channel).data); }

class Esr : public ::testing::Test {
protected:
  std::shared_ptr<Instrument> instrument = std::make_shared<Instrument>();
  rfbench::test_support::QuietHost host{{}};
  TestSink sink;
  std::unique_ptr<Device> device;

  /** No test makes the plugin send a command of the "never send" list. */
  void TearDown() override {
    constexpr std::array<std::string_view, 14> never{"SYST:SHUT", "SYST:REB", "SYST:FIRM", "SYST:PASS", "SYST:COMM", "SYST:LXI",     "SYST:IDEN",
                                                     "SYST:LANG", "CAL:",     "*CAL",      "MMEM",      "DIAG",      "INP:ATT:PROT", "CAL "};
    for(auto const &line : instrument->sent) {
      for(auto const part : std::views::split(line, std::string_view{";"})) {
        std::string_view command{part.begin(), part.end()};
        command.remove_prefix(command.starts_with(':') ? 1 : 0);
        bool const query = command.starts_with("MMEM") && command.contains('?');
        EXPECT_TRUE(query || std::ranges::none_of(never, [command](std::string_view start) { return command.starts_with(start); })) << line;
      }
    }
  }

  void open() {
    EsrOptions options;
    options.poll_interval = 1ms;
    options.reading_interval = 5ms;
    options.reply_limit = 20s;
    options.refusal_wait = 5ms;
    options.status_interval = 50ms;
    auto opened = open_esr(std::make_unique<rfbench::esr_fake::Stream>(instrument), host, sink, options);
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device = std::move(opened.value());
  }

  void two_ranges() {
    instrument->receiver["SCAN:RANG:COUN"] = "2";
    instrument->receiver["SCAN1:STEP"] = "9950000"; // 150 kHz, 10.1 MHz, 20.05 MHz, 30 MHz
    instrument->receiver["SCAN2:STAR"] = "30000000";
    instrument->receiver["SCAN2:STOP"] = "50000000";
    instrument->receiver["SCAN2:STEP"] = "10000000";
  }

  WriteResult write(Id const &id, Value value) {
    auto const report = device->write({{id, std::move(value)}}, sink);
    EXPECT_TRUE(report.has_value());
    return report.has_value() ? report->results.front() : WriteResult{};
  }

  Value read(Id const &id) {
    auto const values = device->read({id}, sink);
    EXPECT_TRUE(values.has_value()) << id;
    return values.has_value() ? values->front().second : Value{};
  }

  Frame measure(std::string_view stream) {
    EXPECT_TRUE(device->run("single_sweep", {}, sink).has_value());
    return watch(stream);
  }

  /** The progress of a measurement that does not end, and the seconds since its start. */
  std::pair<double, double> progress(Id const &action) {
    auto const start = std::chrono::steady_clock::now();
    auto const elapsed_s = [start] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
    sink.part = 0;
    sink.done = [elapsed_s](TestSink const &seen) { return seen.part > 0 && elapsed_s() > 0.1; };
    auto const run = device->run(action, {}, sink);
    if(run.has_value()) {
      EXPECT_TRUE(device->acquire(sink).has_value());
    }
    return {sink.part, elapsed_s()};
  }

  Frame watch(std::string_view stream) {
    sink.frames.clear();
    sink.done = [stream](TestSink const &seen) { return seen.last_of(stream) != nullptr; };
    auto const ended = device->acquire(sink);
    EXPECT_TRUE(ended.has_value()) << (ended.has_value() ? "" : ended.error().message);
    Frame const *const last = sink.last_of(stream);
    EXPECT_NE(last, nullptr) << "no frame of " << stream;
    return last == nullptr ? Frame{} : *last;
  }
};

TEST(EsrReplies, TheModelGivesTheHighestFrequency) {
  EXPECT_EQ(parse_esr_identity("Rohde&Schwarz,ESR-7,101234/007,2.28").value().max_frequency_hz, 7e9);
  EXPECT_EQ(parse_esr_identity("Rohde&Schwarz,ESRP3,101234/003,2.17").value().model, "ESRP3");
  EXPECT_EQ(parse_esr_identity("Rohde&Schwarz,ESCI,100000/003,4.42").error().code, Code::unsupported);
  EXPECT_FALSE(parse_esr_identity("my receiver").has_value());
}

TEST(EsrReplies, ABlockIsReadOnlyWhole) {
  std::string const block = "#18"s + std::string("\0\0\x80\x3f\0\0\0\xc0", 8);
  EXPECT_EQ(parse_esr_block(block).value(), (std::vector<float>{1, -2}));
  EXPECT_EQ(parse_esr_block(block + "\n").value().size(), 2U);
  for(auto const &wrong : {block.substr(0, 9), "#0"s, "#1"s, "18"s, "#13abc"s, "#1x"s, ""s}) {
    EXPECT_FALSE(parse_esr_block(wrong).has_value()) << wrong;
  }
}

TEST_F(Esr, OpensWithoutChangingTheInstrument) {
  auto const before = instrument->receiver;
  open();
  EXPECT_EQ(instrument->receiver, before);
  EXPECT_EQ(std::get<std::string>(read("mode")), "receiver");
  EXPECT_EQ(std::get<double>(read("receiver.frequency")), 1e6);
  EXPECT_EQ(std::get<std::string>(read("unit.power")), "dBµV");
  EXPECT_EQ(std::get<double>(read("ref_level")), 100);
}

TEST_F(Esr, AReplyMayHoldAnyBytes) {
  instrument->receiver["CALC:UNIT:POW"] = "DB\xB5V";
  open();
  EXPECT_NE(find_parameter(device->schema().parameters, "unit.power"), nullptr);
}

TEST_F(Esr, AnEmptyReplyToTheEndsOfTheScanIsAnError) {
  instrument->receiver["FREQ:STAR"] = instrument->receiver["FREQ:STOP"] = "";
  auto const opened = open_esr(std::make_unique<rfbench::esr_fake::Stream>(instrument), host, sink, {});
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, Code::device_error);
}

TEST_F(Esr, RefusesAnInstrumentInAnotherMode) {
  instrument->mode = "RTIM";
  auto const opened = open_esr(std::make_unique<rfbench::esr_fake::Stream>(instrument), host, sink, {});
  ASSERT_FALSE(opened.has_value());
  EXPECT_TRUE(opened.error().message.contains("RTIM"));
}

TEST_F(Esr, AScanHasThePointWhereTwoRangesMeetOnce) {
  two_ranges();
  open();
  auto const frame = measure("scan");
  EXPECT_EQ(points_of(frame), (std::vector<double>{150e3, 10.1e6, 20.05e6, 30e6, 40e6, 50e6}));
  EXPECT_EQ(levels_of(frame, 0), (std::vector<float>{1000, 1001, 1002, 1003, 1005, 1006}));
  EXPECT_EQ(frame.channels.front().unit, "dBµV");
  EXPECT_TRUE(frame.overload);
  EXPECT_TRUE(frame.uncalibrated);
}

TEST_F(Esr, AScanCarriesEveryTraceThatIsOn) {
  two_ranges();
  open();
  write("trace[3].enabled", true);
  auto const frame = measure("scan");
  ASSERT_EQ(frame.channels.size(), 2U);
  EXPECT_EQ(frame.channels[1].id, "trace[3]");
  EXPECT_EQ(levels_of(frame, 1).front(), 3000);
}

TEST_F(Esr, AScanWithOtherPointsThanItsRangesAsksForThem) {
  two_ranges();
  instrument->points = 11;
  open();
  EXPECT_EQ(points_of(measure("scan")).size(), 11U);
  EXPECT_EQ(points_of(measure("scan")).size(), 11U);
  EXPECT_EQ(instrument->count_of("FORM ASC;:TRAC:X? TRACE1"), 1U);
}

TEST_F(Esr, AScanWithoutKnownPointsFailsInsteadOfGuessing) {
  two_ranges();
  instrument->points = 11;
  instrument->answers_x = false;
  open();
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  auto const ended = device->acquire(sink);
  ASSERT_FALSE(ended.has_value());
  EXPECT_TRUE(ended.error().message.contains("11 points")) << ended.error().message;
  EXPECT_EQ(sink.last_of("scan"), nullptr);
}

TEST_F(Esr, WithoutRangesTheScanGoesFromStartToStop) {
  instrument->answers_x = false;
  open();
  auto const points = points_of(measure("scan"));
  ASSERT_EQ(points.size(), 1001U);
  EXPECT_DOUBLE_EQ(points.front(), 150e3);
  EXPECT_DOUBLE_EQ(points.back(), 30e6);
  EXPECT_EQ(std::get<Table>(read("scan.ranges")).rows.at(0).at(2), Scalar{3000.0});
}

TEST_F(Esr, ReadingsAreNamedInTheOrderTheInstrumentSendsThem) {
  instrument->receiver["DET:REC"] = "AVER,QPE,POS";
  open();
  EXPECT_EQ(std::get<std::string>(read("level[1].detector")), "peak");
  EXPECT_EQ(std::get<std::string>(read("level[3].detector")), "average");
  auto const frame = watch("level");
  ASSERT_EQ(frame.channels.size(), 3U);
  EXPECT_EQ(levels_of(frame, 2).front(), 58);
}

TEST_F(Esr, TwoReadingsCannotHaveTheSameDetector) {
  open();
  EXPECT_EQ(write("level[2].detector", "quasi_peak"s).outcome, Outcome::coerced); // it moves before the average
  EXPECT_EQ(instrument->receiver["DET:REC"], "AVER,QPE");
  EXPECT_EQ(write("level[3].detector", "average"s).outcome, Outcome::rejected);
  EXPECT_EQ(write("level[2].detector", "off"s).outcome, Outcome::applied);
  EXPECT_EQ(instrument->receiver["DET:REC"], "QPE");
}

TEST_F(Esr, RangesAreWrittenWithTheirInput) {
  open();
  auto table = std::get<Table>(read("scan.ranges"));
  ASSERT_EQ(table.rows.size(), 1U);
  table.rows = {{30e6, 1e9, 60e3, 120e3, 0.01, "20"s, "auto"s, "2"s}, {150e3, 30e6, 4e3, 9e3, 0.001, "auto"s, "on"s, "1"s}};
  EXPECT_NE(write("scan.ranges", table).outcome, Outcome::rejected);
  auto &held = instrument->receiver;
  EXPECT_EQ(held["SCAN:RANG:COUN"], "2");
  EXPECT_EQ(held["SCAN1:STAR"], "150000");
  EXPECT_EQ(held["SCAN1:INP:ATT:AUTO"], "1");
  EXPECT_EQ(held["SCAN1:INP:GAIN"], "1");
  EXPECT_EQ(held["SCAN2:BAND:RES"], "120000");
  EXPECT_EQ(held["SCAN2:INP:ATT"], "20");
  EXPECT_EQ(held["SCAN2:INP:GAIN:AUTO"], "1");
  EXPECT_EQ(held["SCAN2:INP:TYPE"], "INPUT2");
  EXPECT_EQ(std::get<std::string>(std::get<Table>(read("scan.ranges")).rows.at(1).at(5)), "20");
  EXPECT_EQ(std::get<std::string>(std::get<Table>(read("scan.ranges")).rows.at(0).at(5)), "auto");
}

TEST_F(Esr, PeaksAreSearchedWrittenAndMeasured) {
  open();
  ASSERT_TRUE(device->run("peak_search", {}, sink).has_value());
  EXPECT_EQ(std::get<Table>(read("scan.peaks")).rows.size(), 2U);
  EXPECT_EQ(write("scan.peaks", Table{.columns = {"frequency", "trace", "level"}, .rows = {{5e6, std::int64_t{1}, 0.0}, {7e6, std::int64_t{1}, 0.0}}})
                .outcome,
            Outcome::coerced);
  ASSERT_TRUE(device->run("final_measurement", {}, sink).has_value());
  auto const results = std::get<Table>(read("scan.final"));
  ASSERT_EQ(results.rows.size(), 2U);
  EXPECT_EQ(results.rows[1], (std::vector<Scalar>{7e6, std::int64_t{1}, "Quasi-peak"s, 51.0}));
  sink.done = [](TestSink const &seen) { return find_value(seen.told, "scan.final") != nullptr; };
  EXPECT_TRUE(device->acquire(sink).has_value());
  EXPECT_NE(find_value(sink.told, "scan.final"), nullptr);
}

TEST_F(Esr, AFinalMeasurementIsCancelledOnTheInstrumentToo) {
  instrument->measurement = 1h;
  open();
  EXPECT_FALSE(device->run("final_measurement", {}, sink).has_value()) << "an empty list";
  ASSERT_TRUE(device->run("peak_search", {}, sink).has_value());
  sink.reason = StopReason::cancel;
  sink.done = [this](TestSink const &) { return instrument->count_of("*ESR?") > 0; };
  auto const ended = device->run("final_measurement", {}, sink);
  ASSERT_FALSE(ended.has_value());
  EXPECT_EQ(ended.error().code, Code::cancelled);
  EXPECT_EQ(instrument->sent.back(), "ABOR");
}

TEST_F(Esr, WhatTheInstrumentDoesNotAnswerIsNotOffered) {
  instrument->lacks = {"INP:TYPE", "SCAN1:INP:TYPE", "DEM"};
  open();
  auto const schema = device->schema();
  EXPECT_EQ(find_parameter(schema.parameters, "receiver.input"), nullptr);
  EXPECT_EQ(find_parameter(schema.parameters, "receiver.demodulation"), nullptr);
  EXPECT_FALSE(std::ranges::contains(find_parameter(schema.parameters, "scan.ranges")->columns, "input"s));
  EXPECT_NE(find_parameter(schema.parameters, "receiver.preamp"), nullptr);
}

TEST_F(Esr, TimeDomainScansNeedTheirOption) {
  instrument->options = "B29";
  open();
  auto const schema = device->schema();
  EXPECT_FALSE(std::ranges::contains(find_parameter(schema.parameters, "scan.method")->choices, "time_domain"s, &Choice::id));
}

TEST_F(Esr, ARefusedSettingIsRejectedWithTheReasonOfTheInstrument) {
  open();
  instrument->refuses = {"INP:COUP"};
  auto const refused = write("input.coupling", "dc"s);
  EXPECT_EQ(refused.outcome, Outcome::rejected);
  EXPECT_TRUE(refused.message.contains("Settings conflict")) << refused.message;
  EXPECT_EQ(std::get<std::string>(refused.value), "ac");
}

TEST_F(Esr, ANumberIsClampedToItsRange) {
  open();
  EXPECT_EQ(write("receiver.attenuation", 500.0).outcome, Outcome::coerced);
  EXPECT_EQ(instrument->receiver["INP:ATT"], "75");
  EXPECT_EQ(instrument->receiver["INP:ATT:AUTO"], "0");
}

TEST_F(Esr, AQueryThatStopsAnsweringDoesNotFailTheNextCommand) {
  open();
  instrument->lacks = {"INP:COUP"};
  EXPECT_TRUE(device->read({}, sink).has_value());
  EXPECT_EQ(find_parameter(device->schema().parameters, "input.coupling"), nullptr);
  EXPECT_EQ(write("receiver.time", 0.01).outcome, Outcome::applied);
}

TEST_F(Esr, ARefusedQueryIsNotWaitedFor) {
  instrument->lacks = {"INP:COUP"};
  auto const start = std::chrono::steady_clock::now();
  open(); // the lists of peaks are empty and refused too
  EXPECT_LT(std::chrono::steady_clock::now() - start, 10s);
}

TEST_F(Esr, ASlowReplyIsNotTakenForARefusal) {
  open();
  instrument->silent_reads = 3;
  EXPECT_TRUE(device->read({}, sink).has_value());
  EXPECT_EQ(write("receiver.time", 0.01).outcome, Outcome::applied);
}

TEST_F(Esr, ThePeakListIsReadWhenTheReceiverComesBack) {
  instrument->mode = "SAN";
  instrument->peak_list = {1e6};
  open();
  EXPECT_EQ(write("mode", "receiver"s).outcome, Outcome::applied);
  EXPECT_EQ(std::get<Table>(read("scan.peaks")).rows.size(), 1U);
}

TEST_F(Esr, ChangesModeAndMeasuresASpectrum) {
  open();
  EXPECT_EQ(write("mode", "analyzer"s).outcome, Outcome::applied);
  EXPECT_EQ(instrument->mode, "SAN");
  write("sweep.center", 1e9);
  write("sweep.span", 1e8);
  auto const frame = measure("spectrum");
  auto const grid = std::get<Grid>(frame.x.points);
  EXPECT_EQ(grid.start, 950e6);
  EXPECT_EQ(grid.stop, 1050e6);
  EXPECT_EQ(grid.count, 691U);
  EXPECT_EQ(frame.channels.front().unit, "dBm");
  write("sweep.span", 0.0);
  auto const flat = measure("spectrum");
  EXPECT_EQ(flat.x.unit, "s");
  EXPECT_EQ(std::get<Grid>(flat.x.points).stop, 0.0025);
}

TEST_F(Esr, TheTriggerLevelFollowsTheSource) {
  instrument->mode = "SAN";
  open();
  EXPECT_EQ(find_parameter(device->schema().parameters, "trigger.level"), nullptr);
  write("trigger.source", "video"s);
  EXPECT_EQ(find_parameter(device->schema().parameters, "trigger.level")->unit, "%");
  write("trigger.source", "external"s);
  EXPECT_EQ(find_parameter(device->schema().parameters, "trigger.level")->unit, "V");
  EXPECT_EQ(std::get<double>(read("trigger.level")), 1.4);
}

TEST_F(Esr, ASettingChangedOnTheFrontPanelIsTold) {
  open();
  instrument->receiver["FREQ:CENT"] = "5000000";
  sink.done = [](TestSink const &seen) { return find_value(seen.told, "receiver.frequency") != nullptr; };
  EXPECT_TRUE(device->acquire(sink).has_value());
  Value const *const told = find_value(sink.told, "receiver.frequency");
  ASSERT_NE(told, nullptr);
  EXPECT_EQ(std::get<double>(*told), 5e6);
  instrument->mode = "SAN";
  sink.done = [](TestSink const &seen) { return seen.schemas > 0; };
  EXPECT_TRUE(device->acquire(sink).has_value());
  EXPECT_EQ(sink.schemas, 1);
}

TEST_F(Esr, TheProgressFollowsTheExpectedTime) {
  two_ranges();
  instrument->receiver["SCAN1:TIME"] = "2"; // at 4 points
  instrument->measurement = 1h;
  open();
  auto const [scanned, scan_s] = progress("single_sweep");
  EXPECT_GT(scanned, 0);
  EXPECT_LE(scanned, scan_s / 8);
  ASSERT_TRUE(device->run("peak_search", {}, sink).has_value());
  write("final.time", 4.0);
  sink.reason = StopReason::cancel;
  auto const [finished, final_s] = progress("final_measurement"); // of two peaks
  EXPECT_GT(finished, 0);
  EXPECT_LE(finished, final_s / 8);
}

TEST_F(Esr, ASpectrumThatTakesLongerThanItsSweepTimeIsAlmostDone) {
  instrument->mode = "SAN";
  instrument->measurement = 1h;
  open();
  EXPECT_EQ(progress("single_sweep").first, 0.99);
}

TEST_F(Esr, ACloseOrAPresetEndsTheRunningScan) {
  instrument->measurement = 1h;
  open();
  progress("single_sweep");
  ASSERT_TRUE(device->run("preset", {}, sink).has_value());
  EXPECT_EQ(instrument->count_of("ABOR"), 1U);
  progress("single_sweep");
  device.reset();
  EXPECT_EQ(instrument->count_of("ABOR"), 2U);
}

TEST_F(Esr, AReferenceLevelMovesTheBottomOfTheScreen) {
  open();
  EXPECT_EQ(write("ref_level", 120.0).outcome, Outcome::applied);
  EXPECT_EQ(instrument->receiver["DISP:TRAC:Y:BOTT"], "20");
}

TEST_F(Esr, ALineEndAsTheLastByteOfATraceDoesNotCutIt) {
  instrument->level = [](int, std::size_t) { return static_cast<double>(std::bit_cast<float>(0x0a0a0a0aU)); };
  open();
  EXPECT_EQ(levels_of(measure("scan"), 0).size(), 1001U);
  EXPECT_EQ(std::get<double>(read("ref_level")), 100);
}

TEST_F(Esr, ATriggerAndItsLevelCanBeWrittenAtOnce) {
  instrument->mode = "SAN";
  open();
  auto const report = device->write({{"trigger.source", "external"s}, {"trigger.level", 2.0}}, sink);
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(report->results.at(1).outcome, Outcome::applied) << report->results.at(1).message;
}

TEST_F(Esr, ASettingWrittenDuringASingleScanStartsItAgain) {
  two_ranges();
  instrument->measurement = 1h;
  open();
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  sink.done = [this](TestSink const &) { return instrument->count_of("*ESR?") > 0; };
  EXPECT_TRUE(device->acquire(sink).has_value());
  instrument->measurement = 1ms;
  EXPECT_EQ(write("detector", "average"s).outcome, Outcome::applied);
  EXPECT_EQ(instrument->count_of("ABOR"), 1U);
  EXPECT_EQ(std::get<std::string>(*find_value(watch("scan").provenance, "detector")), "average");
}

TEST_F(Esr, LeavesTheInstrumentMeasuringAsItWas) {
  open();
  EXPECT_EQ(write("continuous", true).outcome, Outcome::applied);
  watch("scan");
  EXPECT_EQ(instrument->receiver["INIT2:CONT"], "0");
  device.reset();
  EXPECT_EQ(instrument->receiver["INIT2:CONT"], "1");
}

TEST_F(Esr, LeavesAnInstrumentThatStoodStillStopped) {
  instrument->receiver["INIT2:CONT"] = "0";
  open();
  measure("scan");
  device.reset();
  EXPECT_EQ(instrument->receiver["INIT2:CONT"], "0");
}

TEST_F(Esr, TheSchemaAfterAPresetIsOfTheModeItLeadsTo) {
  instrument->mode = "SAN";
  open();
  ASSERT_TRUE(device->run("preset", {}, sink).has_value());
  EXPECT_NE(find_parameter(device->schema().parameters, "receiver.frequency"), nullptr);
}

TEST_F(Esr, APresetIsToldWithTheModeItLeadsTo) {
  instrument->mode = "SAN";
  open();
  ASSERT_TRUE(device->run("preset", {}, sink).has_value());
  sink.done = [](TestSink const &seen) { return seen.schemas > 0; };
  EXPECT_TRUE(device->acquire(sink).has_value());
  EXPECT_EQ(std::get<std::string>(*find_value(sink.told, "mode")), "receiver");
}

TEST_F(Esr, TheReadingsGoOnWithADetectorSwitchedOnAtThePanel) {
  open();
  EXPECT_EQ(watch("level").channels.size(), 1U);
  instrument->receiver["DET:REC"] = "AVER,QPE";
  sink.frames.clear();
  sink.done = [](TestSink const &seen) { return seen.last_of("level") != nullptr && seen.last_of("level")->channels.size() == 2; };
  EXPECT_TRUE(device->acquire(sink).has_value());
  ASSERT_NE(sink.last_of("level"), nullptr);
  EXPECT_EQ(sink.last_of("level")->channels.size(), 2U);
}

TEST_F(Esr, ARangeAndAReferenceLevelWrittenAtOnceGiveThatLevel) {
  open();
  for(Values const &changes : {Values{{"display.range", 50.0}, {"ref_level", 0.0}}, Values{{"ref_level", 10.0}, {"display.range", 80.0}}}) {
    auto const report = device->write(changes, sink);
    ASSERT_TRUE(report.has_value());
    for(auto const &result : report->results) {
      EXPECT_EQ(result.outcome, Outcome::applied) << result.id;
    }
  }
  EXPECT_EQ(instrument->receiver["DISP:TRAC:Y:BOTT"], "-70");
}

TEST_F(Esr, AReceiverSettingWrittenDuringAScanWithoutRangesStartsItAgain) {
  instrument->measurement = 1h;
  open();
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  sink.done = [](TestSink const &seen) { return seen.part > 0; };
  EXPECT_TRUE(device->acquire(sink).has_value());
  write("receiver.rbw", 120e3);
  EXPECT_EQ(instrument->count_of("ABOR"), 1U);
  instrument->measurement = 1ms;
  EXPECT_EQ(watch("scan").provenance.empty(), false);
}

TEST_F(Esr, AWindowTurnedAtThePanelIsNotPutOnTheOldAxis) {
  instrument->mode = "SAN";
  open();
  instrument->analyzer["FREQ:STAR"] = "1000000000";
  auto const frame = measure("spectrum");
  EXPECT_EQ(std::get<Grid>(frame.x.points).start, 1e9);
}

TEST_F(Esr, AModeChangedAtThePanelAndReadEndsTheRunningScan) {
  instrument->measurement = 1h;
  open();
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  sink.done = [](TestSink const &seen) { return seen.part > 0; };
  EXPECT_TRUE(device->acquire(sink).has_value());
  instrument->mode = "SAN";
  EXPECT_TRUE(device->read({}, sink).has_value());
  EXPECT_EQ(instrument->count_of("ABOR"), 1U);
  instrument->measurement = 1ms;
  auto const frame = watch("spectrum"); // the single scan starts again
  EXPECT_EQ(frame.stream, "spectrum");
}

TEST_F(Esr, AWindowTurnedAtThePanelEndsARunningSweep) {
  instrument->mode = "SAN";
  instrument->measurement = 1h;
  open();
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  instrument->analyzer["FREQ:STAR"] = "1000000000";
  sink.done = [this](TestSink const &) { return instrument->count_of("ABOR") > 0; };
  EXPECT_TRUE(device->acquire(sink).has_value());
  EXPECT_EQ(instrument->count_of("ABOR"), 1U);
}

TEST_F(Esr, ARefreshReadsAPeakListMadeAtThePanel) {
  open();
  instrument->peak_list = {2e6};
  auto const values = device->read({}, sink);
  ASSERT_TRUE(values.has_value());
  EXPECT_EQ(std::get<Table>(*find_value(*values, "scan.peaks")).rows.size(), 1U);
  EXPECT_EQ(std::get<Table>(read("scan.peaks")).rows.size(), 1U);
}

TEST_F(Esr, AnotherLevelUnitReadsThePeakListAgain) {
  open();
  instrument->peak_list = {2e6};
  auto const before = instrument->count_of("FORM ASC;:TRAC? PLIST1");
  write("unit.power", "dBm"s);
  EXPECT_EQ(instrument->count_of("FORM ASC;:TRAC? PLIST1"), before + 1);
}

TEST_F(Esr, AModeHalfReadFailsTheCallAndNoMore) {
  open();
  instrument->mode = "SAN";
  ASSERT_TRUE(device->read({}, sink).has_value());
  instrument->mode = "REC";
  instrument->receiver["FREQ:CENT"] = "much";
  EXPECT_FALSE(device->read({}, sink).has_value());
  EXPECT_NO_THROW(write("continuous", false));
}

TEST_F(Esr, WithoutRangesNoRangeIsAsked) {
  open();
  EXPECT_EQ(instrument->count_of("SCAN1:STAR?"), 0U);
}

TEST_F(Esr, ARangeColumnWithoutAutomaticIsNotSentIt) {
  two_ranges();
  instrument->lacks = {"SCAN1:INP:ATT:AUTO", "SCAN2:INP:ATT:AUTO"};
  open();
  auto const table = std::get<Table>(read("scan.ranges"));
  EXPECT_NE(write("scan.ranges", table).outcome, Outcome::rejected);
}

TEST_F(Esr, ARangeCellThatIsNoNumberIsAnError) {
  two_ranges();
  instrument->receiver["SCAN2:STEP"] = "";
  auto const opened = open_esr(std::make_unique<rfbench::esr_fake::Stream>(instrument), host, sink, {});
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, Code::device_error);
}

TEST_F(Esr, ACancelEndsTheWaitForAReply) {
  open();
  instrument->silent_reads = 1'000'000;
  sink.reason = StopReason::cancel;
  sink.done = [](TestSink const &) { return true; };
  auto const start = std::chrono::steady_clock::now();
  EXPECT_FALSE(device->read({}, sink).has_value());
  EXPECT_LT(std::chrono::steady_clock::now() - start, 10s);
  instrument->silent_reads = 0;
}

TEST_F(Esr, ABlockLongerThanAnyScanIsRefusedAtItsHeader) {
  instrument->block_header = "#9999999999";
  open();
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  auto const ended = device->acquire(sink);
  ASSERT_FALSE(ended.has_value());
  EXPECT_TRUE(ended.error().message.contains("too long")) << ended.error().message;
}

TEST_F(Esr, ARefusedQueryOrCommandDuringAScanDoesNotEndIt) {
  two_ranges();
  instrument->measurement = 200ms;
  instrument->refuses.insert("SYST:SPE:VOL");
  open();
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  sink.done = [this](TestSink const &) { return instrument->count_of("*ESR?") > 0; };
  EXPECT_TRUE(device->acquire(sink).has_value());
  EXPECT_TRUE(device->read({}, sink).has_value()); // the lists of a search not made are refused
  EXPECT_EQ(write("receiver.volume", 0.2).outcome, Outcome::rejected);
  EXPECT_EQ(levels_of(watch("scan"), 0).size(), 6U);
  EXPECT_EQ(instrument->count_of("ABOR"), 0U);
}

TEST_F(Esr, AUnitTurnedAtThePanelDuringAScanGivesNoFrameWithTheOldLabel) {
  open();
  instrument->on_command = [this](std::string_view command) {
    if(command == "INIT2") {
      instrument->receiver["CALC:UNIT:POW"] = "DBM";
    }
  };
  EXPECT_EQ(measure("scan").channels.at(0).unit, "dBm");
}

TEST_F(Esr, AUnitTurnedAtThePanelDuringAReadingGivesNoFrameWithTheOldLabel) {
  open();
  write("continuous", false);
  instrument->on_command = [this](std::string_view command) {
    if(command == "TRAC? SINGLE") {
      instrument->receiver["CALC:UNIT:POW"] = "DBM";
    }
  };
  EXPECT_EQ(watch("level").channels.at(0).unit, "dBm");
}

TEST_F(Esr, AReadingSaysOverloadAndWithWhatItWasTaken) {
  open();
  write("continuous", false);
  auto const frame = watch("level");
  EXPECT_TRUE(frame.overload);
  EXPECT_TRUE(frame.uncalibrated);
  EXPECT_NE(find_value(frame.provenance, "level[1].detector"), nullptr);
}

TEST_F(Esr, AnErrorDuringAMeasurementAbortsIt) {
  instrument->measurement = 1h;
  open();
  ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
  sink.done = [](TestSink const &seen) { return seen.part > 0; };
  EXPECT_TRUE(device->acquire(sink).has_value());
  instrument->mode = "RTIM";
  sink.done = [](TestSink const &) { return false; };
  EXPECT_FALSE(device->acquire(sink).has_value());
  EXPECT_EQ(instrument->count_of("ABOR"), 1U);
}

TEST_F(Esr, APairOfAWriteSendsTheSameCommandsInEitherOrder) {
  std::string mode = "SAN";
  auto const commands = [this, &mode](Values const &before, Values const &pair) {
    device.reset();
    instrument = std::make_shared<Instrument>();
    instrument->mode = mode;
    open();
    for(auto const &[id, value] : before) {
      write(id, value);
    }
    instrument->sent.clear();
    auto const report = device->write(pair, sink);
    EXPECT_TRUE(report.has_value());
    for(auto const &result : report.has_value() ? report->results : std::vector<WriteResult>{}) {
      EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
    }
    std::vector<std::string> sent;
    std::ranges::copy_if(instrument->sent, std::back_inserter(sent), [](std::string const &line) { return !line.contains('?'); });
    return sent;
  };
  auto const either = [&](Values const &before, Values const &pair, std::vector<std::string> const &expected) {
    auto const forward = commands(before, pair);
    EXPECT_EQ(forward, commands(before, {pair[1], pair[0]})) << pair[0].first << " and " << pair[1].first;
    if(!expected.empty()) {
      EXPECT_EQ(forward, expected) << pair[0].first << " and " << pair[1].first;
    }
  };
  either({}, {{"trigger.level", 2.0}, {"trigger.source", "external"s}}, {});
  either({}, {{"trace[3].mode", "average"s}, {"trace[3].enabled", true}}, {});
  mode = "REC"; // the peaks belong to the receiver
  either({}, {{"peaks.subranges", std::int64_t{5}}, {"peaks.method", "subranges"s}}, {});
  mode = "SAN";
  either({}, {{"rbw", 9000.0}, {"rbw.filter", "cispr"s}}, {});
}

} // namespace
