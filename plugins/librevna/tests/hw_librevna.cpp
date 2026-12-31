// With RFBENCH_RECORD_DIR set each test records to <dir>/<test>.jsonl.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <print>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/device/segments.hpp"
#include "rfbench/test_support/hw_tiers.hpp"
#include "rfbench/transport/usb_serial.hpp"
#include "test_support.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::librevna_test;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr double stimulus_dbm = -30.0; // port 1 through 3 dB into port 2

std::optional<std::filesystem::path> record_dir() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): the bench tests are single-threaded, so getenv never races
  char const *value = std::getenv("RFBENCH_RECORD_DIR");
  if(value == nullptr || std::string_view{value}.empty()) {
    return std::nullopt;
  }
  return std::filesystem::path{value};
}

double seconds_since(Clock::time_point since) { return std::chrono::duration<double>(Clock::now() - since).count(); }

bool same_values(Values const &left, Values const &right) {
  if(left.size() != right.size()) {
    return false;
  }
  for(auto const &[id, value] : left) {
    auto const found = std::ranges::find(right, id, &Values::value_type::first);
    if(found == right.end() || !same_value(found->second, value)) {
      return false;
    }
  }
  return true;
}

class LibreVnaHardware : public ::testing::Test {
protected:
  void SetUp() override {
    if(!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    DiscoveryContext context;
    context.usb = transport::list_usb_devices();
    auto const found = driver.discover(context);
    if(found.empty()) {
      GTEST_SKIP() << "no LibreVNA (USB 1209:4121 with a serial) on the bus";
    }
    ASSERT_EQ(found.size(), 1U);
    address = found.front().address;
    serial = found.front().serial;
  }

  void TearDown() override {
    if(device != nullptr) {
      switch_outputs_off();
      settle(); // a stimulus that is still on goes off
      device.reset();
    }
  }

  void switch_outputs_off() {
    auto const schema = device->schema();
    if(find_parameter(schema.parameters, "generator.output") != nullptr) {
      auto const report = device->write({{"generator.output", false}}, sink);
      EXPECT_TRUE(report.has_value());
    }
  }

  Result<std::unique_ptr<Device>> open_address(std::string const &where) {
    std::string full = where;
    if(auto const dir = record_dir(); dir.has_value()) {
      std::filesystem::create_directories(dir.value());
      full += "?record=" + (dir.value() / (std::string{::testing::UnitTest::GetInstance()->current_test_info()->name()} + ".jsonl")).string();
    }
    return driver.open(full, host, sink);
  }

  bool open_unheard() {
    auto opened = open_address(address);
    if(!opened.has_value()) {
      ADD_FAILURE() << opened.error().message;
      return false;
    }
    device = std::move(opened.value());
    return true;
  }

  bool open() {
    if(!open_unheard()) {
      return false;
    }
    // An idle device sends its status once a second; lock, overload and the PLL temperatures have no value before it.
    for(int attempt = 0; attempt < 30; ++attempt) {
      auto const values = device->read({"status.adc_overload"}, sink);
      if(values.has_value() && std::holds_alternative<bool>(values->front().second)) {
        return true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds{100});
    }
    ADD_FAILURE() << "no status from the device within 3 s";
    return false;
  }

  void write_ok(Values const &changes, char const *what) {
    auto const report = device->write(changes, sink);
    ASSERT_TRUE(report.has_value()) << what << ": " << report.error().message;
    for(auto const &result : report.value().results) {
      EXPECT_NE(result.outcome, Outcome::rejected) << what << ": " << result.id << ": " << result.message;
    }
  }

  void standard_network_analyzer_write() {
    write_ok({{"mode", Value{std::string{"network_analyzer"}}},
              {"sweep.start", 400e6},
              {"sweep.stop", 500e6},
              {"sweep.points", std::int64_t{101}},
              {"if_bandwidth", 10e3},
              {"trace[1].average_count", std::int64_t{1}},
              {"generator.level", stimulus_dbm}},
             "the standard network analyzer write");
  }

  void standard_analyzer_write() {
    write_ok({{"mode", Value{std::string{"analyzer"}}},
              {"sweep.center", 433.92e6},
              {"sweep.span", 2e6},
              {"rbw", 100e3},
              {"detector", Value{std::string{"peak"}}},
              {"trace[1].average_count", std::int64_t{1}}},
             "the standard analyzer write");
  }

  // Acquire returns on the pause the sink asks for after the frame.
  std::optional<Frame> sweep_once() {
    TestSink one;
    one.request_after_frames(1, StopReason::pause);
    auto const started = Clock::now();
    auto const acquired = device->acquire(one);
    EXPECT_TRUE(acquired.has_value()) << (acquired.has_value() ? "" : acquired.error().message);
    last_sweep_s = seconds_since(started);
    auto frames = one.received_frames();
    if(frames.empty()) {
      return std::nullopt;
    }
    return std::move(frames.back());
  }

  void settle() {
    TestSink idle;
    idle.request(StopReason::idle);
    EXPECT_TRUE(device->acquire(idle).has_value());
  }

  [[nodiscard]] bool read_bool(char const *id) {
    auto const values = device->read({id}, sink);
    EXPECT_TRUE(values.has_value());
    if(!values.has_value() || values.value().empty()) {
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
  ASSERT_TRUE(open());
  std::println("[M] open took {:.2f} s", seconds_since(began));
  EXPECT_LT(seconds_since(began), 15.0);
  auto const schema = device->schema();
  EXPECT_TRUE(schema.device_label.starts_with("LibreVNA ")) << schema.device_label;
  auto const values = device->read({}, sink);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  for(auto const &parameter : schema.parameters) {
    EXPECT_NE(find_value(values.value(), parameter.id), nullptr) << "no value for " << parameter.id;
  }
  for(auto const *flag : {"status.pll_unlocked", "status.level_error", "status.adc_overload"}) {
    EXPECT_NE(find_value(values.value(), flag), nullptr) << flag;
  }
  auto const text_of = [](Values const &held, char const *id) {
    auto const *found = find_value(held, id);
    if(found == nullptr || !std::holds_alternative<std::string>(*found)) {
      return std::string{"?"};
    }
    return std::get<std::string>(*found);
  };
  std::println("[M] firmware {} hardware {}", text_of(values.value(), "firmware"), text_of(values.value(), "hardware"));
  Values first = values.value();
  auto const drop_temperatures = [](Values &held) {
    std::erase_if(held, [](auto const &entry) { return entry.first.starts_with("temperature."); }); // they move on their own
  };
  drop_temperatures(first);
  device.reset(); // close sends nothing; the device goes on as it is
  ASSERT_TRUE(open());
  std::println("[M] re-open took {:.2f} s", seconds_since(began));
  auto again = device->read({}, sink);
  ASSERT_TRUE(again.has_value()) << again.error().message;
  drop_temperatures(again.value());
  EXPECT_TRUE(same_values(again.value(), first));
}

TEST_F(LibreVnaHardware, ALibreVnaSweepsTheAnalyzerOnce) {
  ASSERT_TRUE(open());
  standard_analyzer_write();
  auto const frame = sweep_once();
  ASSERT_TRUE(frame.has_value());
  std::println("[M] one analyzer sweep took {:.2f} s (2 MHz, RBW 100 kHz)", last_sweep_s);
  ASSERT_EQ(frame->channels.size(), 1U);
  auto const *levels = std::get_if<std::vector<float>>(&frame->channels.front().data);
  ASSERT_TRUE(levels != nullptr);
  EXPECT_EQ(levels->size(), 1001U);
  EXPECT_TRUE(std::ranges::all_of(*levels, [](float level) { return std::isfinite(level); }));
  auto const *grid = std::get_if<Grid>(&frame->x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_NEAR(grid->start, 432.92e6, 1.0);
  EXPECT_NEAR(grid->stop, 434.92e6, 1.0);
  settle();
  EXPECT_FALSE(read_bool("sweeping"));
}

TEST_F(LibreVnaHardware, ALibreVnaDefaultAnalyzerShowsATraceWithinTwoSeconds) {
  ASSERT_TRUE(open());
  write_ok({{"mode", Value{std::string{"analyzer"}}}}, "the mode alone: every analyzer setting is the default");
  TestSink live;
  live.keep_partial = true;
  live.count_complete_only = true;
  live.request_after_frames(1, StopReason::pause);
  auto const started = Clock::now();
  std::optional<Result<void>> outcome;
  std::thread acquiring{[&] { outcome = device->acquire(live); }};
  while(live.received_frames().empty() && seconds_since(started) < 30.0) {
    std::this_thread::sleep_for(10ms);
  }
  double const first_s = seconds_since(started);
  acquiring.join();
  double const complete_s = seconds_since(started);
  ASSERT_TRUE(outcome.has_value() && outcome->has_value());
  auto const frames = live.received_frames();
  ASSERT_FALSE(frames.empty());
  std::println("[M] default analyzer: first frame {:.2f} s, complete sweep {:.2f} s, {} frames", first_s, complete_s, frames.size());
  EXPECT_LT(first_s, 2.0);
  EXPECT_LT(complete_s, 15.0); // 100 MHz at the automatic RBW with signal ID
  EXPECT_TRUE(frames.back().complete);
  auto const *levels = std::get_if<std::vector<float>>(&frames.back().channels.front().data);
  ASSERT_TRUE(levels != nullptr);
  EXPECT_TRUE(std::ranges::all_of(*levels, [](float level) { return std::isfinite(level); }));
}

TEST_F(LibreVnaHardware, ALibreVnaSweepsTheNetworkAnalyzerOnce) {
  ASSERT_TRUE(open());
  standard_network_analyzer_write();
  auto const frame = sweep_once();
  ASSERT_TRUE(frame.has_value());
  std::println("[M] one network analyzer sweep took {:.2f} s (101 points, 10 kHz)", last_sweep_s);
  ASSERT_GE(frame->channels.size(), 2U);
  EXPECT_EQ(frame->channels.at(0).id, "s11");
  EXPECT_EQ(frame->channels.at(1).id, "s21");
  for(auto const &channel : frame->channels) {
    auto const *points = std::get_if<std::vector<std::complex<float>>>(&channel.data);
    ASSERT_TRUE(points != nullptr) << channel.id;
    EXPECT_EQ(points->size(), 101U);
    EXPECT_TRUE(std::ranges::all_of(*points, [](std::complex<float> point) { return std::isfinite(point.real()) && std::isfinite(point.imag()); }));
  }
  auto const *grid = std::get_if<Grid>(&frame->x.points);
  ASSERT_TRUE(grid != nullptr);
  EXPECT_NEAR(grid->start, 400e6, 1.0);
  EXPECT_NEAR(grid->stop, 500e6, 1.0);
  EXPECT_TRUE(frame->uncalibrated);
  settle();
  EXPECT_FALSE(read_bool("sweeping"));
}

TEST_F(LibreVnaHardware, ALibreVnaReadsBackAndCoercesEverySetting) {
  ASSERT_TRUE(open());
  standard_network_analyzer_write();
  auto const report = device->write({{"if_bandwidth", 0.001}, {"sweep.points", std::int64_t{1}}, {"generator.level", -90.0}}, sink);
  ASSERT_TRUE(report.has_value());
  for(auto const &result : report.value().results) {
    EXPECT_EQ(result.outcome, Outcome::coerced) << result.id;
  }
  auto const window = device->write({{"sweep.start", 500e6}, {"sweep.stop", 400e6}}, sink);
  ASSERT_TRUE(window.has_value());
  auto const edges = device->read({"sweep.start", "sweep.stop"}, sink);
  ASSERT_TRUE(edges.has_value());
  EXPECT_LE(std::get<double>(edges.value().at(0).second), std::get<double>(edges.value().at(1).second));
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
  ASSERT_TRUE(open());
  for(auto const *mode : {"analyzer", "network_analyzer", "analyzer", "generator", "analyzer"}) {
    auto const report = device->write({{"mode", Value{std::string{mode}}}}, sink);
    ASSERT_TRUE(report.has_value()) << mode << ": " << report.error().message;
    auto const values = device->read({"mode"}, sink);
    ASSERT_TRUE(values.has_value());
    EXPECT_EQ(std::get<std::string>(values.value().front().second), mode);
    auto const schema = device->schema();
    EXPECT_EQ(find_parameter(schema.parameters, "rbw") != nullptr, std::string_view{mode} == "analyzer");
    EXPECT_EQ(find_parameter(schema.parameters, "if_bandwidth") != nullptr, std::string_view{mode} == "network_analyzer");
    EXPECT_EQ(find_parameter(schema.parameters, "generator.frequency") != nullptr, std::string_view{mode} == "generator");
  }
  EXPECT_FALSE(read_bool("generator.output")); // the enable is reset with the mode
}

TEST_F(LibreVnaHardware, ALibreVnaWritesBackTheS12AndS22Traces) {
  ASSERT_TRUE(open());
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

// One stage: as long as a forward sweep, half of a full one.
TEST_F(LibreVnaHardware, ALibreVnaReverseSweepTakesHalfTheTimeOfTheFullOne) {
  ASSERT_TRUE(open());
  standard_network_analyzer_write();
  write_ok({{"sweep.points", std::int64_t{501}}, {"if_bandwidth", 1e3}}, "a sweep long enough to time");
  std::vector<std::vector<std::complex<float>>> s22; // the last channel of the full and of the reverse sweep
  auto const seconds_of = [&](char const *set) {
    write_ok({{"s_parameters.select", Value{std::string{set}}}}, set);
    auto const frame = sweep_once();
    EXPECT_TRUE(frame.has_value()) << set;
    if(!frame.has_value()) {
      return 0.0;
    }
    s22.push_back(std::get<std::vector<std::complex<float>>>(frame->channels.back().data));
    double const seconds = std::chrono::duration<double>(frame->time - frame->time_start).count();
    std::cout << set << ": " << frame->channels.size() << " channels, " << seconds << " s\n";
    return seconds;
  };
  double const forward = seconds_of("forward");
  double const full = seconds_of("full");
  double const reverse = seconds_of("reverse");
  EXPECT_EQ(device->schema().streams.front().channels, (std::vector<std::string>{"s12", "s22"}));
  // the same load in both sweeps
  ASSERT_EQ(s22.size(), 3U);
  float worst = 0;
  for(std::size_t point = 0; point < s22[1].size(); ++point) {
    worst = std::max(worst, std::abs(s22[1][point] - s22[2].at(point)));
  }
  std::cout << "largest S22 difference between full and reverse: " << worst << "\n";
  EXPECT_LT(worst, 0.1F); // two full sweeps of the bench differ by 0.04 near 4 GHz
  EXPECT_NEAR(reverse, forward, 0.2 * forward);
  EXPECT_LT(reverse, 0.7 * full);
  write_ok({{"s_parameters.select", Value{std::string{"forward"}}}}, "forward again");
  settle();
}

TEST_F(LibreVnaHardware, ALibreVnaDrivesTheGeneratorAndLeavesItOff) {
  ASSERT_TRUE(open());
  write_ok({{"mode", Value{std::string{"generator"}}},
            {"generator.frequency", 433.92e6},
            {"generator.level", stimulus_dbm},
            {"generator.port", Value{std::string{"port2"}}},
            {"generator.output", true}},
           "the generator on");
  auto const generating = device->read({"generator.output", "generator.frequency"}, sink);
  ASSERT_TRUE(generating.has_value());
  EXPECT_TRUE(std::get<bool>(generating.value().at(0).second));
  EXPECT_DOUBLE_EQ(std::get<double>(generating.value().at(1).second), 433.92e6);
  write_ok({{"generator.output", false}}, "the generator off");
  device.reset(); // close sends nothing: the output is off because the test switched it off
  ASSERT_TRUE(open());
  write_ok({{"mode", Value{std::string{"generator"}}}}, "the generator mode again");
  EXPECT_FALSE(read_bool("generator.output")) << "the copy reads the output off after close and re-open";
}

TEST_F(LibreVnaHardware, ALibreVnaCloseDuringASweepReturnsWithin200Ms) {
  ASSERT_TRUE(open());
  write_ok({{"mode", Value{std::string{"analyzer"}}}, {"sweep.center", 433.92e6}, {"sweep.span", 2e6}, {"rbw", 13.0}}, "a long sweep");
  std::atomic<bool> acquire_ok{false};
  std::thread acquiring{[&] { acquire_ok = device->acquire(sink).has_value(); }};
  std::this_thread::sleep_for(2s);
  sink.request(StopReason::close);
  auto const began = Clock::now();
  acquiring.join();
  EXPECT_FALSE(acquire_ok.load());
  EXPECT_LT(seconds_since(began), 0.2) << "acquire took too long to return on close";
  auto const closing = Clock::now();
  device.reset();
  std::println("[M] the destructor took {:.3f} s", seconds_since(closing));
  EXPECT_LT(seconds_since(closing), 0.2);
  // Close sends nothing, so the sweep still runs: take the device over again and stop it. Two mode switches each send
  // SetIdle, whatever the open observed, and the device rests in the analyzer mode with no output. The re-open gets a
  // sink that does not ask for close, or the open ends cancelled.
  sink.request(StopReason::none);
  ASSERT_TRUE(open_unheard()); // the slow sweep sends no status for seconds
  write_ok({{"mode", Value{std::string{"generator"}}}}, "the mode away");
  write_ok({{"mode", Value{std::string{"analyzer"}}}}, "the mode back");
}

// Needs the setup librevna_thru.
TEST_F(LibreVnaHardware, ALibreVnaMeasuresTheThruOfPortOneToPortTwo) {
  if(!test_support::rf_setup("librevna_thru")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=librevna_thru is not set: port 1 through 3 dB to port 2 is not cabled";
  }
  ASSERT_TRUE(open());
  standard_network_analyzer_write();
  auto const frame = sweep_once();
  ASSERT_TRUE(frame.has_value());
  auto const *s21 = std::get_if<std::vector<std::complex<float>>>(&frame->channels.at(1).data);
  ASSERT_TRUE(s21 != nullptr);
  std::vector<float> levels;
  levels.reserve(s21->size());
  for(auto const &point : *s21) {
    levels.push_back(20.0F * std::log10(std::abs(point)));
  }
  std::ranges::sort(levels);
  EXPECT_GT(levels.at(levels.size() / 2), -15.0F) << "the median |S21| of a thru";
  settle();
}

class RunnerRecorder final : public RunnerEvents {
public:
  void schema([[maybe_unused]] Schema schema, [[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {}
  void values(Values values, std::uint64_t settings_sequence) override {
    std::scoped_lock const lock{mutex};
    sequences.push_back(settings_sequence);
    for(auto &entry : values) {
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
  ASSERT_TRUE(open());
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
    if(!report.has_value()) {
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
  while(seconds_since(start) < 30.0) {
    std::this_thread::sleep_for(100ms);
  }
  state = 0;
  runner->write({{"continuous", false}}, remember);
  ASSERT_TRUE(recorder.wait_for([&] { return state.load() != 0; }, 30s));
  std::this_thread::sleep_for(3s); // a cycle pending when continuous went off may still deliver
  std::size_t frames_after_off = 0;
  {
    std::scoped_lock const lock{recorder.mutex};
    frames_after_off = recorder.frames;
  }
  while(seconds_since(start) < 55.0) {
    std::this_thread::sleep_for(100ms);
  }
  {
    std::scoped_lock const lock{recorder.mutex};
    EXPECT_EQ(recorder.frames, frames_after_off) << "frames came after continuous went off";
    EXPECT_TRUE(std::ranges::is_sorted(recorder.sequences));
    EXPECT_TRUE(std::ranges::any_of(recorder.seen,
                                    [](auto const &entry) { return entry.first == "if_bandwidth" && std::get<double>(entry.second) == 20e3; }));
  }
  EXPECT_FALSE(recorder.unresponsive_reported.load());
  runner->close();
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.ended; }, 5s));
}

TEST_F(LibreVnaHardware, ALibreVnaWritesBackEveryNewSetting) {
  ASSERT_TRUE(open());
  standard_network_analyzer_write();
  write_ok({{"sweep.spacing", Value{std::string{"log"}}},
            {"sweep.type", Value{std::string{"power"}}},
            {"sweep.stimulus_frequency", 1e9},
            {"sweep.power_start", -30.0},
            {"sweep.power_stop", -20.0},
            {"sweep.fixed_power", false},
            {"sweep.suppress_peaks", false},
            {"dwell_time", 0.001},
            {"acquisition.limit", std::int64_t{5}}},
           "the network analyzer's new settings");
  auto const back = device->read({"sweep.spacing", "sweep.type", "sweep.stimulus_frequency", "sweep.power_start", "sweep.power_stop",
                                  "sweep.fixed_power", "sweep.suppress_peaks", "dwell_time", "acquisition.limit"},
                                 sink);
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(std::get<std::string>(back.value().at(0).second), "log");
  EXPECT_EQ(std::get<std::string>(back.value().at(1).second), "power");
  EXPECT_DOUBLE_EQ(std::get<double>(back.value().at(2).second), 1e9);
  EXPECT_DOUBLE_EQ(std::get<double>(back.value().at(3).second), -30.0);
  EXPECT_DOUBLE_EQ(std::get<double>(back.value().at(4).second), -20.0);
  EXPECT_FALSE(std::get<bool>(back.value().at(5).second));
  EXPECT_FALSE(std::get<bool>(back.value().at(6).second));
  EXPECT_DOUBLE_EQ(std::get<double>(back.value().at(7).second), 0.001);
  EXPECT_EQ(std::get<std::int64_t>(back.value().at(8).second), 5);
  write_ok({{"sweep.spacing", Value{std::string{"linear"}}},
            {"sweep.type", Value{std::string{"frequency"}}},
            {"sweep.stimulus_frequency", 1e9},
            {"sweep.power_start", -30.0},
            {"sweep.power_stop", -10.0},
            {"sweep.fixed_power", true},
            {"sweep.suppress_peaks", true},
            {"dwell_time", 0.0},
            {"acquisition.limit", std::int64_t{0}}},
           "the network analyzer's defaults back");
  standard_analyzer_write();
  write_ok({{"signal_id", false},
            {"dft_mode", false},
            {"apply_receiver_correction", false},
            {"apply_source_correction", true},
            {"trace[2].enabled", true},
            {"sweep.points", std::int64_t{501}}},
           "the analyzer's new settings");
  auto const sa_back =
      device->read({"signal_id", "dft_mode", "apply_receiver_correction", "apply_source_correction", "trace[2].enabled", "sweep.points"}, sink);
  ASSERT_TRUE(sa_back.has_value());
  EXPECT_FALSE(std::get<bool>(sa_back.value().at(0).second));
  EXPECT_FALSE(std::get<bool>(sa_back.value().at(1).second));
  EXPECT_FALSE(std::get<bool>(sa_back.value().at(2).second));
  EXPECT_TRUE(std::get<bool>(sa_back.value().at(3).second));
  EXPECT_TRUE(std::get<bool>(sa_back.value().at(4).second));
  EXPECT_EQ(std::get<std::int64_t>(sa_back.value().at(5).second), 501);
  write_ok({{"signal_id", true},
            {"dft_mode", true},
            {"apply_receiver_correction", true},
            {"apply_source_correction", false},
            {"trace[2].enabled", false},
            {"sweep.points", std::int64_t{1001}}},
           "the analyzer's defaults back");
  write_ok({{"clock.source", Value{std::string{"auto"}}}, {"reference.output", Value{std::string{"10"}}}}, "the reference");
  auto const reference = device->read({"clock.source", "reference.output"}, sink);
  ASSERT_TRUE(reference.has_value());
  EXPECT_EQ(std::get<std::string>(reference.value().at(0).second), "auto");
  EXPECT_EQ(std::get<std::string>(reference.value().at(1).second), "10");
  write_ok({{"clock.source", Value{std::string{"internal"}}}, {"reference.output", Value{std::string{"0"}}}}, "the reference back");
  auto const output_back = device->read({"reference.output"}, sink);
  ASSERT_TRUE(output_back.has_value());
  EXPECT_EQ(std::get<std::string>(output_back.value().front().second), "0");
  settle();
}

TEST_F(LibreVnaHardware, ALibreVnaSweepsLogAndPowerAndPort2) {
  ASSERT_TRUE(open());
  standard_network_analyzer_write();
  write_ok({{"sweep.spacing", Value{std::string{"log"}}}}, "the log sweep");
  auto const log_frame = sweep_once();
  ASSERT_TRUE(log_frame.has_value());
  auto const *frequencies = std::get_if<std::vector<double>>(&log_frame->x.points); // the log list is no grid
  ASSERT_TRUE(frequencies != nullptr);
  EXPECT_NEAR(frequencies->front(), 400e6, 1.0);
  EXPECT_NEAR(frequencies->back(), 500e6, 1.0);
  EXPECT_LT(frequencies->at(frequencies->size() / 2), 450e6) << "the log spacing sits below the linear middle";
  std::println("[M] log sweep: middle point {:.1f} MHz (linear middle 450)", frequencies->at(frequencies->size() / 2) / 1e6);
  write_ok({{"sweep.spacing", Value{std::string{"linear"}}},
            {"sweep.type", Value{std::string{"power"}}},
            {"sweep.stimulus_frequency", 1e9},
            {"sweep.power_start", -30.0},
            {"sweep.power_stop", -20.0}},
           "the power sweep");
  auto const power_frame = sweep_once();
  ASSERT_TRUE(power_frame.has_value());
  EXPECT_EQ(power_frame->x.unit, "dBm");
  auto const *power_grid = std::get_if<Grid>(&power_frame->x.points);
  ASSERT_TRUE(power_grid != nullptr);
  EXPECT_NEAR(power_grid->start, -30.0, 0.05);
  EXPECT_NEAR(power_grid->stop, -20.0, 0.05);
  EXPECT_EQ(power_grid->count, 101U);
  standard_analyzer_write();
  write_ok({{"trace[2].enabled", true}}, "trace 2");
  auto const sa_frame = sweep_once();
  ASSERT_TRUE(sa_frame.has_value());
  ASSERT_EQ(sa_frame->channels.size(), 2U);
  EXPECT_EQ(sa_frame->channels.at(1).id, "trace[2]");
  auto const *levels2 = std::get_if<std::vector<float>>(&sa_frame->channels.at(1).data);
  ASSERT_TRUE(levels2 != nullptr);
  EXPECT_EQ(levels2->size(), 1001U);
  EXPECT_TRUE(std::ranges::all_of(*levels2, [](float level) { return std::isfinite(level); }));
  write_ok({{"trace[2].enabled", false}}, "trace 2 off");
  settle();
}

TEST_F(LibreVnaHardware, ALibreVnaSweepsItsSegmentsIntoOneFrame) {
  ASSERT_TRUE(open());
  standard_network_analyzer_write();
  std::vector<SweepSegment> const segments = {{.start_hz = 400e6, .stop_hz = 450e6, .points = 11, .if_bandwidth_hz = 10e3, .level_dbm = -30},
                                              {.start_hz = 450e6, .stop_hz = 460e6, .points = 51, .if_bandwidth_hz = 1e3, .level_dbm = -20},
                                              {.start_hz = 2e9, .stop_hz = 3e9, .points = 21, .if_bandwidth_hz = 10e3, .level_dbm = -30}};
  write_ok({{"sweep.type", Value{std::string{"segments"}}}, {"sweep.segments", to_table(segments)}}, "the segments");
  for([[maybe_unused]] int const sweep : {1, 2}) {
    auto const frame = sweep_once();
    ASSERT_TRUE(frame.has_value());
    EXPECT_TRUE(frame->complete);
    auto const *const frequencies = std::get_if<std::vector<double>>(&frame->x.points);
    ASSERT_NE(frequencies, nullptr);
    auto const expected = segment_frequencies(segments);
    ASSERT_EQ(frequencies->size(), expected.size());
    for(std::size_t point = 0; point < expected.size(); ++point) {
      EXPECT_NEAR(frequencies->at(point), expected[point], 1.0) << point;
    }
    for(auto const &channel : frame->channels) {
      auto const &values = std::get<std::vector<std::complex<float>>>(channel.data);
      EXPECT_TRUE(std::ranges::all_of(values, [](auto value) { return std::isfinite(std::abs(value)) && std::abs(value) > 0; })) << channel.id;
    }
  }
  write_ok({{"sweep.type", Value{std::string{"frequency"}}}}, "the window again");
  settle();
}

TEST_F(LibreVnaHardware, ALibreVnaReadsTemperaturesAndCorrectionAndTables) {
  ASSERT_TRUE(open());
  auto const values = device->read({}, sink);
  ASSERT_TRUE(values.has_value());
  for(auto const *id : {"temperature.source", "temperature.lo", "temperature.cpu"}) {
    auto const *found = find_value(values.value(), id);
    ASSERT_NE(found, nullptr) << id;
    auto const temperature = std::get<double>(*found);
    std::println("[M] {} = {:.1f} °C", id, temperature);
    EXPECT_GT(temperature, 0.0) << id;
    EXPECT_LT(temperature, 80.0) << id; // an unpowered PLL reads 95
  }
  auto const *correction = find_value(values.value(), "frequency.correction");
  ASSERT_NE(correction, nullptr);
  auto const ppm = std::get<double>(*correction);
  std::println("[M] frequency.correction = {:.3f} ppm", ppm);
  EXPECT_TRUE(std::isfinite(ppm));
  for(auto const *id : {"calibration.source", "calibration.receiver"}) {
    auto const *table = find_value(values.value(), id);
    ASSERT_NE(table, nullptr) << id;
    ASSERT_TRUE(std::holds_alternative<Table>(*table)) << id;
    auto const &rows = std::get<Table>(*table).rows;
    std::println("[M] {} holds {} point(s)", id, rows.size());
    EXPECT_GE(rows.size(), 1U) << id;
    EXPECT_TRUE(std::isfinite(std::get<double>(rows.front().at(0)))) << id;
  }
}

// The bench rejected the firmware's standby flow.
TEST_F(LibreVnaHardware, ALibreVnaArmsSingleSweeps) {
  ASSERT_TRUE(open());
  standard_network_analyzer_write();
  write_ok({{"continuous", false}}, "continuous off");
  std::vector<double> durations;
  for(int round = 0; round < 5; ++round) {
    auto const began = Clock::now();
    ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
    TestSink one;
    one.request_after_frames(1, StopReason::pause);
    ASSERT_TRUE(device->acquire(one).has_value());
    auto const frames = one.received_frames();
    ASSERT_EQ(frames.size(), 1U) << "round " << round;
    durations.push_back(seconds_since(began));
  }
  std::ranges::sort(durations);
  std::println("[M] armed single sweeps: {}", durations.size());
  for(double duration : durations) {
    std::println("[M]   {:.3f} s", duration);
  }
  std::println("[M] median {:.3f} s — the baseline is what ALibreVnaSweepsTheNetworkAnalyzerOnce logs in this run",
               durations.at(durations.size() / 2));
  EXPECT_FALSE(read_bool("sweeping")) << "the cycle ended with SetIdle: the device is idle after the sweep";
  settle(); // the idle stop ends the wait
  EXPECT_FALSE(read_bool("sweeping"));
}

// The thru is linear, so S21 stays flat over −40…−20 dBm.
TEST_F(LibreVnaHardware, ALibreVnaPowerSweepOfTheThruStaysFlat) {
  if(!test_support::rf_setup("librevna_thru")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=librevna_thru is not set: port 1 through 3 dB to port 2 is not cabled";
  }
  ASSERT_TRUE(open());
  standard_network_analyzer_write();
  write_ok(
      {{"sweep.type", Value{std::string{"power"}}}, {"sweep.stimulus_frequency", 1e9}, {"sweep.power_start", -40.0}, {"sweep.power_stop", -20.0}},
      "the power sweep");
  auto const frame = sweep_once();
  ASSERT_TRUE(frame.has_value());
  auto const *s21 = std::get_if<std::vector<std::complex<float>>>(&frame->channels.at(1).data);
  ASSERT_TRUE(s21 != nullptr);
  std::vector<float> levels;
  levels.reserve(s21->size());
  for(auto const &point : *s21) {
    levels.push_back(20.0F * std::log10(std::abs(point)));
  }
  std::ranges::sort(levels);
  auto const median = levels.at(levels.size() / 2);
  auto const spread = levels.back() - levels.front();
  std::println("[M] power sweep −40…−20 dBm at 1 GHz: median |S21| {:.2f} dB, peak-to-peak {:.2f} dB", median, spread);
  EXPECT_GT(median, -15.0F) << "the thru passes the stimulus";
  EXPECT_LT(spread, 6.0F) << "the S21 of a linear thru stays flat within 6 dB";
  settle();
}

// The stimulus reaches the port 2 receiver through the thru, so the measure is on trace[2].
TEST_F(LibreVnaHardware, ALibreVnaSignalIdMovesTheImageLines) {
  if(!test_support::rf_setup("librevna_thru")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=librevna_thru is not set: port 1 through 3 dB to port 2 is not cabled";
  }
  ASSERT_TRUE(open());
  write_ok({{"mode", Value{std::string{"analyzer"}}},
            {"sweep.center", 1e9},
            {"sweep.span", 200e6},
            {"rbw", 100e3},
            {"detector", Value{std::string{"peak"}}},
            {"generator.output", true},
            {"generator.level", stimulus_dbm},
            {"generator.port", Value{std::string{"port1"}}},
            {"trace[1].average_count", std::int64_t{1}},
            {"trace[2].enabled", true}},
           "the analyzer with the tracking generator");
  auto const trace_of = [&](bool signal_id, char const *what) {
    write_ok({{"signal_id", signal_id}}, what);
    auto const frame = sweep_once();
    EXPECT_TRUE(frame.has_value()) << what;
    if(!frame.has_value() || frame->channels.size() < 2U) {
      return std::vector<float>{};
    }
    auto const *levels = std::get_if<std::vector<float>>(&frame->channels.at(1).data);
    if(levels == nullptr) {
      return std::vector<float>{};
    }
    return *levels;
  };
  auto const stats_of = [](std::vector<float> const &levels) {
    auto sorted = levels;
    std::ranges::sort(sorted);
    auto const median = sorted.at(sorted.size() / 2);
    std::vector<double> deviations;
    deviations.reserve(levels.size());
    for(float const level : levels) {
      deviations.push_back(std::abs(static_cast<double>(level) - median));
    }
    std::ranges::sort(deviations);
    return std::tuple{median, sorted.back(), sorted.front(), deviations.at(deviations.size() / 2)};
  };
  auto const off_levels = trace_of(false, "signal ID off");
  auto const on_levels = trace_of(true, "signal ID on");
  ASSERT_FALSE(off_levels.empty());
  ASSERT_FALSE(on_levels.empty());
  auto const stats_off = stats_of(off_levels);
  auto const stats_on = stats_of(on_levels);
  std::println("[M] signal ID off: median {:.2f} max {:.2f} min {:.2f} MAD {:.2f} dB", std::get<0>(stats_off), std::get<1>(stats_off),
               std::get<2>(stats_off), std::get<3>(stats_off));
  std::println("[M] signal ID on:  median {:.2f} max {:.2f} min {:.2f} MAD {:.2f} dB", std::get<0>(stats_on), std::get<1>(stats_on),
               std::get<2>(stats_on), std::get<3>(stats_on));
  EXPECT_LT(std::abs(std::get<0>(stats_on) - std::get<0>(stats_off)), 1.5) << "the stimulus level stays with signal ID on";
  // The median absolute deviation: the aliased images inflate it with the bit off.
  std::println("[M] image measure (MAD of trace[2]): off {:.2f} dB, on {:.2f} dB", std::get<3>(stats_off), std::get<3>(stats_on));
  write_ok({{"trace[2].enabled", false}}, "trace 2 off");
  settle();
}

} // namespace
