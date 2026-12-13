// The hardware tests of doc/plugins/librevna.md §5: the LibreVNA on this bench behind a private LibreVNA-GUI the plugin starts itself. They skip
// unless RFBENCH_HARDWARE=1 and discovery lists the LibreVNA; with RFBENCH_RECORD_DIR set each test records to <dir>/<test>.jsonl. Every test writes
// the state it needs first and the fixture switches the outputs off at its end. Port 1 feeds port 2 through 3 dB; the advanced tests (label hardware_rf, plan P5h2) skip unless RFBENCH_RF_SETUP names the setup they need:
// librevna_thru (port 1 through 3 dB to port 2) for the S21 measurement and the test that switches the generator on.

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <print>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "librevna_internal.hpp"
#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/test_support/hw_tiers.hpp"
#include "rfbench/transport/usb_serial.hpp"
#include "test_support.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::librevna_test;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr double stimulus_dbm = -30.0; // port 1 into the LibreSDR through 3 dB

std::optional<std::filesystem::path> record_dir() {
  char const *value = std::getenv("RFBENCH_RECORD_DIR"); // NOLINT(concurrency-mt-unsafe): the bench tests are single-threaded, so getenv never races
  if (value == nullptr || std::string_view{value}.empty()) {
    return std::nullopt;
  }
  return std::filesystem::path{value};
}

double seconds_since(Clock::time_point since) { return std::chrono::duration<double>(Clock::now() - since).count(); }

// The LibreVNA on USB, opened through the driver, with its outputs off and its GUI gone at the end of every test.
class LibreVnaHardware : public ::testing::Test {
protected:
  void SetUp() override {
    if (!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    DiscoveryContext context;
    context.usb = transport::list_usb_devices();
    auto const found = driver.discover(context);
    if (found.empty()) {
      GTEST_SKIP() << "no LibreVNA (USB 1209:4121 with a serial) on the bus, or LibreVNA-GUI is not installed";
    }
    ASSERT_EQ(found.size(), 1U);
    address = found.front().address;
    serial = found.front().serial;
  }

  void TearDown() override {
    if (device != nullptr) {
      switch_outputs_off();
      device.reset();
    }
    EXPECT_EQ(count_processes_with("rfbench-librevna-"), 0) << "a private GUI of the plugin is still running";
  }

  // The tracking generator or the generator of the mode the device is in, off.
  void switch_outputs_off() {
    auto const schema = device->schema();
    if (find_parameter(schema, "generator.output") != nullptr) {
      auto const report = device->write({{"generator.output", false}}, sink);
      EXPECT_TRUE(report.has_value());
    }
  }

  Result<std::unique_ptr<Device>> open_address(std::string const &where) {
    std::string full = where;
    if (auto const dir = record_dir(); dir.has_value()) {
      std::filesystem::create_directories(dir.value());
      full += "?record=" + (dir.value() / (std::string{::testing::UnitTest::GetInstance()->current_test_info()->name()} + ".jsonl")).string();
    }
    return driver.open(full, host, sink);
  }

  void open() {
    auto opened = open_address(address);
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device = std::move(opened.value());
  }

  void write_ok(Values const &changes, char const *what) {
    auto const report = device->write(changes, sink);
    ASSERT_TRUE(report.has_value()) << what << ": " << report.error().message;
    for (auto const &result : report.value().results) {
      EXPECT_NE(result.outcome, Outcome::rejected) << what << ": " << result.id << ": " << result.message;
    }
  }

  void standard_network_analyzer_write() {
    write_ok({{"mode", Value{std::string{"network_analyzer"}}}, {"sweep.start", 400e6}, {"sweep.stop", 500e6}, {"sweep.points", std::int64_t{101}},
              {"if_bandwidth", 10e3}, {"trace[1].average_count", std::int64_t{1}}, {"generator.level", stimulus_dbm}},
             "the standard network analyzer write");
  }

  void standard_analyzer_write() {
    write_ok({{"mode", Value{std::string{"analyzer"}}}, {"sweep.center", 433.92e6}, {"sweep.span", 2e6}, {"rbw", 100e3},
              {"detector", Value{std::string{"peak"}}}, {"trace[1].average_count", std::int64_t{1}}},
             "the standard analyzer write");
  }

  // One frame: acquire returns on the pause the sink asks for after it.
  std::optional<Frame> sweep_once() {
    TestSink one;
    one.request_after_frames(1, StopReason::pause);
    auto const started = Clock::now();
    auto const acquired = device->acquire(one);
    EXPECT_TRUE(acquired.has_value()) << (acquired.has_value() ? "" : acquired.error().message);
    last_sweep_s = seconds_since(started);
    auto frames = one.received_frames();
    if (frames.empty()) {
      return std::nullopt;
    }
    return std::move(frames.front());
  }

  // Stops what a pending sweep left: acquire returns at once on idle and the device stops the acquisition.
  void settle() {
    TestSink idle;
    idle.request(StopReason::idle);
    EXPECT_TRUE(device->acquire(idle).has_value());
  }

  // The GUI clears its running flag a moment after the last point: waits up to two seconds for `sweeping` to read false.
  [[nodiscard]] bool stops_sweeping() {
    for (int attempt = 0; attempt < 20; ++attempt) {
      if (!read_bool("sweeping")) {
        return true;
      }
      std::this_thread::sleep_for(100ms);
    }
    return false;
  }

  [[nodiscard]] bool read_bool(char const *id) {
    auto const values = device->read({id}, sink);
    EXPECT_TRUE(values.has_value());
    if (!values.has_value() || values.value().empty()) {
      return true;
    }
    return std::get<bool>(values.value().front().second);
  }

  LibreVnaDriver driver;
  QuietHost host;
  TestSink sink;
  std::string address;
  std::string serial;
  std::unique_ptr<Device> device;
  double last_sweep_s = 0;
};

TEST_F(LibreVnaHardware, ALibreVnaIsDiscoveredAndOpens) {
  EXPECT_EQ(address, "librevna:" + serial);
  auto const began = Clock::now();
  open();
  std::println("[M] open took {:.2f} s", seconds_since(began));
  EXPECT_LT(seconds_since(began), 15.0);
  auto const schema = device->schema();
  EXPECT_TRUE(schema.device_label.starts_with("LibreVNA ")) << schema.device_label;
  auto const values = device->read({}, sink);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  for (auto const &parameter : schema.parameters) {
    EXPECT_NE(find_value(values.value(), parameter.id), nullptr) << "no value for " << parameter.id;
  }
  EXPECT_NE(find_value(values.value(), "sweeping"), nullptr); // a fresh GUI's mode starts running, so the value is the GUI's, not false
  for (auto const *flag : {"status.pll_unlocked", "status.level_error", "status.adc_overload"}) {
    EXPECT_NE(find_value(values.value(), flag), nullptr) << flag;
  }
}

TEST_F(LibreVnaHardware, ALibreVnaSweepsTheAnalyzerOnce) {
  open();
  standard_analyzer_write();
  auto const frame = sweep_once();
  ASSERT_TRUE(frame.has_value());
  std::println("[M] one analyzer sweep took {:.2f} s (2 MHz, RBW 100 kHz)", last_sweep_s);
  ASSERT_EQ(frame->channels.size(), 1U);
  auto const &levels = std::get<std::vector<float>>(frame->channels.front().data);
  ASSERT_EQ(levels.size(), 1001U);
  EXPECT_TRUE(std::ranges::all_of(levels, [](float level) { return std::isfinite(level); }));
  auto const &grid = std::get<Grid>(frame->x.points);
  EXPECT_NEAR(grid.start, 432.92e6, 1.0);
  EXPECT_NEAR(grid.stop, 434.92e6, 1.0);
  settle();
  EXPECT_TRUE(stops_sweeping());
}

TEST_F(LibreVnaHardware, ALibreVnaSweepsTheNetworkAnalyzerOnce) {
  open();
  standard_network_analyzer_write();
  auto const frame = sweep_once();
  ASSERT_TRUE(frame.has_value());
  std::println("[M] one network analyzer sweep took {:.2f} s (101 points, 10 kHz)", last_sweep_s);
  ASSERT_GE(frame->channels.size(), 2U);
  EXPECT_EQ(frame->channels.at(0).id, "s11");
  EXPECT_EQ(frame->channels.at(1).id, "s21");
  for (auto const &channel : frame->channels) {
    auto const &points = std::get<std::vector<std::complex<float>>>(channel.data);
    EXPECT_EQ(points.size(), 101U);
    EXPECT_TRUE(std::ranges::all_of(points, [](std::complex<float> point) { return std::isfinite(point.real()) && std::isfinite(point.imag()); }));
  }
  auto const &grid = std::get<Grid>(frame->x.points);
  EXPECT_NEAR(grid.start, 400e6, 1.0);
  EXPECT_NEAR(grid.stop, 500e6, 1.0);
  EXPECT_TRUE(frame->uncalibrated);
  settle();
  EXPECT_TRUE(stops_sweeping());
}

TEST_F(LibreVnaHardware, ALibreVnaReadsBackAndCoercesEverySetting) {
  open();
  standard_network_analyzer_write();
  auto const report = device->write({{"if_bandwidth", 0.001}, {"sweep.points", std::int64_t{1}}, {"generator.level", -90.0}}, sink);
  ASSERT_TRUE(report.has_value());
  for (auto const &result : report.value().results) {
    EXPECT_EQ(result.outcome, Outcome::coerced) << result.id;
  }
  auto const window = device->write({{"sweep.start", 500e6}, {"sweep.stop", 400e6}}, sink);
  ASSERT_TRUE(window.has_value());
  auto const values = device->read({"sweep.start", "sweep.stop"}, sink);
  ASSERT_TRUE(values.has_value());
  EXPECT_LE(std::get<double>(values.value().at(0).second), std::get<double>(values.value().at(1).second));
  standard_analyzer_write();
  auto const rbw = device->write({{"rbw", 1.0}}, sink);
  ASSERT_TRUE(rbw.has_value());
  EXPECT_EQ(rbw.value().results.front().outcome, Outcome::coerced);
  write_ok({{"rbw", 10e3}, {"detector", Value{std::string{"average"}}}, {"trace[1].mode", Value{std::string{"max_hold"}}}}, "analyzer settings");
  auto const back = device->read({"rbw", "detector", "trace[1].mode"}, sink);
  ASSERT_TRUE(back.has_value());
  EXPECT_DOUBLE_EQ(std::get<double>(back.value().at(0).second), 10e3);
  EXPECT_EQ(std::get<std::string>(back.value().at(1).second), "average");
  EXPECT_EQ(std::get<std::string>(back.value().at(2).second), "max_hold");
  write_ok({{"trace[1].mode", Value{std::string{"clear_write"}}}}, "the trace mode back");
}

TEST_F(LibreVnaHardware, ALibreVnaSwitchesModes) {
  open();
  for (auto const *mode : {"analyzer", "network_analyzer", "analyzer", "generator", "analyzer"}) {
    auto const report = device->write({{"mode", Value{std::string{mode}}}}, sink);
    ASSERT_TRUE(report.has_value()) << mode << ": " << report.error().message;
    auto const values = device->read({"mode"}, sink);
    ASSERT_TRUE(values.has_value());
    EXPECT_EQ(std::get<std::string>(values.value().front().second), mode);
    auto const schema = device->schema();
    EXPECT_EQ(find_parameter(schema, "rbw") != nullptr, std::string_view{mode} == "analyzer");
    EXPECT_EQ(find_parameter(schema, "if_bandwidth") != nullptr, std::string_view{mode} == "network_analyzer");
    EXPECT_EQ(find_parameter(schema, "generator.frequency") != nullptr, std::string_view{mode} == "generator");
  }
}

// A mode write while the continuous sweep is polled: the abandoned poll's reply must not answer the next *ESR?. The test restores the mode it found.
TEST_F(LibreVnaHardware, ALibreVnaSwitchesModesWhileASweepRuns) {
  open();
  auto const found = device->read({"mode"}, sink);
  ASSERT_TRUE(found.has_value());
  auto const found_mode = std::get<std::string>(found.value().front().second);
  struct Restore { // also when an assertion ends the test
    std::function<void()> restore;
    ~Restore() { restore(); }
    explicit Restore(std::function<void()> action) : restore{std::move(action)} {}
    Restore(Restore const &) = delete;
    Restore &operator=(Restore const &) = delete;
    Restore(Restore &&) = delete;
    Restore &operator=(Restore &&) = delete;
  } const restore{[&] { std::ignore = device->write({{"mode", Value{found_mode}}}, sink); }};
  standard_network_analyzer_write();
  auto delay = 150ms;
  for (auto const *mode : {"analyzer", "network_analyzer", "analyzer", "network_analyzer", "analyzer", "network_analyzer", "analyzer", "network_analyzer"}) {
    TestSink running;
    std::thread acquiring{[&] { std::ignore = device->acquire(running); }};
    delay += 7ms; // the stop lands in a different part of the 20 ms poll cycle every round
    std::this_thread::sleep_for(delay);
    running.request(StopReason::pause); // a write is queued: acquire returns, possibly while a poll is unanswered
    acquiring.join();
    auto const report = device->write({{"mode", Value{std::string{mode}}}}, sink);
    ASSERT_TRUE(report.has_value()) << mode << ": " << report.error().message;
    if (std::string_view{mode} == "analyzer") {
      write_ok({{"sweep.center", 433.92e6}, {"sweep.span", 2e6}, {"rbw", 100e3}}, "the analyzer window");
    }
    auto const frame = sweep_once();
    ASSERT_TRUE(frame.has_value()) << mode;
    EXPECT_EQ(frame->stream, std::string_view{mode} == "analyzer" ? "spectrum" : "s_parameters");
  }
  settle();
}

TEST_F(LibreVnaHardware, ALibreVnaWritesBackTheS12AndS22Traces) {
  open();
  standard_network_analyzer_write();
  write_ok({{"s_parameters.select", Value{std::string{"full"}}}}, "full");
  EXPECT_EQ(device->schema().streams.front().channels.size(), 4U);
  auto const full = sweep_once();
  ASSERT_TRUE(full.has_value());
  EXPECT_EQ(full->channels.size(), 4U);
  write_ok({{"s_parameters.select", Value{std::string{"forward"}}}}, "forward");
  EXPECT_EQ(device->schema().streams.front().channels.size(), 2U);
  auto const forward = sweep_once();
  ASSERT_TRUE(forward.has_value());
  EXPECT_EQ(forward->channels.size(), 2U);
  settle();
}

// P5h2 advanced tier: the test switches the generator on, which needs the setup librevna_thru (port 1 through 3 dB
// to port 2) even though it measures nothing over it; the fixture switches the output off at its end.
TEST_F(LibreVnaHardware, ALibreVnaDrivesTheTrackingGeneratorAndTheGeneratorAndLeavesThemOffAfterClose) {
  if (!test_support::rf_setup("librevna_thru")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=librevna_thru is not set: the test switches the generator on, which needs port 1 through 3 dB to port 2";
  }
  open();
  standard_analyzer_write();
  write_ok({{"generator.level", stimulus_dbm}, {"generator.port", Value{std::string{"port1"}}}, {"generator.offset", 0.0}, {"generator.output", true}},
           "the tracking generator on");
  auto const tracking = device->read({"generator.output", "generator.level", "generator.port"}, sink);
  ASSERT_TRUE(tracking.has_value());
  EXPECT_TRUE(std::get<bool>(tracking.value().at(0).second));
  EXPECT_DOUBLE_EQ(std::get<double>(tracking.value().at(1).second), stimulus_dbm);
  write_ok({{"generator.output", false}}, "the tracking generator off");
  write_ok({{"mode", Value{std::string{"generator"}}}, {"generator.frequency", 433.92e6}, {"generator.level", stimulus_dbm},
            {"generator.port", Value{std::string{"port1"}}}, {"generator.output", true}},
           "the generator on");
  auto const generating = device->read({"generator.output", "generator.frequency"}, sink);
  ASSERT_TRUE(generating.has_value());
  EXPECT_TRUE(std::get<bool>(generating.value().at(0).second));
  EXPECT_DOUBLE_EQ(std::get<double>(generating.value().at(1).second), 433.92e6);
  device.reset(); // close with the output still on: the LibreVNA stops transmitting with its session
  open();
  write_ok({{"mode", Value{std::string{"generator"}}}}, "the generator mode again");
  EXPECT_FALSE(read_bool("generator.output")) << "the output is on after close and reopen";
}

TEST_F(LibreVnaHardware, ALibreVnaCloseDuringASweepReturnsWithin200Ms) {
  open();
  write_ok({{"mode", Value{std::string{"analyzer"}}}, {"sweep.center", 433.92e6}, {"sweep.span", 2e6}, {"rbw", 13.0}}, "a long sweep");
  std::atomic<bool> acquire_ok{false};
  std::thread acquiring{[&] { acquire_ok = device->acquire(sink).has_value(); }};
  std::this_thread::sleep_for(2s);
  sink.request(StopReason::close);
  auto const began = Clock::now();
  acquiring.join();
  EXPECT_LT(seconds_since(began), 0.2) << "acquire took too long to return on close";
  auto const closing = Clock::now();
  device.reset();
  std::println("[M] the destructor took {:.3f} s", seconds_since(closing));
  EXPECT_LT(seconds_since(closing), 0.2);
}

TEST_F(LibreVnaHardware, ALibreVnaAttachesToAGuiItStarted) {
  auto const program = find_gui(default_gui_folders());
  ASSERT_TRUE(program.has_value()) << program.error().message;
  auto started = start_private_gui(program.value(), serial, host, sink);
  ASSERT_TRUE(started.has_value()) << started.error().message;
  auto &gui = started.value();
  gui.stream.reset(); // the GUI serves one connection
  auto opened = open_address("librevna:127.0.0.1:" + std::to_string(gui.port));
  EXPECT_TRUE(opened.has_value()) << (opened.has_value() ? "" : opened.error().message);
  if (opened.has_value()) {
    device = std::move(opened.value());
    EXPECT_NE(find_value(device->read({}, sink).value(), "mode"), nullptr);
    device.reset(); // the plugin does not own this GUI: it must still run
    EXPECT_TRUE(gui.process->is_running()) << "close stopped a GUI it did not start";
  }
  gui.process->stop(3s); // by the PID the process object holds
  remove_private_folder(gui.folder);
  EXPECT_FALSE(gui.process->is_running());
}

// P5h2 advanced tier: the S21 median is a measurement over the known RF path, so the test runs only with the setup
// librevna_thru.
TEST_F(LibreVnaHardware, ALibreVnaMeasuresTheThruOfPortOneToPortTwo) {
  if (!test_support::rf_setup("librevna_thru")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=librevna_thru is not set: port 1 through 3 dB to port 2 is not cabled";
  }
  open();
  standard_network_analyzer_write();
  auto const frame = sweep_once();
  ASSERT_TRUE(frame.has_value());
  auto const &s21 = std::get<std::vector<std::complex<float>>>(frame->channels.at(1).data);
  std::vector<float> levels;
  levels.reserve(s21.size());
  for (auto const &point : s21) {
    levels.push_back(20.0F * std::log10(std::abs(point)));
  }
  std::ranges::sort(levels);
  EXPECT_GT(levels.at(levels.size() / 2), -15.0F) << "the median |S21| of a thru";
  settle();
}

// What the runner reports; the test waits on frames and values.
class RunnerRecorder final : public RunnerEvents {
public:
  void schema([[maybe_unused]] Schema schema, [[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {}
  void values(Values values, std::uint64_t settings_sequence) override {
    std::scoped_lock const lock{mutex};
    sequences.push_back(settings_sequence);
    for (auto &entry : values) {
      seen.push_back(std::move(entry));
    }
    condition.notify_all();
  }
  void frame([[maybe_unused]] std::shared_ptr<Frame const> frame) override {
    std::scoped_lock const lock{mutex};
    ++frames;
    condition.notify_all();
  }
  void busy([[maybe_unused]] std::optional<Clock::time_point> until, [[maybe_unused]] std::string note) override {}
  void unresponsive([[maybe_unused]] std::optional<Clock::time_point> since) override { unresponsive_reported = true; }
  void progress([[maybe_unused]] OperationId operation, [[maybe_unused]] double fraction, [[maybe_unused]] std::string note) override {}
  void closed([[maybe_unused]] std::optional<Error> reason) override {
    std::scoped_lock const lock{mutex};
    ended = true;
    condition.notify_all();
  }

  template <class Predicate> bool wait_for(Predicate const &predicate, std::chrono::milliseconds timeout) {
    std::unique_lock lock{mutex};
    return condition.wait_for(lock, timeout, predicate);
  }

  std::mutex mutex;
  std::condition_variable condition;
  std::size_t frames = 0;
  bool ended = false;
  std::atomic<bool> unresponsive_reported{false};
  std::vector<std::uint64_t> sequences;
  Values seen;
};

TEST_F(LibreVnaHardware, ALibreVnaRunsInARunnerForSixtySeconds) {
  open();
  standard_network_analyzer_write();
  RunnerRecorder recorder;
  SteadyClock const clock;
  auto runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  auto const start = Clock::now();
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.frames >= 1; }, 15s)) << "no frame within 15 s";
  std::atomic<int> state{0};
  std::mutex failure_mutex;
  std::string failure;
  auto const remember = [&](Result<WriteReport> const &report) {
    if (!report.has_value()) {
      std::scoped_lock const lock{failure_mutex};
      failure = report.error().message;
    }
    state = report.has_value() ? 1 : 2;
  };
  runner->write({{"if_bandwidth", 20e3}}, remember);
  ASSERT_TRUE(recorder.wait_for([&] { return state.load() != 0; }, 30s));
  {
    std::scoped_lock const lock{failure_mutex};
    EXPECT_EQ(state.load(), 1) << failure;
  }
  while (seconds_since(start) < 30.0) {
    std::this_thread::sleep_for(100ms);
  }
  state = 0;
  runner->write({{"continuous", false}}, remember);
  ASSERT_TRUE(recorder.wait_for([&] { return state.load() != 0; }, 30s));
  std::this_thread::sleep_for(3s); // a sweep pending when continuous went off may still deliver
  std::size_t frames_after_off = 0;
  {
    std::scoped_lock const lock{recorder.mutex};
    frames_after_off = recorder.frames;
  }
  while (seconds_since(start) < 55.0) {
    std::this_thread::sleep_for(100ms);
  }
  {
    std::scoped_lock const lock{recorder.mutex};
    EXPECT_EQ(recorder.frames, frames_after_off) << "frames came after continuous went off";
    EXPECT_TRUE(std::ranges::is_sorted(recorder.sequences));
    EXPECT_TRUE(std::ranges::any_of(recorder.seen, [](auto const &entry) { return entry.first == "if_bandwidth" && std::get<double>(entry.second) == 20e3; }));
  }
  EXPECT_FALSE(recorder.unresponsive_reported.load());
  runner->close();
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.ended; }, 5s));
}

} // namespace
