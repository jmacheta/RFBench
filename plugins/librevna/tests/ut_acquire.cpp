// acquire of the librevna plugin: single sweeps polled, frames, pause, idle, stalls, lost devices and status polls (doc/plugins/librevna.md
// §2d). The replies of the fake GUI are scripted from the document, not recorded; the trace of the first analyzer sweep is the reply the
// bench unit gave to `SA:TRAC:DATA?` (tests/data/SaTraceReply.txt).

#include <algorithm>
#include <chrono>
#include <complex>
#include <fstream>
#include <functional>
#include <sstream>
#include <thread>

#include <gtest/gtest.h>

#include "test_support.hpp"

namespace {

using namespace rfbench::librevna_test;

bool wait_until(std::function<bool()> const &condition, std::chrono::milliseconds limit = 5s) {
  auto const end = std::chrono::steady_clock::now() + limit;
  while (!condition()) {
    if (std::chrono::steady_clock::now() > end) {
      return false;
    }
    std::this_thread::sleep_for(2ms);
  }
  return true;
}

std::string recorded_trace() {
  std::ifstream const file{std::filesystem::path{RFBENCH_UT_LIBREVNA_DATA} / "SaTraceReply.txt"};
  std::stringstream text;
  text << file.rdbuf();
  std::string reply = text.str();
  while (reply.ends_with('\n')) {
    reply.pop_back();
  }
  return reply;
}

// An attached GUI, connected; the continuous flag is off so that acquire sweeps only when a test arms it.
void attach(Session &session, std::string mode, LibreVnaOptions options = test_options()) {
  session.gui->connected = "209D30805532";
  session.gui->mode = std::move(mode);
  ASSERT_TRUE(session.open_attached(std::move(options)));
  ASSERT_TRUE(session.write({{"continuous", false}}).has_value());
}

// Runs acquire on a thread; the result is there once `finished` is true.
class AcquireThread {
public:
  AcquireThread(Device &device, Sink &sink) : worker{[this, &device, &sink] {
    result = device.acquire(sink);
    finished = true;
  }} {}
  AcquireThread(AcquireThread const &) = delete;
  AcquireThread &operator=(AcquireThread const &) = delete;
  AcquireThread(AcquireThread &&) = delete;
  AcquireThread &operator=(AcquireThread &&) = delete;
  ~AcquireThread() { worker.join(); }

  std::atomic<bool> finished{false};
  Result<void> result;

private:
  std::thread worker;
};

TEST(LibreVna, ALibreVnaSweepsOnceInTheAnalyzerMode) {
  Session session;
  session.gui->sa_start = 432920000;
  session.gui->sa_stop = 434920000;
  session.gui->trace_reply = recorded_trace();
  attach(session, "SA");
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  auto const before = session.gui->command_count();
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.gui->commands_from(before),
            (Commands{"SA:ACQ:STOP", "SA:ACQ:SINGLE TRUE", "SA:ACQ:RUN", "SA:ACQ:FIN?", "SA:ACQ:FIN?", "SA:TRAC:DATA? PORT1", "DEV:STA:ADCOVER?"}));
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  Frame const &frame = frames.front();
  EXPECT_EQ(frame.stream, "spectrum");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels.front().id, "trace[1]");
  EXPECT_EQ(frame.channels.front().unit, "dBm");
  auto const &levels = std::get<std::vector<float>>(frame.channels.front().data);
  ASSERT_EQ(levels.size(), 1001U);
  EXPECT_FLOAT_EQ(levels.front(), -105.021F);
  EXPECT_FLOAT_EQ(levels.back(), -100.307F);
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_EQ(grid.start, 432920000);
  EXPECT_EQ(grid.stop, 434920000);
  EXPECT_EQ(grid.count, 1001U);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_EQ(frame.settings_sequence, 1U);
  EXPECT_FALSE(frame.uncalibrated); // the analyzer applies no user calibration
  EXPECT_FALSE(frame.overload);
  EXPECT_EQ(std::get<double>(*find_value(frame.provenance, "rbw")), 10000);
  EXPECT_EQ(std::get<std::string>(*find_value(frame.provenance, "mode")), "analyzer");
  EXPECT_LE(frame.time_start, frame.time);
  auto const values = session.read_all();
  EXPECT_FALSE(std::get<bool>(*find_value(values.value(), "sweeping")));
}

TEST(LibreVna, ALibreVnaSweepsOnceInTheNetworkAnalyzerMode) {
  Session session;
  attach(session, "VNA");
  ASSERT_TRUE(session.write({{"s_parameters.select", Value{std::string{"forward"}}}, {"sweep.start", 400e6}, {"sweep.stop", 500e6},
                             {"sweep.points", std::int64_t{101}}}).has_value());
  session.gui->calibration = "None";
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  auto const before = session.gui->command_count();
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.gui->commands_from(before),
            (Commands{"VNA:ACQ:STOP", "VNA:ACQ:SINGLE TRUE", "VNA:ACQ:RUN", "VNA:ACQ:FIN?", "VNA:ACQ:FIN?", "VNA:TRAC:DATA? S11", "VNA:TRAC:DATA? S21", "DEV:STA:ADCOVER?"}));
  auto const frames = session.sink.received_frames();
  ASSERT_EQ(frames.size(), 1U);
  Frame const &frame = frames.front();
  EXPECT_EQ(frame.stream, "s_parameters");
  ASSERT_EQ(frame.channels.size(), 2U);
  EXPECT_EQ(frame.channels.at(0).id, "s11");
  EXPECT_EQ(frame.channels.at(1).id, "s21");
  EXPECT_EQ(frame.channels.at(0).unit, "");
  auto const &s11 = std::get<std::vector<std::complex<float>>>(frame.channels.at(0).data);
  ASSERT_EQ(s11.size(), 101U);
  EXPECT_FLOAT_EQ(s11.at(1).real(), 0.1F);
  EXPECT_FLOAT_EQ(s11.at(1).imag(), -0.03F);
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_EQ(grid.start, 400e6);
  EXPECT_EQ(grid.stop, 500e6);
  EXPECT_EQ(grid.count, 101U);
  EXPECT_TRUE(frame.uncalibrated);
  EXPECT_EQ(frame.settings_sequence, session.sink.received_frames().front().settings_sequence);
  EXPECT_NE(find_value(frame.provenance, "if_bandwidth"), nullptr);
}

TEST(LibreVna, AFrameOfACalibratedGuiIsNotUncalibrated) {
  Session session;
  session.gui->calibration = "SOLT";
  attach(session, "VNA");
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  ASSERT_EQ(session.sink.received_frames().size(), 1U);
  EXPECT_FALSE(session.sink.received_frames().front().uncalibrated);
  EXPECT_EQ(session.sink.received_frames().front().channels.size(), 4U); // the GUI's four traces
}

TEST(LibreVna, AFrameOfANonUniformAxisCarriesTheFrequencyList) {
  Session session;
  session.gui->trace_reply = "[1000,-90],[2000,-91],[4000,-92]";
  attach(session, "SA");
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const frames = session.sink.received_frames();
  auto const &points = std::get<std::vector<double>>(frames.front().x.points);
  EXPECT_EQ(points, (std::vector<double>{1000, 2000, 4000}));
}

TEST(LibreVna, ALibreVnaPreparesTheGuiOnceForItsSweeps) {
  Session session;
  session.gui->single_vna = false;
  session.gui->sweep = "POWER";
  session.gui->sweep_type = "LOG";
  attach(session, "VNA");
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  auto const before = session.gui->command_count();
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  Commands const first_sweep = session.gui->commands_from(before);
  EXPECT_EQ(Commands(first_sweep.begin(), first_sweep.begin() + 5), (Commands{"VNA:ACQ:STOP", "VNA:ACQ:SINGLE TRUE", "VNA:SWEEP FREQUENCY", "VNA:SWEEPTYPE LIN", "VNA:ACQ:RUN"}));
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  auto const second = session.gui->command_count();
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.gui->commands_from(second).front(), "VNA:ACQ:RUN");
  EXPECT_EQ(session.sink.received_frames().size(), 2U);
}

TEST(LibreVna, ALibreVnaSweepsContinuouslyUntilItIsToldToStop) {
  Session session;
  attach(session, "SA");
  ASSERT_TRUE(session.write({{"continuous", true}}).has_value());
  session.sink.request_after_frames(3, StopReason::idle);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 3U);
  EXPECT_EQ(session.gui->runs(), 3);
  EXPECT_EQ(session.gui->commands().back(), "DEV:STA:ADCOVER?"); // idle with nothing pending sends nothing
}

TEST(LibreVna, AnAcquireWithNothingToSweepOnlyPollsTheStatusAndReturns) {
  Session session;
  attach(session, "SA", test_options(0ms));
  auto const before = session.gui->command_count();
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.gui->commands_from(before), (Commands{"DEV:MODE?", "DEV:STA:UNLO?", "DEV:STA:UNLEV?", "DEV:CONN?"}));
  EXPECT_TRUE(session.sink.received_frames().empty());
  Session network;
  attach(network, "VNA", test_options(0ms));
  auto const first = network.gui->command_count();
  ASSERT_TRUE(network.device->acquire(network.sink).has_value());
  EXPECT_EQ(network.gui->commands_from(first), (Commands{"DEV:MODE?", "DEV:STA:UNLO?", "DEV:STA:UNLEV?", "DEV:CONN?", "VNA:CAL:ACTIVE?"}));
}

TEST(LibreVna, ALibreVnaReturnsOnPauseWithTheSweepPendingAndDeliversItNext) {
  Session session;
  session.gui->polls_per_sweep = 100000;
  attach(session, "SA");
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  {
    AcquireThread acquire{*session.device, session.sink};
    ASSERT_TRUE(wait_until([&] { return session.gui->runs() == 1; }));
    session.sink.request(StopReason::pause);
    ASSERT_TRUE(wait_until([&] { return acquire.finished.load(); }));
    EXPECT_TRUE(acquire.result.has_value());
  }
  EXPECT_TRUE(session.sink.received_frames().empty());
  session.sink.request(StopReason::none);
  auto const values = session.read_all(); // a read during the pending sweep leaves it pending
  ASSERT_TRUE(values.has_value());
  EXPECT_TRUE(std::get<bool>(*find_value(values.value(), "sweeping")));
  session.gui->finish_soon();
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 1U);
  EXPECT_EQ(session.gui->runs(), 1); // the pending sweep was read, no second one started
}

TEST(LibreVna, ALibreVnaStopsTheSweepOnIdle) {
  Session session;
  session.gui->polls_per_sweep = 100000;
  attach(session, "SA");
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  {
    AcquireThread acquire{*session.device, session.sink};
    ASSERT_TRUE(wait_until([&] { return session.gui->runs() == 1; }));
    session.sink.request(StopReason::idle);
    ASSERT_TRUE(wait_until([&] { return acquire.finished.load(); }));
    EXPECT_TRUE(acquire.result.has_value());
  }
  Commands const sent = session.gui->commands();
  EXPECT_EQ(sent.back(), "SA:ACQ:STOP");
  EXPECT_TRUE(session.sink.received_frames().empty());
  session.sink.request(StopReason::none);
  auto const before = session.gui->command_count();
  ASSERT_TRUE(session.write({{"rbw", 50e3}}).has_value());
  EXPECT_NE(session.gui->commands_from(before).front(), "SA:ACQ:STOP"); // nothing pending, nothing running: no stop first
}

TEST(LibreVna, ALibreVnaDropsAPendingSweepOnAShapesDataWrite) {
  Session session;
  session.gui->polls_per_sweep = 100000;
  attach(session, "SA");
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  {
    AcquireThread acquire{*session.device, session.sink};
    ASSERT_TRUE(wait_until([&] { return session.gui->runs() == 1; }));
    session.sink.request(StopReason::pause);
    ASSERT_TRUE(wait_until([&] { return acquire.finished.load(); }));
  }
  session.sink.request(StopReason::none);
  auto const before = session.gui->command_count();
  ASSERT_TRUE(session.write({{"continuous", true}}).has_value());
  EXPECT_EQ(session.gui->command_count(), before); // a copy changes nothing on the device
  ASSERT_TRUE(session.write({{"sweep.center", 150e6}}).has_value());
  EXPECT_EQ(session.gui->commands_from(before).front(), "SA:ACQ:STOP");
  session.gui->polls_per_sweep = 1;
  session.sink.request_after_frames(1, StopReason::idle);
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.gui->runs(), 2); // the next acquire started a new sweep
  EXPECT_EQ(session.sink.received_frames().size(), 1U);
}

TEST(LibreVna, ALibreVnaTimesOutAStalledSweep) {
  Session session;
  session.gui->stalled = true;
  attach(session, "SA", test_options(10s, 400ms));
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  auto const result = session.device->acquire(session.sink);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::timeout);
  EXPECT_EQ(session.gui->commands().back(), "SA:ACQ:STOP");
  auto const values = session.read_all();
  EXPECT_FALSE(std::get<bool>(*find_value(values.value(), "sweeping")));
}

TEST(LibreVna, ALibreVnaStopsAndStartsASweepThatDoesNotStartOnce) {
  Session session;
  session.gui->lost_runs = 1;
  session.gui->polls_per_sweep = 3;
  attach(session, "SA", test_options(10s, 60s, 300ms));
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  auto const before = session.gui->command_count();
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_EQ(session.sink.received_frames().size(), 1U);
  Commands const sent = session.gui->commands_from(before);
  EXPECT_EQ(std::ranges::count(sent, std::string{"SA:ACQ:RUN"}), 2); // the second RUN follows a STOP
  EXPECT_EQ(std::ranges::count(sent, std::string{"SA:ACQ:STOP"}), 2); // the first before the sweep of a session, the second before the restart
}

TEST(LibreVna, ALibreVnaRestartsAStalledStartOnlyOnceAndThenTimesOut) {
  Session session;
  session.gui->lost_runs = 2;
  attach(session, "SA", test_options(10s, 700ms, 200ms));
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  auto const result = session.device->acquire(session.sink);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::timeout);
  EXPECT_EQ(std::ranges::count(session.gui->commands(), std::string{"SA:ACQ:RUN"}), 2);
}

TEST(LibreVna, ALibreVnaReportsTheProgressOfASweep) {
  Session session;
  session.gui->polls_per_sweep = 50; // 50 polls of 20 ms
  attach(session, "SA");
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const reports = session.sink.received_reports();
  ASSERT_GE(reports.size(), 2U);
  EXPECT_TRUE(std::ranges::is_sorted(reports));
  EXPECT_GT(reports.back(), 0.5);
  EXPECT_LE(reports.back(), 1.0);
}

TEST(LibreVna, ALibreVnaReportsAGuiThatEndedAsDisconnected) {
  Session session;
  session.gui->end_on_run = true;
  attach(session, "SA");
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  auto const result = session.device->acquire(session.sink);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::disconnected);
}

TEST(LibreVna, ALibreVnaReportsAnUnpluggedLibreVnaAsDisconnected) {
  Session status;
  attach(status, "SA", test_options(0ms));
  status.gui->connected = "Not connected";
  auto const polled = status.device->acquire(status.sink);
  ASSERT_FALSE(polled.has_value());
  EXPECT_EQ(polled.error().code, Code::disconnected);
  Session sweep;
  sweep.gui->unplug_on_run = true;
  sweep.gui->stalled = true;
  attach(sweep, "SA");
  ASSERT_TRUE(sweep.device->run("single_sweep", {}, sweep.sink).has_value());
  auto const swept = sweep.device->acquire(sweep.sink);
  ASSERT_FALSE(swept.has_value());
  EXPECT_EQ(swept.error().code, Code::disconnected);
}

TEST(LibreVna, ALibreVnaRejectsATraceReplyThatIsNoListOfPoints) {
  Session session;
  session.gui->trace_reply = "[1,2],[3]";
  attach(session, "SA");
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  auto const result = session.device->acquire(session.sink);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::device_error);
  EXPECT_NE(result.error().message.find("[1,2],[3]"), std::string::npos);
  EXPECT_TRUE(session.sink.received_frames().empty());
  session.gui->trace_reply = "[1,2,3],[4,5,6]"; // three numbers where the analyzer has two
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  EXPECT_FALSE(session.device->acquire(session.sink).has_value());
}

TEST(LibreVna, APollOfTheStatusReportsWhatTheGuiChanged) {
  Session session;
  attach(session, "VNA", test_options(0ms));
  session.gui->pll_unlocked = true;
  session.gui->calibration = "SOLT";
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const changes = session.sink.received_changes();
  ASSERT_EQ(changes.size(), 1U);
  EXPECT_EQ(std::get<bool>(*find_value(changes.front().first, "status.pll_unlocked")), true);
  EXPECT_EQ(std::get<std::string>(*find_value(changes.front().first, "calibration.active")), "SOLT");
  EXPECT_EQ(changes.front().second, 2U); // a calibration is a shapes_data change
  EXPECT_EQ(session.sink.schema_changes.load(), 0);
}

TEST(LibreVna, APollOfTheStatusReportsAModeTheUserChangedAsASchemaChange) {
  Session session;
  attach(session, "VNA", test_options(0ms));
  session.gui->mode = "SA";
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  auto const changes = session.sink.received_changes();
  ASSERT_EQ(changes.size(), 1U);
  EXPECT_EQ(std::get<std::string>(*find_value(changes.front().first, "mode")), "analyzer");
  EXPECT_EQ(session.sink.schema_changes.load(), 1);
  EXPECT_NE(find_parameter(session.device->schema(), "rbw"), nullptr);
}

TEST(LibreVna, TheGeneratorModeDeliversNoFrames) {
  Session session;
  attach(session, "GEN");
  ASSERT_TRUE(session.device->acquire(session.sink).has_value());
  EXPECT_TRUE(session.sink.received_frames().empty());
  EXPECT_EQ(session.gui->runs(), 0);
}

TEST(LibreVna, ALibreVnaClosesDuringASweepWithOnlyTheDisconnect) {
  Session session;
  session.gui->polls_per_sweep = 100000;
  attach(session, "SA");
  ASSERT_TRUE(session.device->run("single_sweep", {}, session.sink).has_value());
  {
    AcquireThread acquire{*session.device, session.sink};
    ASSERT_TRUE(wait_until([&] { return session.gui->runs() == 1; }));
    session.sink.request(StopReason::close);
    ASSERT_TRUE(wait_until([&] { return acquire.finished.load(); }));
    EXPECT_EQ(acquire.result.error().code, Code::cancelled);
  }
  auto const before = session.gui->command_count();
  auto const began = std::chrono::steady_clock::now();
  session.device.reset();
  EXPECT_LT(std::chrono::steady_clock::now() - began, 200ms);
  EXPECT_TRUE(session.gui->commands_from(before).empty()); // the GUI was connected before open: nothing is disconnected
}

} // namespace
