#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "fsh_session.hpp"

#include "rfbench/device/helpers.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::fsh;
using namespace std::chrono_literals;
using namespace rfbench::fsh_test;

bool value_equals(Value const &left, Value const &right) {
  if(left.index() != right.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &first) -> bool {
        using T = std::decay_t<decltype(first)>;
        if constexpr(std::is_same_v<T, device::Table>) {
          auto const &second = std::get<device::Table>(right);
          return first.columns == second.columns && first.rows == second.rows;
        } else {
          return first == std::get<T>(right);
        }
      },
      left);
}

// Of 631 levels, in the frame's unit.
double trace_median(Frame const &frame) {
  auto levels = std::get<std::vector<float>>(frame.channels[0].data);
  std::ranges::sort(levels);
  return static_cast<double>(levels[levels.size() / 2]);
}

struct Step {
  char const *what;
  std::vector<std::pair<Outcome, Value>> results;
  std::vector<std::string> changed;
  Values changes; // filled in from the writes below
};

std::vector<Step> read_back_steps() {
  auto const real = [](char const *id, double value) { return Values{{Id{id}, Value{value}}}; };
  auto const flag = [](char const *id, bool value) { return Values{{Id{id}, Value{value}}}; };
  auto const text = [](char const *id, char const *value) { return Values{{Id{id}, Value{std::string{value}}}}; };
  std::vector<Values> changes{real("sweep.center", 433.5e6),
                              real("sweep.span", 4e6),
                              real("sweep.start", 433e6),
                              real("sweep.stop", 435e6),
                              real("rbw", 30e3),
                              real("rbw", 4e3),
                              flag("rbw.auto", true),
                              real("rbw", 100e3),
                              flag("rbw.auto", false),
                              real("vbw", 10e3),
                              flag("vbw.auto", true),
                              flag("vbw.auto", false),
                              real("ref_level", -30),
                              real("ref_level.offset", 3),
                              real("ref_level.offset", 0),
                              real("attenuation", 10),
                              real("attenuation", 7),
                              flag("attenuation.auto", true),
                              real("attenuation", 10),
                              flag("attenuation.auto", false),
                              flag("preamp", true),
                              real("attenuation", 40),
                              flag("preamp", false),
                              real("sweep_time", 0.0001),
                              real("sweep_time", 0.001),
                              real("sweep_time", 0.01),
                              real("sweep_time", 0.5),
                              flag("sweep_time.auto", true)};
  for(char const *detector : {"auto_peak", "peak", "neg_peak", "sample", "rms"}) {
    changes.push_back(text("detector", detector));
  }
  for(char const *mode : {"clear_write", "max_hold", "min_hold", "average"}) {
    changes.push_back(text("detector", "neg_peak"));
    changes.push_back(text("trace[1].mode", mode));
  }
  changes.push_back(Values{{Id{"trace[1].average_count"}, Value{std::int64_t{4}}}});
  changes.push_back(flag("continuous", false));
  changes.push_back(flag("continuous", true));
  changes.push_back(text("mode", "analyzer"));
  changes.push_back(Values{{Id{"sweep.center"}, Value{433.92e6}}, {Id{"sweep.span"}, Value{30e9}}});
  // What, results, changed ids: from the hardware log of the recorded run.
  std::vector<Step> steps{
      {"center", {{Outcome::applied, Value{433500000.0}}}, {"sweep.center", "sweep.start", "sweep.stop"}, {}},
      {"span", {{Outcome::applied, Value{4e+06}}}, {"sweep.start", "sweep.stop", "sweep.span", "sweep_time"}, {}},
      {"start", {{Outcome::applied, Value{4.33e+08}}}, {"sweep.center", "sweep.start", "sweep.span", "sweep_time"}, {}},
      {"stop", {{Outcome::applied, Value{4.35e+08}}}, {"sweep.center", "sweep.stop", "sweep.span"}, {}},
      {"rbw 30 kHz", {{Outcome::applied, Value{30000.0}}}, {}, {}},
      {"rbw 4 kHz", {{Outcome::coerced, Value{3000.0}}}, {"rbw", "vbw", "sweep_time"}, {}},
      {"rbw.auto true", {{Outcome::applied, Value{true}}}, {"rbw", "rbw.auto", "vbw", "sweep_time"}, {}},
      {"rbw 100 kHz with rbw.auto on", {{Outcome::applied, Value{1e+05}}}, {"rbw", "rbw.auto", "vbw"}, {}},
      {"rbw.auto false", {{Outcome::applied, Value{false}}}, {}, {}},
      {"vbw 10 kHz", {{Outcome::applied, Value{10000.0}}}, {"vbw", "vbw.auto"}, {}},
      {"vbw.auto true", {{Outcome::applied, Value{true}}}, {"vbw", "vbw.auto"}, {}},
      {"vbw.auto false", {{Outcome::applied, Value{false}}}, {"vbw.auto"}, {}},
      {"ref_level -30", {{Outcome::applied, Value{-30.0}}}, {}, {}},
      {"offset 3", {{Outcome::applied, Value{3.0}}}, {"ref_level", "ref_level.offset"}, {}},
      {"offset 0", {{Outcome::applied, Value{0.0}}}, {"ref_level", "ref_level.offset"}, {}},
      {"attenuation 10", {{Outcome::applied, Value{10.0}}}, {}, {}},
      {"attenuation 7", {{Outcome::coerced, Value{5.0}}}, {"attenuation", "max_input_level"}, {}},
      {"attenuation.auto true", {{Outcome::applied, Value{true}}}, {"attenuation", "attenuation.auto"}, {}},
      {"attenuation 10 with auto on", {{Outcome::applied, Value{10.0}}}, {"attenuation", "attenuation.auto", "max_input_level"}, {}},
      {"attenuation.auto false", {{Outcome::applied, Value{false}}}, {}, {}},
      {"preamp true", {{Outcome::applied, Value{true}}}, {"preamp"}, {}},
      {"attenuation 40 with preamp", {{Outcome::applied, Value{40.0}}}, {"attenuation"}, {}},
      {"preamp false", {{Outcome::applied, Value{false}}}, {"preamp"}, {}},
      {"sweep_time 0.0001", {{Outcome::rejected, Value{}}}, {}, {}},
      {"sweep_time 0.001", {{Outcome::rejected, Value{}}}, {}, {}},
      {"sweep_time 0.01", {{Outcome::rejected, Value{}}}, {}, {}},
      {"sweep_time 0.5", {{Outcome::applied, Value{0.5}}}, {"sweep_time", "sweep_time.auto"}, {}},
      {"sweep_time.auto true", {{Outcome::applied, Value{true}}}, {"sweep_time", "sweep_time.auto"}, {}},
      {"auto_peak", {{Outcome::applied, Value{std::string{"auto_peak"}}}}, {"detector"}, {}},
      {"peak", {{Outcome::applied, Value{std::string{"peak"}}}}, {"detector"}, {}},
      {"neg_peak", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {"detector"}, {}},
      {"sample", {{Outcome::applied, Value{std::string{"sample"}}}}, {"detector"}, {}},
      {"rms", {{Outcome::applied, Value{std::string{"rms"}}}}, {"detector"}, {}},
      {"neg_peak before the trace mode", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {"detector"}, {}},
      {"clear_write", {{Outcome::applied, Value{std::string{"clear_write"}}}}, {}, {}},
      {"neg_peak before the trace mode", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {}, {}},
      {"max_hold", {{Outcome::applied, Value{std::string{"max_hold"}}}}, {"trace[1].mode"}, {}},
      {"neg_peak before the trace mode", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {}, {}},
      {"min_hold", {{Outcome::applied, Value{std::string{"min_hold"}}}}, {"trace[1].mode"}, {}},
      {"neg_peak before the trace mode", {{Outcome::applied, Value{std::string{"neg_peak"}}}}, {}, {}},
      {"average", {{Outcome::applied, Value{std::string{"average"}}}}, {"trace[1].mode"}, {}},
      {"count 4", {{Outcome::applied, Value{std::int64_t{4}}}}, {"trace[1].average_count"}, {}},
      {"continuous false", {{Outcome::applied, Value{false}}}, {"continuous"}, {}},
      {"continuous true", {{Outcome::applied, Value{true}}}, {"continuous"}, {}},
      {"mode analyzer", {{Outcome::applied, Value{std::string{"analyzer"}}}}, {}, {}},
      {"center 433.92 MHz, span 30 GHz",
       {{Outcome::applied, Value{433920000.0}}, {Outcome::rejected, Value{}}},
       {"sweep.center", "sweep.start", "sweep.stop"},
       {}},
  };
  EXPECT_EQ(changes.size(), steps.size());
  for(std::size_t const index : std::views::iota(std::size_t{0}, std::min(steps.size(), changes.size()))) {
    steps[index].changes = changes[index];
  }
  return steps;
}

// Each step's report and the sequence before it.
struct ReadBack {
  std::vector<WriteReport> reports;
  std::vector<std::uint64_t> before;
  std::vector<Step> steps;
};

ReadBack replay_read_back() {
  Session session{"AFshReadsBackEverySetting"};
  ReadBack out;
  if(!session.ok()) {
    ADD_FAILURE() << session.message();
    return out;
  }
  auto last = session.write(standard_write());
  out.steps = read_back_steps();
  for(Step const &step : out.steps) {
    out.before.push_back(last.settings_sequence);
    last = session.write(step.changes);
    out.reports.push_back(last);
  }
  return out;
}

// +30 dBm from 10 dB attenuation up and +20 dBm below; the recorded writes cross the threshold both ways.
TEST(Fsh, AnFshMaximumInputFollowsTheAttenuation) {
  auto const run = replay_read_back();
  ASSERT_EQ(run.reports.size(), run.steps.size());
  std::vector<double> seen;
  for(std::size_t const index : std::views::iota(std::size_t{0}, run.steps.size())) {
    if(auto const *value = find(run.reports[index].changed, "max_input_level"); value != nullptr) {
      seen.push_back(std::get<double>(*value));
    }
  }
  EXPECT_EQ(seen, (std::vector<double>{20.0, 30.0}));
}

TEST(Fsh, AnFshWritesAndReadsBackEverySetting) {
  auto const run = replay_read_back();
  ASSERT_EQ(run.reports.size(), run.steps.size());
  for(std::size_t const index : std::views::iota(std::size_t{0}, run.steps.size())) {
    auto const &step = run.steps[index];
    auto const &report = run.reports[index];
    ASSERT_EQ(report.results.size(), step.results.size()) << step.what;
    for(std::size_t const result_index : std::views::iota(std::size_t{0}, step.results.size())) {
      EXPECT_EQ(report.results[result_index].id, step.changes[result_index].first) << step.what;
      EXPECT_EQ(report.results[result_index].outcome, step.results[result_index].first) << step.what;
      if(step.results[result_index].first != Outcome::rejected) {
        EXPECT_TRUE(value_equals(report.results[result_index].value, step.results[result_index].second))
            << step.what << ": " << report.results[result_index].id;
      }
    }
    std::vector<std::string> changed;
    for(auto const &[id, value] : report.changed) {
      changed.push_back(id);
    }
    EXPECT_EQ(changed, step.changed) << step.what;
    bool const shaping = std::ranges::any_of(step.changes, [](auto const &entry) {
      return entry.first != "continuous" && entry.first != "mode"; // the display values shape no data
    });
    EXPECT_EQ(report.settings_sequence, run.before[index] + (shaping ? 1 : 0)) << step.what << ": the sequence rises by one per write with a command";
  }
}

TEST(Fsh, AnFshSpanBeyondTheModelIsReportedAsTheFshAnswers) {
  auto const run = replay_read_back();
  ASSERT_FALSE(run.reports.empty());
  auto const &report = run.reports.back();
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_EQ(report.results[0].id, "sweep.center");
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
  EXPECT_EQ(report.results[1].id, "sweep.span");
  EXPECT_EQ(report.results[1].outcome, Outcome::rejected); // the FSH refuses 30 GHz and does not clamp it
  EXPECT_NE(report.results[1].message.find("'FREQ:SPAN 30000000000.000': the instrument reports -222,\"Data out of range;Span[0] out of range.\""),
            std::string::npos)
      << report.results[1].message;
}

TEST(Fsh, AnFshWriteAppliesEntriesInTheDocumentedOrder) {
  Session session{"AFshWritesEverySettingInOneWrite"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const found = session.read({Id{"unit.power"}}); // the hardware test reads the unit before the write
  ASSERT_EQ(std::get<std::string>(*find(found, "unit.power")), "DBM");
  Values const changes{{Id{"continuous"}, Value{true}},
                       {Id{"sweep_time.auto"}, Value{true}},
                       {Id{"preamp"}, Value{false}},
                       {Id{"attenuation"}, Value{10.0}},
                       {Id{"attenuation.auto"}, Value{false}},
                       {Id{"ref_level"}, Value{-30.0}},
                       {Id{"ref_level.offset"}, Value{0.0}},
                       {Id{"detector"}, Value{std::string{"rms"}}},
                       {Id{"trace[1].average_count"}, Value{std::int64_t{1}}},
                       {Id{"trace[1].mode"}, Value{std::string{"clear_write"}}},
                       {Id{"vbw"}, Value{10e3}},
                       {Id{"vbw.auto"}, Value{false}},
                       {Id{"rbw"}, Value{30e3}},
                       {Id{"rbw.auto"}, Value{false}},
                       {Id{"sweep.span"}, Value{2e6}},
                       {Id{"sweep.center"}, Value{433.92e6}},
                       {Id{"unit.power"}, Value{std::string{"DBUV"}}},
                       {Id{"mode"}, Value{std::string{"analyzer"}}}};
  auto const first = session.log().size();
  auto const report = session.write(changes);
  std::vector<std::string> const expected{"INST?\n",
                                          "UNIT:POW DBUV\n", // the unit goes before the window and the level
                                          "FREQ:MODE SWE\n", // the window write puts the instrument in the mode it needs
                                          "FREQ:SPAN 2000000.000\n",
                                          "FREQ:CENT 433920000.000\n",
                                          "BAND:AUTO OFF\n",
                                          "BAND 30000\n",
                                          "BAND:VID:AUTO OFF\n",
                                          "BAND:VID 10000\n",
                                          "DISP:TRAC:MODE WRIT\n",
                                          "SWE:COUN 1\n",
                                          "DET RMS\n",
                                          "DISP:TRAC:Y:RLEV:OFFS 0\n",
                                          "DISP:TRAC:Y:RLEV -30\n",
                                          "INP:ATT:AUTO OFF\n",
                                          "INP:ATT 10\n",
                                          "INP:GAIN:STAT OFF\n",
                                          "SWE:TIME:AUTO ON\n",
                                          settings_query_text};
  EXPECT_EQ(session.log().writes_from(first), expected);
  ASSERT_EQ(report.results.size(), changes.size());
  for(std::size_t const index : std::views::iota(std::size_t{0}, changes.size())) {
    EXPECT_EQ(report.results[index].id, changes[index].first);
    EXPECT_NE(report.results[index].outcome, Outcome::rejected) << report.results[index].message;
  }
}

TEST(Fsh, AnFshWriteThePluginRefusesSendsNothing) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const first = session.log().size();
  // Only the analyzer and the network analyzer modes can be entered.
  Values const changes{{Id{"mode"}, Value{std::string{"other"}}},
                       {Id{"options"}, Value{std::string{"x"}}},
                       {Id{"foo"}, Value{1.0}},
                       {Id{"rbw"}, Value{std::string{"x"}}},
                       {Id{"unit.power"}, Value{std::string{"DUVM"}}}, // a field unit is not one of the choices
                       {Id{"trigger.source"}, Value{std::string{"xyz"}}},
                       {Id{"gps.correction"}, Value{1.0}}, // a read-only value
                       {Id{"correction.transducer[1].select"}, Value{std::string{"NOPE.pritrd"}}}};
  auto const report = session.write(changes);
  ASSERT_EQ(report.results.size(), changes.size());
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
    EXPECT_FALSE(result.message.empty()) << result.id;
  }
  EXPECT_NE(report.results[0].message.find("only the analyzer and the network analyzer modes can be entered"), std::string::npos);
  EXPECT_NE(report.results.back().message.find("not one of the choices"), std::string::npos) << report.results.back().message;
  EXPECT_EQ(report.results[1].message, "read-only");
  EXPECT_EQ(report.results[2].message, "unknown parameter");
  EXPECT_TRUE(same_value(report.results[1].value, Value{std::string{"K40,K42,K43,K15,K16"}})) << "a rejected entry carries the value held";
  EXPECT_EQ(session.log().size(), first) << "the plugin sent or read something";
  EXPECT_TRUE(report.changed.empty());
  EXPECT_EQ(report.settings_sequence, 1U);
}

TEST(Fsh, AnFshCoercesThePointsToTheOnesItSweeps) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const first = session.log().size();
  auto const report = session.write({{Id{"sweep.points"}, Value{std::int64_t{101}}}, {Id{"max_input_level"}, Value{10.0}}});
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_EQ(report.results[0].outcome, Outcome::coerced);
  EXPECT_TRUE(same_value(report.results[0].value, Value{std::int64_t{631}}));
  EXPECT_EQ(report.results[1].outcome, Outcome::rejected);
  EXPECT_EQ(report.results[1].message, "read-only");
  EXPECT_EQ(session.log().size(), first) << "the plugin sent or read something";
}

TEST(Fsh, AnFshRefusesTheNetworkAnalyzerIdsInTheAnalyzerMode) {
  Session session{"AFshOpens"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const first = session.log().size();
  Values const changes{{Id{"if_bandwidth"}, Value{10000.0}},
                       {Id{"generator.level"}, Value{-20.0}},
                       {Id{"s_parameters.select"}, Value{std::string{"transmission"}}},
                       {Id{"calibration.active"}, Value{std::string{"factory"}}}};
  auto const report = session.write(changes);
  ASSERT_EQ(report.results.size(), changes.size());
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
    EXPECT_NE(result.message.find("the analyzer mode does not offer it"), std::string::npos) << result.message;
  }
  EXPECT_EQ(session.log().size(), first) << "the plugin sent or read something";
  EXPECT_TRUE(report.changed.empty());
  EXPECT_EQ(report.settings_sequence, 1U);
}

TEST(Fsh, AnFshWritesAndReadsBackTheDisplayRange) {
  Session session{"AFshWritesAndReadsBackTheDisplayRange"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const before = session.read({Id{"display.range"}});
  ASSERT_TRUE(find(before, "display.range") != nullptr);
  double const range0 = std::get<double>(*find(before, "display.range"));
  auto const first = session.log().size();
  auto const report = session.write({{Id{"display.range"}, Value{50.0}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[0].value), 50.0);
  EXPECT_EQ(report.settings_sequence, 1U); // the display range shapes no data
  EXPECT_EQ(session.log().writes_from(first), (std::vector<std::string>{"DISP:TRAC:Y 50\n", settings_query_text}));
  ASSERT_EQ(report.changed.size(), 1U);
  EXPECT_EQ(report.changed[0].first, Id{"display.range"});
  EXPECT_DOUBLE_EQ(std::get<double>(report.changed[0].second), 50.0);
  auto const after = session.read({Id{"display.range"}}); // the hardware test reads it back before restoring
  EXPECT_DOUBLE_EQ(std::get<double>(*find(after, "display.range")), 50.0);
  auto const restore = session.write({{Id{"display.range"}, Value{range0}}});
  ASSERT_EQ(restore.results.size(), 1U);
  EXPECT_EQ(restore.results[0].outcome, Outcome::applied) << restore.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(restore.results[0].value), range0);
  auto const back = session.read({Id{"display.range"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(back, "display.range")), range0);
}

// The replay proves that the open writes no unit: every write must equal the next recorded line.
TEST(Fsh, AnFshReadsTheLevelUnitAtOpen) {
  Session session{"AFshWritesAndReadsBackTheLevelUnit"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write()); // the hardware test's call order: open, standard write, the read
  auto const values = session.read({Id{"unit.power"}});
  ASSERT_TRUE(find(values, "unit.power") != nullptr);
  EXPECT_EQ(std::get<std::string>(*find(values, "unit.power")), "DBM");
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.tag == "spectrum.ref_level") {
      EXPECT_EQ(parameter.unit, "dBm") << "the schema's ref_level unit is the selected one";
    }
    if(parameter.tag == "spectrum.level_unit") {
      EXPECT_EQ(parameter.choices.size(), 5U);
      EXPECT_EQ(parameter.choices[1].tag_value, "dBµV");
    }
  }
}

// In the hardware test's order.
TEST(Fsh, AnFshWritesTheLevelUnitAndTheSchemaChanges) {
  Session session{"AFshWritesAndReadsBackTheLevelUnit"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto const found = session.read({Id{"unit.power"}});
  ASSERT_EQ(std::get<std::string>(*find(found, "unit.power")), "DBM"); // the unit the session found

  auto const frame_median = [](Frame const &frame) {
    EXPECT_EQ(frame.channels.size(), 1U);
    auto levels = std::get<std::vector<float>>(frame.channels[0].data);
    std::ranges::sort(levels);
    return static_cast<double>(levels[315]);
  };
  auto watch = [&]() -> Frame {
    auto sink = session.fresh_sink();
    sink.idle_after_frames(1);
    EXPECT_TRUE(session.device().acquire(sink).has_value());
    auto frames = sink.frames();
    if(frames.size() != 1U) {
      ADD_FAILURE() << "the watch delivered " << frames.size() << " frames, not 1";
      return Frame{};
    }
    return frames[0];
  };

  auto const dbm_report = session.write({{Id{"unit.power"}, Value{std::string{"DBM"}}}}); // the unit it holds
  ASSERT_EQ(dbm_report.results.size(), 1U);
  EXPECT_EQ(dbm_report.results[0].outcome, Outcome::applied) << dbm_report.results[0].message;
  EXPECT_FALSE(dbm_report.schema_changed) << "a write to the unit the instrument holds changes no schema";
  EXPECT_EQ(dbm_report.settings_sequence, 3U) << "the write sent a command for a shapes_data parameter: open 1, the standard write 2, this 3";
  auto const dbm_frame = watch();
  ASSERT_EQ(dbm_frame.channels.size(), 1U) << "the watch delivered no usable frame";
  EXPECT_EQ(dbm_frame.channels[0].unit, "dBm");
  double const dbm_median = frame_median(dbm_frame);

  auto const report = session.write({{Id{"unit.power"}, Value{std::string{"DBUV"}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(std::get<std::string>(report.results[0].value), "DBUV");
  EXPECT_TRUE(report.schema_changed) << "a unit write is a schema change";
  EXPECT_NE(find(report.changed, "unit.power"), nullptr);
  ASSERT_NE(find(report.changed, "ref_level"), nullptr) << "the instrument converts the reference level";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report.changed, "ref_level")), 76.99); // −30 dBm + 106.99
  EXPECT_EQ(report.settings_sequence, 4U) << "the DBUV write is the fourth shaping command";
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.tag == "spectrum.ref_level") {
      EXPECT_EQ(parameter.unit, "dBµV");
      ASSERT_EQ(parameter.ranges.size(), 1U);
      EXPECT_NEAR(parameter.ranges[0].min, -13.01, 1e-9); // the range follows the unit: −120 dBm + 106.99
      EXPECT_NEAR(parameter.ranges[0].max, 136.99, 1e-9); // 30 dBm + 106.99
    }
  }

  auto const dbuv_frame = watch();
  ASSERT_EQ(dbuv_frame.channels.size(), 1U) << "the watch delivered no usable frame";
  EXPECT_EQ(dbuv_frame.channels[0].unit, "dBµV");
  EXPECT_EQ(std::get<std::string>(*find(dbuv_frame.provenance, "unit.power")), "DBUV");
  EXPECT_EQ(dbuv_frame.settings_sequence, report.settings_sequence);
  EXPECT_NEAR(frame_median(dbuv_frame), dbm_median + 106.99, 3.0) << "the trace comes in the selected unit";

  // The DBMV write only keeps the replay in the recording's order. In V the limits are the linear conversion of the −120 and
  // 30 dBm ends.
  auto const dbmv_report = session.write({{Id{"unit.power"}, Value{std::string{"DBMV"}}}});
  ASSERT_EQ(dbmv_report.results.size(), 1U);
  EXPECT_EQ(dbmv_report.results[0].outcome, Outcome::applied) << dbmv_report.results[0].message;
  auto const dbmv_frame = watch();
  ASSERT_EQ(dbmv_frame.channels.size(), 1U) << "the watch delivered no usable frame";
  EXPECT_EQ(dbmv_frame.channels[0].unit, "dBmV");

  auto const v_report = session.write({{Id{"unit.power"}, Value{std::string{"V"}}}});
  ASSERT_EQ(v_report.results.size(), 1U);
  EXPECT_EQ(v_report.results[0].outcome, Outcome::applied) << v_report.results[0].message;
  auto const v_frame = watch();
  ASSERT_EQ(v_frame.channels.size(), 1U) << "the watch delivered no usable frame";
  EXPECT_EQ(v_frame.channels[0].unit, "V");
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.tag == "spectrum.ref_level") {
      EXPECT_EQ(parameter.unit, "V");
      ASSERT_EQ(parameter.ranges.size(), 1U);
      EXPECT_NEAR(parameter.ranges[0].min, 2.2361452e-7, 1e-10); // 10^((−120 − 13.01)/20) V at 50 Ω
      EXPECT_NEAR(parameter.ranges[0].max, 7.071312, 1e-6);      // 10^((30 − 13.01)/20) V
    }
  }
}

// 10 Hz is the smallest span the FSH accepts.
TEST(Fsh, AnFshWindowWithStartAboveStopIsCoerced) {
  Session session{"AFshCoercesAWindowWithStartAboveStop"};
  ASSERT_TRUE(session.ok()) << session.message();
  auto const before = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  ASSERT_TRUE(find(before, "sweep.start") != nullptr && find(before, "sweep.stop") != nullptr);
  double const start0 = std::get<double>(*find(before, "sweep.start"));
  double const stop0 = std::get<double>(*find(before, "sweep.stop"));

  auto const first = session.log().size();
  auto const above = session.write({{Id{"sweep.start"}, Value{stop0 + 10e6}}});
  ASSERT_EQ(above.results.size(), 1U);
  EXPECT_EQ(above.results[0].outcome, Outcome::coerced) << above.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(above.results[0].value), stop0 + 10e6); // the read-back start of the collapsed window
  auto const sent = session.log().writes_from(first);
  ASSERT_EQ(sent.size(), 4U);
  EXPECT_EQ(sent[0], "FREQ:MODE SWE\n");    // the window write puts the instrument in the mode it needs
  EXPECT_EQ(sent[1], "FREQ:SPAN 10.000\n"); // onto the written edge, span 10 Hz
  EXPECT_TRUE(sent[2].starts_with("FREQ:CENT "));
  EXPECT_EQ(sent[3], settings_query_text);
  auto const collapsed = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(collapsed, "sweep.start")), stop0 + 10e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(collapsed, "sweep.stop")), stop0 + 10e6 + 10);

  auto const second_mark = session.log().size();
  auto const below = session.write({{Id{"sweep.stop"}, Value{start0}}});
  ASSERT_EQ(below.results.size(), 1U);
  EXPECT_EQ(below.results[0].outcome, Outcome::coerced) << below.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(below.results[0].value), start0);
  auto const sent2 = session.log().writes_from(second_mark);
  ASSERT_EQ(sent2.size(), 4U);
  EXPECT_EQ(sent2[1], "FREQ:SPAN 10.000\n");
  auto const low = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(low, "sweep.start")), start0 - 10);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(low, "sweep.stop")), start0);

  // A negative span rejects every window entry and sends no window command.
  auto const third_mark = session.log().size();
  auto const negative = session.write({{Id{"sweep.span"}, Value{-5e6}}});
  ASSERT_EQ(negative.results.size(), 1U);
  EXPECT_EQ(negative.results[0].outcome, Outcome::rejected);
  EXPECT_NE(negative.results[0].message.find("the window must end above its start"), std::string::npos);
  EXPECT_EQ(session.log().size(), third_mark) << "the rejected write sent something";

  auto const restore = session.write({{Id{"sweep.start"}, Value{start0}}, {Id{"sweep.stop"}, Value{stop0}}});
  ASSERT_EQ(restore.results.size(), 2U);
  for(auto const &result : restore.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const back = session.read({Id{"sweep.start"}, Id{"sweep.stop"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(back, "sweep.start")), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(back, "sweep.stop")), stop0);
}

// The request is in the reverse of the plugin's command order. All four shape data.
TEST(Fsh, AnFshWritesAndReadsBackTheTriggerAndTheImpedanceAndTheReference) {
  Session session{"AFshWritesAndReadsBackTheTriggerAndTheImpedanceAndTheReference"};
  ASSERT_TRUE(session.ok()) << session.message();
  std::vector<Id> const wanted{Id{"trigger.source"}, Id{"trigger.slope"}, Id{"input_impedance"}, Id{"clock.source"}};
  auto const found = session.read(wanted);
  EXPECT_EQ(std::get<std::string>(*find(found, "trigger.source")), "free_run");
  EXPECT_EQ(std::get<std::string>(*find(found, "trigger.slope")), "rising");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(found, "input_impedance")), 50.0);
  EXPECT_EQ(std::get<std::string>(*find(found, "clock.source")), "internal");
  auto const first = session.log().size();
  auto const report = session.write({{Id{"clock.source"}, Value{std::string{"external"}}},
                                     {Id{"trigger.slope"}, Value{std::string{"falling"}}},
                                     {Id{"trigger.source"}, Value{std::string{"external"}}},
                                     {Id{"input_impedance"}, Value{75.0}}});
  ASSERT_EQ(report.results.size(), 4U);
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_EQ(session.log().writes_from(first),
            (std::vector<std::string>{"INP:IMP 75\n", "TRIG:SOUR EXT\n", "TRIG:SLOP NEG\n", "ROSC:SOUR EXT\n", settings_query_text}));
  for(char const *id : {"trigger.source", "trigger.slope", "input_impedance", "clock.source"}) {
    EXPECT_NE(find(report.changed, id), nullptr) << "changed holds " << id;
  }
  EXPECT_EQ(report.settings_sequence, 2U); // the four shape data
  auto const second = session.log().size();
  auto const back = session.write({{Id{"trigger.source"}, Value{std::string{"free_run"}}},
                                   {Id{"trigger.slope"}, Value{std::string{"rising"}}},
                                   {Id{"input_impedance"}, Value{50.0}},
                                   {Id{"clock.source"}, Value{std::string{"internal"}}}});
  ASSERT_EQ(back.results.size(), 4U);
  for(auto const &result : back.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_EQ(session.log().writes_from(second),
            (std::vector<std::string>{"INP:IMP 50\n", "TRIG:SOUR IMM\n", "TRIG:SLOP POS\n", "ROSC:SOUR INT\n", settings_query_text}));
  EXPECT_EQ(back.settings_sequence, 3U);
  auto const read_back = session.read(wanted);
  EXPECT_EQ(std::get<std::string>(*find(read_back, "trigger.source")), "free_run");
  EXPECT_EQ(std::get<std::string>(*find(read_back, "trigger.slope")), "rising");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(read_back, "input_impedance")), 50.0);
  EXPECT_EQ(std::get<std::string>(*find(read_back, "clock.source")), "internal");
}

// In the hardware test's order.
TEST(Fsh, AnFshWritesAndReadsBackTheMinorSettings) {
  Session session{"AFshWritesAndReadsBackTheMinorSettings.video"}; // the video trigger held, so its level is offered
  ASSERT_TRUE(session.ok()) << session.message();
  std::vector<Id> const wanted{Id{"freq.offset"}, Id{"sweep.center_step"}, Id{"display.ref_position"}, Id{"display.scale"}, Id{"trigger.level"}};
  auto const found = session.read(wanted);
  double const offset0 = std::get<double>(*find(found, "freq.offset"));
  double const step0 = std::get<double>(*find(found, "sweep.center_step"));
  double const position0 = std::get<double>(*find(found, "display.ref_position"));
  std::string const scale0 = std::get<std::string>(*find(found, "display.scale"));
  double const level0 = std::get<double>(*find(found, "trigger.level"));

  auto const standard = session.write(standard_write());
  EXPECT_EQ(standard.results.size(), 12U);
  std::uint64_t const sequence0 = standard.settings_sequence;

  // Only the two shapes_data writes raise the sequence.
  auto const offset_mark = session.log().size();
  auto const offset_report = session.write({{Id{"freq.offset"}, Value{1000.0}}});
  ASSERT_EQ(offset_report.results.size(), 1U);
  EXPECT_EQ(offset_report.results[0].outcome, Outcome::applied) << offset_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(offset_report.results[0].value), 1000.0);
  EXPECT_NE(find(offset_report.changed, "freq.offset"), nullptr);
  EXPECT_EQ(offset_report.settings_sequence, sequence0 + 1);
  EXPECT_EQ(session.log().writes_from(offset_mark), (std::vector<std::string>{"FREQ:OFFS 1000.000\n", settings_query_text}));
  // The window replies carry the offset while it is set.
  auto const window = session.read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.center"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(window, "sweep.center")), 433.92e6 + 1000.0);

  auto const step_mark = session.log().size();
  auto const step_report = session.write({{Id{"sweep.center_step"}, Value{250000.0}}});
  ASSERT_EQ(step_report.results.size(), 1U);
  EXPECT_EQ(step_report.results[0].outcome, Outcome::applied) << step_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(step_report.results[0].value), 250000.0);
  EXPECT_NE(find(step_report.changed, "sweep.center_step"), nullptr);
  EXPECT_EQ(step_report.settings_sequence, sequence0 + 1) << "the center step shapes no data";
  EXPECT_EQ(session.log().writes_from(step_mark), (std::vector<std::string>{"FREQ:CENT:STEP 250000.000\n", settings_query_text}));

  auto const position_mark = session.log().size();
  auto const position_report = session.write({{Id{"display.ref_position"}, Value{5.0}}});
  ASSERT_EQ(position_report.results.size(), 1U);
  EXPECT_EQ(position_report.results[0].outcome, Outcome::applied) << position_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(position_report.results[0].value), 5.0);
  EXPECT_NE(find(position_report.changed, "display.ref_position"), nullptr);
  EXPECT_EQ(position_report.settings_sequence, sequence0 + 1);
  EXPECT_EQ(session.log().writes_from(position_mark), (std::vector<std::string>{"DISP:TRAC:Y:RPOS 5\n", settings_query_text}));

  auto const scale_mark = session.log().size();
  auto const scale_report = session.write({{Id{"display.scale"}, Value{std::string{"linear"}}}});
  ASSERT_EQ(scale_report.results.size(), 1U);
  EXPECT_EQ(scale_report.results[0].outcome, Outcome::applied) << scale_report.results[0].message;
  EXPECT_EQ(std::get<std::string>(scale_report.results[0].value), "linear");
  EXPECT_NE(find(scale_report.changed, "display.scale"), nullptr);
  EXPECT_EQ(scale_report.settings_sequence, sequence0 + 1);
  EXPECT_EQ(session.log().writes_from(scale_mark), (std::vector<std::string>{"DISP:TRAC:Y:SPAC LIN\n", settings_query_text}));

  auto const level_mark = session.log().size();
  auto const level_report = session.write({{Id{"trigger.level"}, Value{30.0}}});
  ASSERT_EQ(level_report.results.size(), 1U);
  EXPECT_EQ(level_report.results[0].outcome, Outcome::applied) << level_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(level_report.results[0].value), 30.0);
  EXPECT_NE(find(level_report.changed, "trigger.level"), nullptr);
  EXPECT_EQ(level_report.settings_sequence, sequence0 + 2) << "the trigger level is shapes_data";
  EXPECT_EQ(session.log().writes_from(level_mark), (std::vector<std::string>{"TRIG:LEV:VID 30\n", settings_query_text}));

  // In the reverse of the plugin's command order: the commands still go in that order.
  auto const combined_mark = session.log().size();
  auto const combined = session.write({{Id{"trigger.level"}, Value{40.0}},
                                       {Id{"display.ref_position"}, Value{6.0}},
                                       {Id{"display.scale"}, Value{std::string{"log"}}},
                                       {Id{"sweep.center_step"}, Value{500000.0}},
                                       {Id{"freq.offset"}, Value{2000.0}}});
  ASSERT_EQ(combined.results.size(), 5U);
  for(auto const &result : combined.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_EQ(combined.settings_sequence, level_report.settings_sequence + 1);
  EXPECT_EQ(session.log().writes_from(combined_mark),
            (std::vector<std::string>{"FREQ:OFFS 2000.000\n", "FREQ:CENT:STEP 500000.000\n", "DISP:TRAC:Y:SPAC LOG\n", "DISP:TRAC:Y:RPOS 6\n",
                                      "TRIG:LEV:VID 40\n", settings_query_text}));

  // Rejected with the recorded queue messages, the values kept.
  for(auto const &[id, value, command] : {std::tuple{Id{"freq.offset"}, Value{200e9}, "FREQ:OFFS 200000000000.000\n"},
                                          {Id{"trigger.level"}, Value{150.0}, "TRIG:LEV:VID 150\n"},
                                          {Id{"sweep.center_step"}, Value{0.5}, "FREQ:CENT:STEP 0.500\n"},
                                          {Id{"display.ref_position"}, Value{11.0}, "DISP:TRAC:Y:RPOS 11\n"}}) {
    auto const mark = session.log().size();
    auto const report = session.write({{id, value}});
    ASSERT_EQ(report.results.size(), 1U) << id;
    EXPECT_EQ(report.results[0].outcome, Outcome::rejected) << id << ": " << report.results[0].message;
    EXPECT_NE(report.results[0].message.find("Data out of range"), std::string::npos) << id << ": " << report.results[0].message;
    EXPECT_EQ(session.log().writes_from(mark), (std::vector<std::string>{command, settings_query_text})) << id;
  }
  auto const kept = session.read(wanted);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(kept, "freq.offset")), 2000.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(kept, "sweep.center_step")), 500000.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(kept, "display.ref_position")), 6.0);
  EXPECT_EQ(std::get<std::string>(*find(kept, "display.scale")), "log");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(kept, "trigger.level")), 40.0);

  auto const back = session.write({{Id{"freq.offset"}, Value{offset0}},
                                   {Id{"sweep.center_step"}, Value{step0}},
                                   {Id{"display.ref_position"}, Value{position0}},
                                   {Id{"display.scale"}, Value{scale0}},
                                   {Id{"trigger.level"}, Value{level0}}});
  ASSERT_EQ(back.results.size(), 5U);
  for(auto const &result : back.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const read_back = session.read(wanted);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(read_back, "freq.offset")), offset0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(read_back, "sweep.center_step")), step0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(read_back, "display.ref_position")), position0);
  EXPECT_EQ(std::get<std::string>(*find(read_back, "display.scale")), scale0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(read_back, "trigger.level")), level0);
}

// The 75 Ω setting corrects the levels: the medians differ by more than 1 dB.
TEST(Fsh, AnFshWritesTheImpedanceAndTheLevelsFollow) {
  Session session{"AFshWritesTheImpedanceAndTheLevelsFollow"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto const found = session.read({Id{"input_impedance"}});
  double const impedance0 = std::get<double>(*find(found, "input_impedance"));
  EXPECT_DOUBLE_EQ(impedance0, 50.0);
  session.write({{Id{"input_impedance"}, Value{50.0}}}); // the impedance the assertions need
  auto const measure = [&] {
    auto sink = session.fresh_sink();
    sink.idle_after_frames(1);
    EXPECT_TRUE(session.device().acquire(sink).has_value());
    return sink.frames();
  };
  auto const frames50 = measure();
  ASSERT_EQ(frames50.size(), 1U);
  auto const report = session.write({{Id{"input_impedance"}, Value{75.0}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  auto const frames75 = measure();
  ASSERT_EQ(frames75.size(), 1U);
  EXPECT_GT(std::abs(trace_median(frames75[0]) - trace_median(frames50[0])), 1.0) << "the 75 ohm setting corrects the levels";
  auto const &provenance = frames75[0].provenance;
  ASSERT_NE(find(provenance, "input_impedance"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(provenance, "input_impedance")), 75.0);
  session.write({{Id{"input_impedance"}, Value{impedance0}}});
  auto const back = session.read({Id{"input_impedance"}});
  EXPECT_DOUBLE_EQ(std::get<double>(*find(back, "input_impedance")), impedance0);
}

TEST(Fsh, APresetKeepsTheModeAndReadsTheSettingsBack) {
  for(std::string const mode : {"SAN", "NAN"}) {
    auto state = fake_state(mode.c_str());
    Session session{std::make_unique<FakeFsh>(state)};
    ASSERT_TRUE(session.ok()) << session.message();
    auto const mark = session.log().size();
    auto const done = session.device().run("preset", {}, session.sink());
    ASSERT_TRUE(done.has_value()) << done.error().message;
    auto const sent = session.log().writes_from(mark);
    EXPECT_EQ(sent.front(), "*RST\n");
    EXPECT_EQ(std::ranges::count(sent, std::string{"INST NAN\n"}), mode == "NAN" ? 1 : 0);
    EXPECT_NE(std::ranges::find(sent, std::string{mode == "NAN" ? nan_settings_query_text : settings_query_text}), sent.end());
    EXPECT_EQ(state->mode, mode);
    EXPECT_EQ(session.device().schema().streams.front().id, Id{mode == "NAN" ? "s_parameters" : "spectrum"});
  }
}

} // namespace
