#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <ratio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "fsh_session.hpp"

#include "rfbench/plugins/fsh/fsh_device.hpp"
#include "rfbench/test_support/latency.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::fsh;
using namespace std::chrono_literals;
using namespace rfbench::fsh_test;

double longest_gap_ms(std::vector<SteadyTime> const &times) {
  double longest = 0;
  for(std::size_t const index : std::views::iota(std::size_t{1}, times.size())) {
    longest = std::max(longest, std::chrono::duration<double, std::milli>(times[index] - times[index - 1]).count());
  }
  return longest;
}

// The trigger never comes: the mode check and INIT:CONT ON are the only writes.
TEST(Fsh, AnFshContinuousWatchWaitsForAnExternalTriggerAndDeliversNoFrame) {
  Session session{"AFshWaitsForAnExternalTriggerAndIsCancelled"};
  ASSERT_TRUE(session.ok()) << session.message();
  std::vector<Id> const wanted{Id{"trigger.source"}, Id{"trigger.slope"}, Id{"input_impedance"}, Id{"clock.source"}};
  session.read(wanted);
  auto const external = session.write({{Id{"trigger.source"}, Value{std::string{"external"}}}});
  ASSERT_EQ(external.results.size(), 1U);
  EXPECT_EQ(external.results[0].outcome, Outcome::applied) << external.results[0].message;
  auto const mark = session.log().size();
  auto sink = session.fresh_sink();
  sink.close_in(300ms);
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(sink);
  auto const took = seconds_since(begin);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::cancelled);
  EXPECT_LT(took, 0.5) << "the wait ends with the user's close";
  EXPECT_TRUE(sink.frames().empty()) << "the watch delivers no frame while it waits";
  auto const notes = sink.notes();
  EXPECT_TRUE(std::ranges::find(notes, std::string{"waiting for trigger"}) != notes.end()) << "the progress says it waits for a trigger";
  auto const reports = sink.reports();
  ASSERT_FALSE(reports.empty());
  EXPECT_TRUE(std::ranges::all_of(reports, [](double fraction) { return std::isnan(fraction); })) << "the wait is reported with no fraction";
  EXPECT_EQ(session.log().writes_from(mark), (std::vector<std::string>{"INST?\n", "INIT:CONT ON\n"})) << "the watch wrote no query while it waits";
  session.write({{Id{"continuous"}, Value{false}}}); // the instrument leaves the watch's sweep state
}

// TRIG:SOUR EXT is one of its unchecked writes; the recording's polls are the only queries while the FSH waits.
TEST(Fsh, AnFshSingleMeasurementRunsUnderTheUsersTriggerSource) {
  FshOptions options = Session::default_options();
  options.poll_interval = FshOptions{}.poll_interval; // the wait is reported by time
  Session session{"AFshWaitsForAnExternalTriggerAndIsCancelled", options};
  ASSERT_TRUE(session.ok()) << session.message();
  std::vector<Id> const wanted{Id{"trigger.source"}, Id{"trigger.slope"}, Id{"input_impedance"}, Id{"clock.source"}};
  session.read(wanted);
  session.write({{Id{"trigger.source"}, Value{std::string{"external"}}}});
  // The recording's watch comes first, so that the replay stays in step.
  auto watch = session.fresh_sink();
  watch.close_in(300ms);
  auto const watch_done = session.device().acquire(watch);
  ASSERT_FALSE(watch_done.has_value());
  EXPECT_EQ(watch_done.error().code, Code::cancelled);
  session.write({{Id{"continuous"}, Value{false}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto const mark = session.log().size();
  auto sink = session.fresh_sink();
  sink.stop_after("*ESR?\n", 18, StopReason::close, "*CLS;:INIT;*OPC\n"); // the recording holds 18 polls before its cancel
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(sink);
  auto const took = seconds_since(begin);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::cancelled);
  EXPECT_LT(took, std::chrono::duration<double>(rfbench::test_support::latency(1s)).count()) << "the polls run at their 20 ms slice";
  EXPECT_TRUE(sink.frames().empty()) << "the measurement delivers no frame while it waits";
  auto const notes = sink.notes();
  EXPECT_TRUE(std::ranges::find(notes, std::string{"waiting for trigger"}) != notes.end()) << "the progress says it waits for a trigger";
  std::vector<std::string> expected{"INST?\n", "INIT:CONT OFF\n", "TRIG:SOUR EXT\n", "*CLS;:INIT;*OPC\n"};
  expected.insert(expected.end(), 18, "*ESR?\n");
  EXPECT_EQ(session.log().writes_from(mark), expected) << "only the *ESR? polls the waiting measurement wrote";
  auto const during = session.read(wanted); // the connection answers while the FSH waits
  EXPECT_EQ(std::get<std::string>(*find(during, "trigger.source")), "external");
  auto const back_mark = session.log().size();
  auto const back = session.write({{Id{"trigger.source"}, Value{std::string{"free_run"}}}});
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;
  EXPECT_EQ(session.log().writes_from(back_mark), (std::vector<std::string>{"ABOR\n", "*CLS\n", "TRIG:SOUR IMM\n", settings_query_text}));
  auto const restored = session.read(wanted);
  EXPECT_EQ(std::get<std::string>(*find(restored, "trigger.source")), "free_run");
}

TEST(Fsh, AnFshFrameProvenanceCarriesTheTriggerAndImpedanceAndReference) {
  Session session{"AFshSweepsOnce"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(sink).has_value());
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  auto const &provenance = frames[0].provenance;
  EXPECT_EQ(std::get<std::string>(*find(provenance, "trigger.source")), "free_run");
  EXPECT_EQ(std::get<std::string>(*find(provenance, "trigger.slope")), "rising");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(provenance, "input_impedance")), 50.0);
  EXPECT_EQ(std::get<std::string>(*find(provenance, "clock.source")), "internal");
}

TEST(Fsh, AnFshContinuousSweepBecomesAFrame) {
  Session session{"AFshSweepsOnce"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto const first = session.log().size();
  auto sink = session.fresh_sink();
  sink.idle_after_frames(1);
  auto const done = session.device().acquire(sink);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  auto const sent = session.log().writes_from(first);
  ASSERT_GE(sent.size(), 6U);
  EXPECT_EQ(sent[0], "INST?\n");
  EXPECT_EQ(sent[1], "INIT:CONT ON\n");
  EXPECT_EQ(sent[2], "FORM REAL,32\n"); // written once per watch, not per frame
  // The trace is asked for again while the device's is not ready: the recorded session held empty or short blocks first.
  EXPECT_TRUE(std::all_of(sent.begin() + 3, sent.end() - 2, [](auto const &written) { return written == "TRAC:DATA? TRACE1\n"; }));
  EXPECT_EQ(sent[sent.size() - 2], "FORM ASC\n"); // the idle leaves the instrument in ASC
  EXPECT_EQ(sent.back(), "INIT:CONT ON\n");       // the front panel's normal state
  EXPECT_EQ(session.log().count_writes("*ESR?\n", ""), 0);
  EXPECT_EQ(session.log().count_writes("*CLS;:INIT;*OPC\n", ""), 0);
  auto const frames = sink.frames();
  ASSERT_EQ(frames.size(), 1U);
  Frame const &frame = frames[0];
  EXPECT_EQ(frame.stream, "spectrum");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBm");
  auto const &levels = std::get<std::vector<float>>(frame.channels[0].data);
  ASSERT_EQ(levels.size(), 631U);
  EXPECT_TRUE(std::ranges::all_of(levels, [](float level) { return std::isfinite(level); }));
  EXPECT_EQ(frame.x.unit, "Hz");
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_DOUBLE_EQ(grid.start, 432.92e6);
  EXPECT_DOUBLE_EQ(grid.stop, 434.92e6);
  EXPECT_EQ(grid.count, 631U);
  for(Parameter const &parameter : session.device().schema().parameters) {
    if(parameter.shapes_data && parameter.access != Access::write) {
      EXPECT_NE(find(frame.provenance, parameter.id), nullptr) << "provenance lacks " << parameter.id;
    }
  }
  EXPECT_LE(frame.time_start, frame.time);
  EXPECT_TRUE(frame.complete);
  EXPECT_FALSE(frame.gap);
  EXPECT_FALSE(frame.uncalibrated);
  EXPECT_FALSE(frame.overload);
  EXPECT_FALSE(frame.device_sweep_count.has_value());
}

TEST(Fsh, AnFshCloseDuringAContinuousWatchLeavesTheInstrumentSweeping) {
  Session session{"AFshSweepsOnce"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto sink = session.fresh_sink();
  sink.stop_after("TRAC:DATA? TRACE1\n", 1, StopReason::close); // while the first trace read is in progress
  auto const done = session.device().acquire(sink);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::cancelled);
  EXPECT_TRUE(sink.frames().empty()) << "the pending read is left as it is";
  auto device = session.take();
  device.reset(); // the destructor writes FORM ASC and INIT:CONT ON, the end of its watch
  auto const entries = session.log().entries();
  ASSERT_GE(entries.size(), 2U);
  EXPECT_TRUE(entries[entries.size() - 2].write);
  EXPECT_EQ(entries[entries.size() - 2].data, "FORM ASC\n");
  EXPECT_TRUE(entries.back().write);
  EXPECT_EQ(entries.back().data, "INIT:CONT ON\n");
}

TEST(Fsh, AnFshSweepInZeroSpanAndWithAnAverage) {
  Session session{"AFshSweepsInZeroSpanAndWithAnAverage"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}});
  auto arm = [&] {
    auto sink = session.fresh_sink();
    ASSERT_TRUE(session.device().run("single_sweep", {}, sink).has_value());
  };
  arm();
  auto first = session.fresh_sink();
  first.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(first).has_value());
  auto const first_frames = first.frames();
  ASSERT_EQ(first_frames.size(), 1U);
  EXPECT_EQ(first_frames[0].x.unit, "s");
  auto const &grid = std::get<Grid>(first_frames[0].x.points);
  EXPECT_DOUBLE_EQ(grid.start, 0.0);
  EXPECT_DOUBLE_EQ(grid.stop, 0.1);
  EXPECT_EQ(grid.count, 631U);
  EXPECT_EQ(std::get<std::vector<float>>(first_frames[0].channels[0].data).size(), 631U);

  session.write({{Id{"sweep.span"}, Value{2e6}},
                 {Id{"sweep_time.auto"}, Value{true}},
                 {Id{"trace[1].mode"}, Value{std::string{"average"}}},
                 {Id{"trace[1].average_count"}, Value{std::int64_t{4}}}});
  arm();
  auto second = session.fresh_sink();
  second.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(second).has_value());
  auto const second_frames = second.frames();
  ASSERT_EQ(second_frames.size(), 1U);
  EXPECT_EQ(second_frames[0].x.unit, "Hz");
  EXPECT_EQ(std::get<std::string>(*find(second_frames[0].provenance, "trace[1].mode")), "average");
  EXPECT_EQ(std::get<std::int64_t>(*find(second_frames[0].provenance, "trace[1].average_count")), 4);
  EXPECT_EQ(session.log().count_writes("*CLS;:INIT;*OPC\n", ""), 2) << "one INIT per frame, also for the average of 4 sweeps";
  EXPECT_EQ(session.log().count_writes("INIT:CONT OFF\n", ""), 2) << "the single measurement sets the sweep state it needs";
  EXPECT_EQ(session.log().count_writes("TRIG:SOUR IMM\n", ""), 2) << "and the trigger source it needs";
}

// Each phase runs on the state the earlier ones left. `continuous` is false and every measurement is armed with
// `single_sweep`, a call that sends nothing.
struct TenSeconds {
  explicit TenSeconds(Session &borrowed) : session{borrowed} {}

  void start() {
    session.write(standard_write());
    session.write({{Id{"continuous"}, Value{false}}});
    last_sequence = session.write({{Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{10.0}}}).settings_sequence;
  }
  void arm() {
    auto sink = session.fresh_sink();
    EXPECT_TRUE(session.device().run("single_sweep", {}, sink).has_value());
  }
  std::unique_ptr<TestSink> phase1() {
    arm();
    auto sink = std::make_unique<TestSink>(session.log_ptr());
    sink->idle_after_frames(1);
    EXPECT_TRUE(session.device().acquire(*sink).has_value());
    return sink;
  }
  // Acquire returns after the count-th poll and leaves the measurement pending; count is the last poll the recording kept before
  // the hardware test's next call (32 in phase 2, 33 in phase 3), or an earlier one.
  void pause(int count) {
    arm();
    auto sink = session.fresh_sink();
    sink.stop_after("*ESR?\n", count, StopReason::pause, "*CLS;:INIT;*OPC\n");
    auto const done = session.device().acquire(sink);
    EXPECT_TRUE(done.has_value()) << (done.has_value() ? "" : done.error().message);
    EXPECT_TRUE(sink.frames().empty());
  }
  std::vector<Frame> frame() {
    auto sink = session.fresh_sink();
    sink.idle_after_frames(1);
    EXPECT_TRUE(session.device().acquire(sink).has_value());
    return sink.frames();
  }
  // A read during the sweep, then its frame.
  void phase2() {
    pause(32);
    auto const values = session.read();
    EXPECT_EQ(values.size(), 48U); // every readable id of the mode
    EXPECT_EQ(frame().size(), 1U);
  }
  // A write of rbw during the sweep: its report and the next frames.
  std::pair<WriteReport, std::vector<Frame>> phase3() {
    pause(33);
    auto const before = session.log().size();
    auto report = session.write({{Id{"rbw"}, Value{10e3}}});
    aborts = session.log().writes_from(before);
    arm(); // the write aborted the measurement
    return {report, frame()};
  }
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members) the fixture borrows the session the test owns; a pointer member would only add a check that can never fail
  Session &session;
  std::uint64_t last_sequence = 0;
  std::vector<std::string> aborts;
};

TEST(Fsh, AnFshLongSweepReportsProgressAndNoBusy) {
  FshOptions options = Session::default_options();
  options.poll_interval = 2ms; // the progress is reported by time, so the sweep takes its time
  Session session{"AFshSweepOfTenSecondsReportsProgress", options};
  ASSERT_TRUE(session.ok()) << session.message();
  TenSeconds run{session};
  run.start();
  auto const sink = run.phase1();
  ASSERT_EQ(sink->frames().size(), 1U);
  auto const reports = sink->reports();
  ASSERT_GE(reports.size(), 2U);
  EXPECT_TRUE(std::ranges::is_sorted(reports));
  EXPECT_TRUE(std::ranges::all_of(reports, [](double fraction) { return fraction >= 0 && fraction <= 0.99; }));
  EXPECT_EQ(sink->busy_count(), 0U);
}

TEST(Fsh, AnFshWriteDuringASweepAbortsItAndDropsTheFrame) {
  Session session{"AFshSweepOfTenSecondsReportsProgress"};
  ASSERT_TRUE(session.ok()) << session.message();
  TenSeconds run{session};
  run.start();
  run.phase1();
  run.phase2();
  auto const [report, frames] = run.phase3();
  std::vector<std::string> const expected_head{"ABOR\n", "*CLS\n", "BAND 10000\n"};
  ASSERT_GE(run.aborts.size(), 3U);
  EXPECT_TRUE(std::equal(expected_head.begin(), expected_head.end(), run.aborts.begin())) << "ABOR and *CLS come before BAND 10000";
  EXPECT_EQ(report.settings_sequence, run.last_sequence + 1);
  ASSERT_EQ(frames.size(), 1U) << "no frame of the aborted measurement";
  EXPECT_EQ(frames[0].settings_sequence, report.settings_sequence);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(frames[0].provenance, "rbw")), 10e3);
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), 1);
}

TEST(Fsh, AnFshWriteOfContinuousAndReadDuringASweepKeepIt) {
  Session session{"AFshSweepOfTenSecondsReportsProgress"};
  ASSERT_TRUE(session.ok()) << session.message();
  TenSeconds run{session};
  run.start();
  run.phase1();
  // phase 2: the read during the sweep neither aborts it nor starts another
  run.pause(32);
  auto const inits_before = session.log().count_writes("*CLS;:INIT;*OPC\n", "");
  auto const first = session.log().size();
  auto const values = session.read();
  EXPECT_FALSE(values.empty());
  for(auto const &written : session.log().writes_from(first)) {
    EXPECT_NE(written, "ABOR\n");
  }
  EXPECT_EQ(run.frame().size(), 1U);
  EXPECT_EQ(session.log().count_writes("*CLS;:INIT;*OPC\n", ""), inits_before) << "the paused measurement is finished without a second INIT";
  run.phase3();
  // phase 4: continuous off alone keeps the paused sweep
  run.pause(5);
  auto const aborts = session.log().count_writes("ABOR\n", "");
  auto const inits = session.log().count_writes("*CLS;:INIT;*OPC\n", "");
  auto const report = session.write({{Id{"continuous"}, Value{false}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::applied);
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), aborts);
  EXPECT_EQ(run.frame().size(), 1U);
  EXPECT_EQ(session.log().count_writes("*CLS;:INIT;*OPC\n", ""), inits) << "no second INIT for the paused measurement";
}

TEST(Fsh, AnFshWithContinuousOffMeasuresOnlyWhenArmed) {
  Session session{"AFshSweepOfTenSecondsReportsProgress"};
  ASSERT_TRUE(session.ok()) << session.message();
  TenSeconds run{session};
  run.start();
  run.phase1();
  run.phase2();
  run.phase3();
  run.pause(5);
  session.write({{Id{"continuous"}, Value{false}}});
  ASSERT_EQ(run.frame().size(), 1U);
  auto const first = session.log().size();
  auto idle = session.fresh_sink();
  EXPECT_TRUE(session.device().acquire(idle).has_value());
  EXPECT_TRUE(idle.frames().empty());
  EXPECT_EQ(session.log().writes_from(first), std::vector<std::string>{"INST?\n"}) << "a stopped analyzer only checks its mode";
  auto const armed = session.device().run("single_sweep", {}, session.sink());
  ASSERT_TRUE(armed.has_value());
  EXPECT_EQ(run.frame().size(), 1U);
  auto const unknown = session.device().run("nothing", {}, session.sink());
  ASSERT_FALSE(unknown.has_value());
  EXPECT_EQ(unknown.error().code, Code::invalid_argument);
}

// A late reply must never become the next query's: the marker save query once read the INST? reply "SAN".
TEST(Fsh, AnFshPauseDuringAQueryReadsItsReply) {
  Session session{"AFshSweepsOnce.quiet"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto paused = session.fresh_sink();
  paused.stop_after("INST?\n", 1, StopReason::pause);
  auto const mark = session.log().size();
  ASSERT_TRUE(session.device().acquire(paused).has_value());
  auto const entries = session.log().entries();
  auto const asked = std::ranges::find_if(entries.begin() + static_cast<std::ptrdiff_t>(mark), entries.end(),
                                          [](Entry const &entry) { return entry.write && entry.data == "INST?\n"; });
  ASSERT_NE(asked, entries.end());
  ASSERT_NE(std::next(asked), entries.end()) << "the INST? reply is read before the call returns";
  EXPECT_FALSE(std::next(asked)->write);
  EXPECT_EQ(std::next(asked)->data, "SAN\n");
}

TEST(Fsh, AnFshPauseDuringASweepLeavesItPending) {
  Session session{"AFshSweepsOnce.quiet"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  auto paused = session.fresh_sink();
  paused.stop_after("TRAC:DATA? TRACE1\n", 1, StopReason::pause);
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(paused);
  // The call waited for the sweep (~120 ms at the recorded sweep time) before the query, and the pause ended it before the
  // block read.
  EXPECT_GE(seconds_since(begin), 0.1);
  ASSERT_TRUE(done.has_value()) << done.error().message;
  EXPECT_TRUE(paused.frames().empty());
  auto const before = session.log().entries();
  ASSERT_FALSE(before.empty());
  EXPECT_TRUE(before.back().write);
  EXPECT_EQ(before.back().data, "TRAC:DATA? TRACE1\n");
  auto const mark = session.log().size();
  auto resumed = session.fresh_sink();
  resumed.idle_after_frames(1);
  ASSERT_TRUE(session.device().acquire(resumed).has_value());
  auto const entries = session.log().entries();
  ASSERT_GT(entries.size(), mark);
  EXPECT_FALSE(entries[mark].write) << "the pending query is read, not re-written before its reply";
  EXPECT_EQ(resumed.frames().size(), 1U);
  // The watch's start and the idle end of the resumed call.
  EXPECT_EQ(session.log().count_writes("INIT:CONT ON\n", ""), 2);
  // 50 ms, one tick of Windows' 15.6 ms timer, and a loaded machine
  EXPECT_LE(longest_gap_ms(resumed.stop_times()), static_cast<double>(rfbench::test_support::latency(80ms).count()))
      << "stop checks are at most 50 ms apart";
}

TEST(Fsh, AnFshCloseDuringASweepReturnsAtOnceAndTheDestructorAbortsAndResumes) {
  Session session{"AFshCloseDuringASweepReturnsWithin200Ms"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{30.0}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto sink = session.fresh_sink();
  sink.stop_after("*ESR?\n", 1, StopReason::close);
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(sink);
  EXPECT_LT(std::chrono::steady_clock::now() - begin, rfbench::test_support::latency(50ms));
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::cancelled);
  auto device = session.take();
  device.reset(); // the destructor writes and reads nothing
  auto const entries = session.log().entries();
  ASSERT_FALSE(entries.empty());
  EXPECT_TRUE(entries.back().write);
  EXPECT_EQ(entries.back().data, "INIT:CONT ON\n");
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), 1);
}

TEST(Fsh, AnFshSweepOlderThanItsLimitReturnsATimeoutWithoutAbort) {
  FshOptions options = Session::default_options();
  options.sweep_limit_floor = 0ms;
  options.reply_limit = FshOptions{}.reply_limit; // the sweep's own limit is the shorter one
  options.poll_interval = FshOptions{}.poll_interval;
  Session session{"AFshSweepsInZeroSpanAndWithAnAverage.late", options};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto sink = session.fresh_sink();
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(sink);
  double const took = seconds_since(begin);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::timeout) << done.error().message;
  double const two_t = 2 * (0.1 + 0.3);
  EXPECT_GE(took, two_t);
  EXPECT_LE(took, two_t + 0.11);
  EXPECT_EQ(session.log().count_writes("ABOR\n", ""), 0) << "a late sweep is not aborted";
}

TEST(Fsh, AnFshReplyLostAfterTheStatusQueryEndsTheMeasurement) {
  Session session{"AFshSweepsInZeroSpanAndWithAnAverage.lostreply"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto sink = session.fresh_sink();
  auto const begin = std::chrono::steady_clock::now();
  auto const done = session.device().acquire(sink);
  double const took = seconds_since(begin);
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error().code, Code::timeout) << done.error().message;
  EXPECT_GE(took, 0.5); // the reply limit of the session's options
  EXPECT_LE(took, std::chrono::duration<double>(rfbench::test_support::latency(700ms)).count());
  auto const mark = session.log().size();
  auto again = session.fresh_sink();
  auto const second_attempt = session.device().acquire(again); // the replay holds no further exchange: only the first write matters
  (void)second_attempt;
  auto const sent = session.log().writes_from(mark);
  ASSERT_FALSE(sent.empty());
  EXPECT_EQ(sent.front(), "INST?\n") << "*ESR? bit 0 is cleared: nothing is left to poll";
}

// A write paused the acquire after the flags query and before its reply; then the device stops answering.
TEST(Fsh, AnFshSettleTimeoutAfterTheStatusQueryEndsTheMeasurement) {
  Session session{"AFshSweepsInZeroSpanAndWithAnAverage.lostreply"};
  ASSERT_TRUE(session.ok()) << session.message();
  session.write(standard_write());
  session.write({{Id{"continuous"}, Value{false}}});
  session.write({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}});
  auto arm_sink = session.fresh_sink();
  ASSERT_TRUE(session.device().run("single_sweep", {}, arm_sink).has_value());
  auto paused = session.fresh_sink();
  paused.stop_after("STAT:QUES?;:STAT:QUES:POW?\n", 1, StopReason::pause, "*CLS;:INIT;*OPC\n");
  ASSERT_TRUE(session.device().acquire(paused).has_value());
  EXPECT_TRUE(paused.frames().empty());
  auto const begin = std::chrono::steady_clock::now();
  auto const settled = session.device().read({}, session.sink());
  double const took = seconds_since(begin);
  ASSERT_FALSE(settled.has_value());
  EXPECT_EQ(settled.error().code, Code::timeout) << settled.error().message;
  EXPECT_GE(took, 0.5); // the reply limit of the session's options
  EXPECT_LE(took, std::chrono::duration<double>(rfbench::test_support::latency(700ms)).count());
  auto const mark = session.log().size();
  auto again = session.fresh_sink();
  auto const second_attempt = session.device().acquire(again); // the replay holds no further exchange: only the first write matters
  (void)second_attempt;
  auto const sent = session.log().writes_from(mark);
  ASSERT_FALSE(sent.empty());
  EXPECT_EQ(sent.front(), "INST?\n") << "the measurement ended with the flags reply; the next acquire starts a new one";
}

TEST(Fsh, TheProductWaitsFiveSecondsForAReply) {
  FshOptions const options;
  EXPECT_EQ(options.reply_limit, 5s);
  EXPECT_EQ(options.poll_interval, 20ms);
  EXPECT_EQ(options.mode_reply_wait, 1s);
}

} // namespace
