#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <deque>
#include <initializer_list>
#include <map>
#include <memory>
#include <numbers>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "fsh_parse.hpp"
#include "fsh_session.hpp"

#include "rfbench/plugins/fsh/fsh_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::fsh;
using namespace std::chrono_literals;
using namespace rfbench::fsh_test;

// As hw_fsh_network.cpp makes it: the tracking generator at -20 dBm.
Values standard_nan_write() {
  return {{Id{"sweep.start"}, Value{950e6}},
          {Id{"sweep.stop"}, Value{1.05e9}},
          {Id{"if_bandwidth"}, Value{10e3}},
          {Id{"s_parameters.select"}, Value{std::string{"transmission"}}},
          {Id{"generator.level"}, Value{-20.0}}};
}

// As nan_acquire.cpp spells it.
constexpr float deg_to_rad = std::numbers::pi_v<float> / 180.0F;

// `nth` counts from 1; without the newline, empty when there is none.
std::string reply_after_nth_write(SpyLog const &log, std::string const &command, int nth) {
  int seen = 0;
  std::vector<Entry> const entries = log.entries();
  for(std::size_t index = 0; index < entries.size(); ++index) {
    if(!entries[index].write || entries[index].data != command || ++seen != nth) {
      continue;
    }
    for(auto reply = index + 1; reply < entries.size(); ++reply) {
      if(!entries[reply].write) {
        auto data = entries[reply].data;
        if(!data.empty() && data.back() == '\n') {
          data.pop_back();
        }
        return data;
      }
    }
  }
  return {};
}

// The `INST?` check, `INST NAN`, the polls until the new mode answers, `*CLS` and the mode's settings query.
TEST(Fsh, AnFshModeSwitchEntersTheNetworkAnalyzer) {
  Session session{"AFshSwitchesToTheNetworkAnalyzerAndBack"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const mark = session.log().size();
  auto const report = session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_TRUE(report.schema_changed);
  EXPECT_EQ(report.settings_sequence, 2U) << "the switch raises the sequence by one, from its 1 at the open";
  auto const sent = session.log().writes_from(mark);
  ASSERT_EQ(sent.size(), 8U);
  EXPECT_EQ(sent[0], "INST?\n") << "the write asks the mode first";
  EXPECT_EQ(sent[1], "INST NAN\n");
  EXPECT_TRUE(std::all_of(sent.begin() + 2, sent.end() - 2, [](auto const &written) { return written == "INST?\n"; }))
      << "the polls run until the new mode answers";
  EXPECT_EQ(sent[sent.size() - 2], "*CLS\n");
  EXPECT_EQ(sent.back(), nan_settings_query_text) << "the write re-reads the new mode's settings";
  EXPECT_EQ(session.sink().busy_count(), 1U);
  EXPECT_EQ(session.sink().busy_notes(), (std::vector<std::string>{"switching to the network analyzer"}));
  EXPECT_GE(session.sink().not_busy_count(), 1U);
  auto const values = session.read({});
  for(char const *id : {"mode", "sweep.start", "sweep.stop", "sweep.points", "if_bandwidth", "s_parameters.select", "generator.level",
                        "calibration.active", "continuous", "options", "power_source", "battery_percent"}) {
    EXPECT_NE(find(values, id), nullptr) << "the read of every id holds no " << id;
  }
  for(char const *id : {"rbw", "ref_level", "unit.power", "detector", "trigger.source", "sweep.center", "sweep.span", "freq.offset",
                        "correction.transducer[1].select", "gps.receiver", "position.fix"}) {
    EXPECT_EQ(find(values, id), nullptr) << "the NAN schema carries no " << id;
  }
  EXPECT_EQ(std::get<std::string>(*find(values, "mode")), "network_analyzer");
  auto const back = session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;
  EXPECT_TRUE(back.schema_changed);
  auto const &schema = session.device().schema();
  EXPECT_NE(std::ranges::find(schema.parameters, Id{"rbw"}, &Parameter::id), schema.parameters.end()) << "the write back holds the spectrum schema";
  EXPECT_EQ(schema.streams.front().id, Id{"spectrum"});
}

// In the plugin's command order.
TEST(Fsh, AnFshNetworkAnalyzerSettingsWriteAndReadBack) {
  Session session{"AFshWritesAndReadsBackTheNetworkAnalyzerSettings"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  std::vector<Id> const nan_ids{Id{"sweep.start"}, Id{"sweep.stop"}, Id{"if_bandwidth"}, Id{"s_parameters.select"}, Id{"generator.level"}};
  auto const found = session.read(nan_ids);
  double const start0 = std::get<double>(*find(found, "sweep.start"));
  double const stop0 = std::get<double>(*find(found, "sweep.stop"));
  double const bandwidth0 = std::get<double>(*find(found, "if_bandwidth"));
  std::string const select0 = std::get<std::string>(*find(found, "s_parameters.select"));
  double const level0 = std::get<double>(*find(found, "generator.level"));
  auto const mark = session.log().size();
  auto const report = session.write(standard_nan_write());
  ASSERT_EQ(report.results.size(), 5U);
  for(auto const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  auto const sent = session.log().writes_from(mark);
  EXPECT_EQ(sent, (std::vector<std::string>{"SOUR:TG:POW -20\n", "FREQ:STAR 950000000\n", "FREQ:STOP 1050000000\n", "BAND 10000\n",
                                            "MEAS:FUNC:SEL S12\n", nan_settings_query_text}))
      << "the command order: the level first, the window in the valid order, the IF bandwidth, the selection, the read-back";
  auto const after = session.read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"if_bandwidth"}, Id{"generator.level"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "sweep.start")), 950e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "sweep.stop")), 1.05e9);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "if_bandwidth")), 10e3);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "generator.level")), -20.0);
  // The floor is 100 kHz.
  auto const refused = session.write({{Id{"sweep.start"}, Value{50e3}}});
  ASSERT_EQ(refused.results.size(), 1U);
  EXPECT_EQ(refused.results[0].outcome, Outcome::rejected);
  EXPECT_NE(refused.results[0].message.find("-222"), std::string::npos) << refused.results[0].message;
  // The level rounds to whole dB.
  auto const level = session.write({{Id{"generator.level"}, Value{-23.5}}});
  ASSERT_EQ(level.results.size(), 1U);
  EXPECT_EQ(level.results[0].outcome, Outcome::coerced) << level.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(level.results[0].value), -24.0);
  // The schema's channels follow.
  auto const select = session.write({{Id{"s_parameters.select"}, Value{std::string{"reflection"}}}});
  ASSERT_EQ(select.results.size(), 1U);
  EXPECT_NE(select.results[0].outcome, Outcome::rejected) << select.results[0].message;
  EXPECT_TRUE(select.schema_changed);
  EXPECT_EQ(session.device().schema().streams.front().channels, (std::vector<std::string>{"s22"}));
  EXPECT_EQ(std::get<std::string>(select.results[0].value), "reflection");
  session.write({{Id{"sweep.start"}, Value{start0}},
                 {Id{"sweep.stop"}, Value{stop0}},
                 {Id{"if_bandwidth"}, Value{bandwidth0}},
                 {Id{"s_parameters.select"}, Value{select0}},
                 {Id{"generator.level"}, Value{level0}}});
  auto const restored = session.read(nan_ids);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(restored, "sweep.start")), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(restored, "sweep.stop")), stop0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(restored, "if_bandwidth")), bandwidth0);
  EXPECT_EQ(std::get<std::string>(*find(restored, "s_parameters.select")), select0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(restored, "generator.level")), level0);
  auto const back = session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;
  EXPECT_TRUE(back.schema_changed);
}

// With the mode's message, sending nothing.
TEST(Fsh, AnFshRefusesTheSpectrumIdsInTheNetworkAnalyzerMode) {
  Session session{"AFshWritesAndReadsBackTheNetworkAnalyzerSettings"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  auto const mark = session.log().size();
  auto const report = session.write({{Id{"rbw"}, Value{30e3}},
                                     {Id{"ref_level"}, Value{-30.0}},
                                     {Id{"unit.power"}, Value{std::string{"DBM"}}},
                                     {Id{"trigger.source"}, Value{std::string{"free_run"}}},
                                     {Id{"correction.transducer[1].state"}, Value{true}},
                                     {Id{"gps.receiver"}, Value{false}}});
  ASSERT_EQ(report.results.size(), 6U);
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
    EXPECT_NE(result.message.find("the network analyzer mode does not offer it"), std::string::npos) << result.message;
  }
  EXPECT_TRUE(report.changed.empty());
  EXPECT_FALSE(report.schema_changed);
  EXPECT_EQ(session.log().writes_from(mark).size(), 0U) << "nothing was sent for the refused entries";
  auto const action = session.device().run("noise_marker", {{Id{"frequency"}, Value{950e6}}}, session.sink());
  ASSERT_FALSE(action.has_value());
  EXPECT_EQ(action.error().code, Code::invalid_argument);
  EXPECT_NE(action.error().message.find("the device marker results need the analyzer mode"), std::string::npos) << action.error().message;
  EXPECT_EQ(session.log().writes_from(mark).size(), 0U) << "the refused action sent nothing";
}

// The recording holds no sentinel, since the bench's tracking generator tracks: this answers the first `TRAC:DATA? TRACE1`
// with one.
class SentinelStream final : public transport::Stream {
public:
  explicit SentinelStream(std::unique_ptr<transport::Stream> inner) : inner{std::move(inner)} {}

  transport::Result<void> write(std::string_view data) override {
    last_write = data;
    return inner->write(data);
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    auto reply = inner->read_until(delimiter, timeout);
    if(reply.has_value() && !fired && last_write == "TRAC:DATA? TRACE1\n") {
      fired = true;
      std::string sentinel;
      for(int index = 0; index < 631; ++index) {
        sentinel += index == 0 ? "" : ",";
        sentinel += "-3.402823466e+38";
      }
      sentinel += "\n";
      return sentinel;
    }
    return reply;
  }
  void discard_input() override { inner->discard_input(); }

private:
  std::unique_ptr<transport::Stream> inner;
  std::string last_write;
  bool fired = false;
};

// In the hardware test's order.
TEST(Fsh, AnFshDeliversANetworkAnalyzerFrame) {
  FshOptions options = Session::default_options();
  options.status_interval = 0ms; // the replay runs faster than the bench's sweeps, so every poll is due as the recording holds it
  Session session{"AFshDeliversANetworkAnalyzerFrame", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  session.write({{Id{"continuous"}, Value{false}}});
  auto const mark1 = session.log().size();
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink1 = session.fresh_sink();
  sink1.idle_after_frames(1);
  auto const done1 = session.device().acquire(sink1);
  ASSERT_TRUE(done1.has_value()) << done1.error().message;
  auto const sent1 = session.log().writes_from(mark1);
  ASSERT_GE(sent1.size(), 18U);
  EXPECT_EQ(sent1[0], "INST?\n") << "the call checks the mode first";
  EXPECT_EQ(sent1[1], nan_settings_query_text) << "the status poll when due: the settings query and the two power queries";
  EXPECT_EQ(sent1[2], "SYST:POW:SOUR?\n");
  EXPECT_EQ(sent1[3], "SYST:POW:STAT?\n");
  EXPECT_EQ(sent1[4], "FORM ASC\n") << "the setup the flow needs, written unchecked";
  EXPECT_EQ(sent1[5], "SOUR:TG:AUTO?\n") << "the query says whether the tracking generator tracks";
  EXPECT_EQ(sent1[6], "MEAS:FORM MPH\n");
  EXPECT_EQ(sent1[7], "INIT:CONT OFF\n");
  EXPECT_EQ(sent1[8], "*CLS;:INIT;*OPC\n");
  EXPECT_TRUE(std::all_of(sent1.begin() + 9, sent1.end() - 4, [](auto const &written) { return written == "*ESR?\n"; }))
      << "the end is polled with *ESR?";
  EXPECT_EQ(sent1[sent1.size() - 4], "STAT:QUES?;:STAT:QUES:POW?\n") << "the flags line";
  EXPECT_EQ(sent1[sent1.size() - 3], "CAL:STAT?\n");
  EXPECT_EQ(sent1[sent1.size() - 2], "TRAC:DATA? TRACE1\n");
  EXPECT_EQ(sent1.back(), "TRAC:DATA? TRACE2\n");
  auto const frames1 = sink1.frames();
  ASSERT_EQ(frames1.size(), 1U);
  Frame const &frame = frames1[0];
  EXPECT_EQ(frame.stream, "s_parameters");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, Id{"s12"});
  EXPECT_EQ(frame.channels[0].unit, "");
  auto const &data = std::get<std::vector<std::complex<float>>>(frame.channels[0].data);
  ASSERT_EQ(data.size(), 631U);
  EXPECT_TRUE(std::ranges::all_of(data, [](std::complex<float> value) { return std::isfinite(value.real()) && std::isfinite(value.imag()); }));
  EXPECT_EQ(frame.x.unit, "Hz");
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_DOUBLE_EQ(grid.start, 950e6);
  EXPECT_DOUBLE_EQ(grid.stop, 1.05e9);
  EXPECT_EQ(grid.count, 631U);
  // The recorded magnitudes and phases.
  auto const magnitudes = parse_fsh_trace(reply_after_nth_write(session.log(), "TRAC:DATA? TRACE1\n", 1));
  auto const phases = parse_fsh_trace(reply_after_nth_write(session.log(), "TRAC:DATA? TRACE2\n", 1));
  ASSERT_TRUE(magnitudes.has_value()) << "the recorded TRACE1 reply";
  ASSERT_TRUE(phases.has_value()) << "the recorded TRACE2 reply";
  ASSERT_EQ(magnitudes->size(), 631U);
  ASSERT_EQ(phases->size(), 631U);
  for(std::size_t index = 0; index < data.size(); ++index) {
    EXPECT_EQ(data[index], std::polar<float>(std::pow(10.0F, (*magnitudes)[index] / 20.0F), (*phases)[index] * deg_to_rad)) << "point " << index;
  }
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.shapes_data && parameter.access != Access::write) {
      EXPECT_NE(find(frame.provenance, parameter.id), nullptr) << "provenance lacks " << parameter.id;
    }
  }
  EXPECT_FALSE(frame.uncalibrated) << "the recorded flags hold 0;0";
  EXPECT_FALSE(frame.overload);

  // The next frame's channel is s22.
  session.write({{Id{"s_parameters.select"}, Value{std::string{"reflection"}}}});
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink2 = session.fresh_sink();
  sink2.idle_after_frames(1);
  auto const done2 = session.device().acquire(sink2);
  ASSERT_TRUE(done2.has_value()) << done2.error().message;
  auto const frames2 = sink2.frames();
  ASSERT_EQ(frames2.size(), 1U);
  EXPECT_EQ(frames2[0].stream, "s_parameters");
  EXPECT_EQ(frames2[0].channels[0].id, Id{"s22"});

  // The trace is asked for again while the device's register fills; the idle end leaves the instrument sweeping.
  session.write({{Id{"continuous"}, Value{true}}});
  auto const mark3 = session.log().size();
  auto sink3 = session.fresh_sink();
  sink3.idle_after_frames(1);
  auto const done3 = session.device().acquire(sink3);
  ASSERT_TRUE(done3.has_value()) << done3.error().message;
  auto const sent3 = session.log().writes_from(mark3);
  ASSERT_GE(sent3.size(), 14U);
  EXPECT_EQ(sent3[0], "INST?\n") << "the call checks the mode first";
  EXPECT_EQ(sent3[1], "FORM ASC\n");
  EXPECT_EQ(sent3[2], "SOUR:TG:AUTO?\n") << "the query says whether the tracking generator tracks";
  EXPECT_EQ(sent3[3], "MEAS:FORM MPH\n");
  EXPECT_EQ(sent3[4], nan_status_poll_text) << "the 13-value poll, due at once";
  EXPECT_EQ(sent3[5], "INIT:CONT ON\n");
  EXPECT_GE(session.log().count_writes("TRAC:DATA? TRACE1\n", "", mark3), 2) << "the trace asked again while it fills";
  EXPECT_EQ(sent3[sent3.size() - 2], "TRAC:DATA? TRACE2\n");
  EXPECT_EQ(sent3.back(), "INIT:CONT ON\n") << "the idle end";
  auto const frames3 = sink3.frames();
  ASSERT_EQ(frames3.size(), 1U);
  EXPECT_EQ(frames3[0].stream, "s_parameters");
  EXPECT_EQ(frames3[0].channels[0].id, Id{"s22"});

  auto const back = session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;

  // |v| above 1e37: the tracking generator does not track.
  auto replayed = transport::replay(recording("AFshDeliversANetworkAnalyzerFrame"));
  ASSERT_TRUE(replayed.has_value());
  QuietHost host;
  auto log = std::make_shared<SpyLog>();
  TestSink sentinel_sink{log};
  auto opened = open_fsh(std::make_unique<SentinelStream>(std::move(*replayed)), host, sentinel_sink, options);
  ASSERT_TRUE(opened.has_value()) << (opened.has_value() ? "" : opened.error().message);
  auto device = std::move(*opened);
  auto const switched = device->write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}}, sentinel_sink);
  ASSERT_TRUE(switched.has_value()) << switched.error().message;
  auto const written = device->write(standard_nan_write(), sentinel_sink);
  ASSERT_TRUE(written.has_value()) << written.error().message;
  auto const stopped = device->write({{Id{"continuous"}, Value{false}}}, sentinel_sink);
  ASSERT_TRUE(stopped.has_value()) << stopped.error().message;
  ASSERT_TRUE(device->run("single_sweep", {}, sentinel_sink).has_value());
  auto const done = device->acquire(sentinel_sink);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::device_error) << done.error().message;
  EXPECT_NE(done.error().message.find("TRACE1"), std::string::npos) << done.error().message;
  EXPECT_NE(done.error().message.find("the no-value sentinel"), std::string::npos) << done.error().message;
}

// The trace register still fills after INIT:CONT ON.
TEST(Fsh, ANetworkAnalyzerWatchAsksAgainAfterAShortTraceReply) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  std::string short_trace;
  for(int i = 0; i < 212; ++i) {
    short_trace += (i == 0 ? "-90.5" : ",-90.5");
  }
  short_trace += "\n";
  state->trace1_script = {std::move(short_trace)}; // the partial fill; the next reply is the complete one
  auto const mark = session.log().size();
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  auto const done = session.device().acquire(sink);
  ASSERT_TRUE(done.has_value()) << (done.has_value() ? "" : done.error().message);
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0].stream, "s_parameters");
  EXPECT_EQ(frames[0].channels[0].id, Id{"s12"});
  auto const &data = std::get<std::vector<std::complex<float>>>(frames[0].channels[0].data);
  ASSERT_EQ(data.size(), 631U);
  EXPECT_EQ(session.log().count_writes("TRAC:DATA? TRACE1\n", "", mark), 2) << "the short reply was asked again";
  EXPECT_EQ(session.log().count_writes("TRAC:DATA? TRACE2\n", "", mark), 1);
}

// The auto write re-derives the window on every write, as on the device: the user's window goes back before the sweep.
TEST(Fsh, ANetworkAnalyzerMeasurementKeepsTheWrittenWindowWhenTheTrackingGeneratorWriteReDerivesIt) {
  auto state = fake_state();
  state->tg_auto = "0";
  state->tg_auto_rederives_window = true;
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  session.write({{Id{"continuous"}, Value{false}}});
  auto const mark = session.log().size();
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  auto const done = session.device().acquire(sink);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &grid = std::get<Grid>(frames[0].x.points);
  EXPECT_DOUBLE_EQ(grid.start, 950e6);
  EXPECT_DOUBLE_EQ(grid.stop, 1.05e9);
  // The device holds the window the user set.
  auto const after = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  ASSERT_NE(find(after, "sweep.start"), nullptr);
  ASSERT_NE(find(after, "sweep.stop"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "sweep.start")), 950e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "sweep.stop")), 1.05e9);
  auto const sent = session.log().writes_from(mark);
  ASSERT_GE(sent.size(), 12U);
  EXPECT_EQ(sent[0], "INST?\n") << "the call checks the mode first";
  EXPECT_EQ(sent[1], "FORM ASC\n");
  EXPECT_EQ(sent[2], "SOUR:TG:AUTO?\n") << "the query says whether the generator tracks";
  EXPECT_EQ(sent[3], "FREQ:STAR?\n") << "the window the instrument holds is read before the write";
  EXPECT_EQ(sent[4], "FREQ:STOP?\n");
  EXPECT_EQ(sent[5], "SOUR:TG:AUTO ON\n") << "the generator does not track: the write runs";
  EXPECT_EQ(sent[6], "FREQ:STAR 950000000\n") << "the window the instrument held goes back";
  EXPECT_EQ(sent[7], "FREQ:STOP 1050000000\n");
  EXPECT_EQ(sent[8], nan_settings_query_text) << "the settings are read back before the sweep";
  EXPECT_EQ(sent[9], "MEAS:FORM MPH\n");
  EXPECT_EQ(sent[10], "INIT:CONT OFF\n");
  EXPECT_EQ(sent[11], "*CLS;:INIT;*OPC\n");
}

// The write of SOUR:TG:AUTO ON would move the window.
TEST(Fsh, ANetworkAnalyzerMeasurementsSkipTheTrackingGeneratorWriteWhenItAlreadyTracks) {
  auto state = fake_state();
  state->tg_auto_rederives_window = true; // if a write ran, the window would move and the read below would show it
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  session.write({{Id{"continuous"}, Value{false}}});
  for(int measurement = 0; measurement < 2; ++measurement) {
    auto const mark = session.log().size();
    ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
    auto sink = session.fresh_sink();
    sink.idle_after_frames(1);
    auto const done = session.device().acquire(sink);
    ASSERT_TRUE(done.has_value()) << done.error().message;
    ASSERT_EQ(sink.frames().size(), 1U);
    EXPECT_EQ(session.log().count_writes("SOUR:TG:AUTO?\n", "", mark), 1) << "every measurement queries the generator";
    EXPECT_EQ(session.log().count_writes("SOUR:TG:AUTO ON\n", "", mark), 0) << "the generator tracks: no write";
  }
  auto const after = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  ASSERT_NE(find(after, "sweep.start"), nullptr);
  ASSERT_NE(find(after, "sweep.stop"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "sweep.start")), 950e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "sweep.stop")), 1.05e9);
}

// The FSH does not take the window back: the measurement must not run under one it did not set.
TEST(Fsh, ANetworkAnalyzerMeasurementFailsWhenTheFSHDoesNotHoldTheWindowBack) {
  auto state = fake_state();
  state->tg_auto = "0";
  state->tg_auto_rederives_window = true;
  state->refuse_window_writes = true; // the restore writes change nothing the fake holds
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  session.write({{Id{"continuous"}, Value{false}}});
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  auto const done = session.device().acquire(sink);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::device_error);
  EXPECT_NE(done.error().message.find("did not hold the window back"), std::string::npos) << done.error().message;
  EXPECT_EQ(sink.frames().size(), 0U) << "no frame under a window the device did not hold";
}

// SOUR:TG:AUTO? goes unanswered in the spectrum mode.
TEST(Fsh, ANetworkAnalyzerMeasurementFailsWhenTheTrackingGeneratorQueryGetsNoReply) {
  auto state = fake_state();
  state->tg_auto_no_reply = true;
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  session.write({{Id{"continuous"}, Value{false}}});
  auto const mark = session.log().size();
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink = session.fresh_sink();
  auto const done = session.device().acquire(sink);
  ASSERT_FALSE(done.has_value());
  EXPECT_NE(done.error().message.find("SOUR:TG:AUTO?"), std::string::npos) << done.error().message;
  EXPECT_EQ(session.log().count_writes("SOUR:TG:AUTO ON\n", "", mark), 0) << "no write into a mode that does not answer";
  auto const sent = session.log().writes_from(mark);
  for(auto const &write : sent) {
    EXPECT_FALSE(write.starts_with("FREQ:STAR ") || write.starts_with("FREQ:STOP ")) << "no window write either: " << write;
  }
  EXPECT_EQ(sink.frames().size(), 0U);
}

// No write on a guess.
TEST(Fsh, ANetworkAnalyzerMeasurementFailsWhenTheTrackingGeneratorAnswersNeitherZeroNorOne) {
  auto state = fake_state();
  state->tg_auto = "2";
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  session.write({{Id{"continuous"}, Value{false}}});
  auto const mark = session.log().size();
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink = session.fresh_sink();
  auto const done = session.device().acquire(sink);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::device_error);
  EXPECT_NE(done.error().message.find("not 0 or 1"), std::string::npos) << done.error().message;
  EXPECT_EQ(session.log().count_writes("SOUR:TG:AUTO ON\n", "", mark), 0) << "no write on an answer the manual does not know";
  EXPECT_EQ(sink.frames().size(), 0U);
}

// The front panel's auto off collapses the window's span to 0: there is nothing to restore, and the measurement runs under the
// window the auto write derives.
TEST(Fsh, ANetworkAnalyzerMeasurementSkipsTheRestoreWhenTheSpanReadsZeroAndReportsTheWindow) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write(standard_nan_write());
  auto const continuous = session.write({{Id{"continuous"}, Value{false}}});
  // As the front panel leaves it: start == stop.
  state->tg_auto = "0";
  state->tg_auto_rederives_window = true;
  state->nan_start_hz = 1e9;
  state->nan_stop_hz = 1e9;
  auto const mark = session.log().size();
  ASSERT_TRUE(session.device().run("single_sweep", {}, session.sink()).has_value());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  auto const done = session.device().acquire(sink);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &grid = std::get<Grid>(frames[0].x.points);
  EXPECT_DOUBLE_EQ(grid.start, 949990700.0) << "the measurement runs under the window the auto write re-derived";
  EXPECT_DOUBLE_EQ(grid.stop, 1050009000.0);
  auto const sent = session.log().writes_from(mark);
  for(auto const &write : sent) {
    EXPECT_FALSE(write.starts_with("FREQ:STAR ") || write.starts_with("FREQ:STOP ")) << "the zero-span window restores nothing: " << write;
  }
  auto const changes = sink.changed();
  ASSERT_FALSE(changes.empty()) << "the read-back's window reaches the sink as changed";
  bool saw_start = false;
  for(auto const &[values, sequence] : changes) {
    EXPECT_GT(sequence, continuous.settings_sequence) << "the sequence rose for the window's change";
    for(auto const &[id, value] : values) {
      if(id == Id{"sweep.start"}) {
        saw_start = true;
        EXPECT_DOUBLE_EQ(std::get<double>(value), 949990700.0);
      }
    }
  }
  EXPECT_TRUE(saw_start) << "the changed report carries the window's new start";
}

TEST(Fsh, AModeCheckThatFindsTheNetworkAnalyzerRebuildsTheSchema) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  ASSERT_EQ(session.device().schema().streams.front().id, Id{"spectrum"});
  state->mode = "NAN"; // the front panel
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  EXPECT_GE(sink.schema_changes(), 1U);
  auto const &schema = session.device().schema();
  ASSERT_EQ(schema.streams.front().id, Id{"s_parameters"});
  EXPECT_EQ(schema.streams.front().channels, (std::vector<std::string>{"s12"}));
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &frame = frames.front();
  EXPECT_EQ(frame.stream, "s_parameters");
  EXPECT_EQ(frame.channels.front().id, Id{"s12"});
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_DOUBLE_EQ(std::get<Grid>(frame.x.points).start, 950e6);
  EXPECT_DOUBLE_EQ(std::get<Grid>(frame.x.points).stop, 1.05e9);
  EXPECT_NE(find(frame.provenance, "s_parameters.select"), nullptr) << "the provenance follows the new mode's schema";
  EXPECT_EQ(find(frame.provenance, "rbw"), nullptr);
}

// The call asks INST? once, not again in the flow it hands over to.
TEST(Fsh, AModeCheckThatFindsTheAnalyzerRebuildsTheSchemaAndAsksOnce) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  ASSERT_EQ(session.device().schema().streams.front().id, Id{"s_parameters"});
  state->mode = "SAN"; // the front panel
  auto const mark = session.log().size();
  auto sink = session.fresh_sink();
  sink.stop_after("INST?\n", 1, StopReason::pause);
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  EXPECT_GE(sink.schema_changes(), 1U);
  auto const schema = session.device().schema();
  EXPECT_EQ(schema.streams.front().id, Id{"spectrum"});
  EXPECT_NE(std::ranges::find(schema.parameters, Id{"rbw"}, &Parameter::id), schema.parameters.end());
  auto const sent = session.log().writes_from(mark);
  EXPECT_EQ(std::ranges::count(sent, std::string{"INST?\n"}), 1) << "INST? once per call";
}

// The device already answers NAN: no switch command, but the mode change is found.
TEST(Fsh, AWriteOfTheModeTheDeviceAlreadyHoldsReportsTheChange) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  state->mode = "NAN";
  auto const mark = session.log().size();
  auto const report = session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  EXPECT_TRUE(report.schema_changed);
  EXPECT_EQ(session.log().count_writes("INST NAN\n", "", mark), 0) << "the device is in the mode already";
  EXPECT_EQ(session.device().schema().streams.front().id, Id{"s_parameters"});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  ASSERT_NE(find(report.changed, "if_bandwidth"), nullptr) << "the report holds the network analyzer's values";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "if_bandwidth")), 10e3);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "sweep.start")), 950e6);
  EXPECT_EQ(std::get<std::string>(*find(report.changed, "mode")), "network_analyzer");
  EXPECT_EQ(std::get<std::string>(*find(session.read({Id{"mode"}}), "mode")), "network_analyzer");
}

// Planned from the target mode's settings: against the spectrum analyzer's 433.92 MHz the NAN start 950 MHz would be above
// the old stop and collapse the window.
TEST(Fsh, AWriteThatSwitchesTheModeAndEditsTheWindowPlansFromTheTargetMode) {
  auto state = fake_state();
  state->answers
      ["FREQ:CENT?;:FREQ:SPAN?;:BAND?;:SWE:TIME?;:SWE:TIME:AUTO?;:SWE:COUN?;:DISP:TRAC:MODE?;:MEAS:FUNC:SEL?;:SOUR:TG:POW?;:CAL:MODE?;:INIT:CONT?"] =
      "1000000000.000000;200000000.000000;10000.000000;0.010000;1;1;WRIT;S12;-20.000000;0;1\n"; // 900 MHz to 1.1 GHz
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const mark = session.log().size();
  auto const report = session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}, {Id{"sweep.start"}, Value{950e6}}});
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_NE(report.results[1].outcome, Outcome::rejected) << report.results[1].message;
  auto const sent = session.log().writes_from(mark);
  EXPECT_NE(std::ranges::find(sent, std::string{"FREQ:STAR 950000000\n"}), sent.end());
  EXPECT_EQ(std::ranges::count_if(sent, [](auto const &line) { return line.starts_with("FREQ:STOP"); }), 0)
      << "the stop stays the device's: no command that collapses the window";
}

// The format and the sweep state the plugin holds mirror what was last sent, so the second spectrum watch sends FORM REAL,32
// and INIT:CONT ON again.
TEST(Fsh, ASpectrumWatchAfterANetworkAnalyzerAcquireSetsItsFormatAgain) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  auto first = session.fresh_sink();
  first.stop_after("TRAC:DATA? TRACE1\n", 1, StopReason::pause);
  ASSERT_TRUE(session.device().acquire(first).has_value());
  EXPECT_TRUE(state->real32) << "the spectrum watch holds FORM REAL,32 while paused";
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  auto second = session.fresh_sink();
  second.stop_after("TRAC:DATA? TRACE1\n", 1, StopReason::pause);
  ASSERT_TRUE(session.device().acquire(second).has_value());
  EXPECT_FALSE(state->real32) << "the network analyzer flow sent FORM ASC";
  session.write({{Id{"mode"}, Value{std::string{"analyzer"}}}});
  auto const mark = session.log().size();
  auto third = session.fresh_sink();
  third.stop_after("TRAC:DATA? TRACE1\n", 1, StopReason::pause);
  ASSERT_TRUE(session.device().acquire(third).has_value());
  auto const sent = session.log().writes_from(mark);
  EXPECT_NE(std::ranges::find(sent, std::string{"FORM REAL,32\n"}), sent.end()) << "the watch sets its format again";
  EXPECT_NE(std::ranges::find(sent, std::string{"INIT:CONT ON\n"}), sent.end()) << "the watch starts its sweep again";
  EXPECT_TRUE(state->real32);
}

// calibration.active shapes data, so the sequence rises.
TEST(Fsh, ACalibrationStateThatChangesAfterAMeasurementIsReported) {
  auto state = fake_state();
  Session session{std::make_unique<FakeFsh>(state)};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}});
  session.write({{Id{"continuous"}, Value{false}}});
  state->answers["CAL:STAT?"] = "APPR\n";
  auto arm = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm).has_value());
  auto sink = session.fresh_sink();
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  bool reported = false;
  for(auto const &[values, sequence] : sink.changed()) {
    if(auto const *value = find(values, "calibration.active"); value != nullptr) {
      reported = true;
      EXPECT_EQ(std::get<std::string>(*value), "approximated");
      EXPECT_GT(sequence, frames.front().settings_sequence) << "a shapes_data change raises the sequence";
    }
  }
  EXPECT_TRUE(reported);
  EXPECT_EQ(std::get<std::string>(*find(session.read({Id{"calibration.active"}}), "calibration.active")), "approximated");
}

} // namespace
