// The FSH20 at RFBENCH_FSH_HOST; the recordings are for the unit tests.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <ranges>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "hw_fsh_fixture.hpp"

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/plugins/fsh/fsh_device.hpp"
#include "rfbench/test_support/hw_tiers.hpp"
#include "rfbench/transport/tcp_socket.hpp"

namespace {

using namespace hw_fsh_test;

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

TEST_F(FshHardware, AFshIsDiscoveredAndIdentified) {
  FshDriver driver;
  DiscoveryContext context;
  context.configured = {"fsh:" + *host_name};
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_TRUE(found[0].label.starts_with("R&S FSH20")) << found[0].label;
  EXPECT_FALSE(found[0].serial.empty());
  EXPECT_FALSE(found[0].in_use);

  auto opened = driver.open(found[0].address, host, progress);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device = std::move(*opened);

  auto second = transport::TcpSocket::connect(*host_name, 5555, 3s);
  if(!second.has_value()) {
    std::println("the second connection is refused: {}", second.error().message);
  } else {
    bool const written = second->write("*IDN?\n").has_value();
    auto const reply = second->read_until("\n", 3s);
    std::println("the second connection is accepted; written {}; reply: {}", written, reply.has_value() ? *reply : reply.error().message);
  }
  auto const values = device->read({}, progress);
  ASSERT_TRUE(values.has_value()) << "the open device after the second connection: " << values.error().message;
  std::println("a read({{}}) of the open device after it: ok, {} values", values->size());
}

TEST_F(FshHardware, AFshOpens) {
  open(1000ms);
  write_ok({{Id{"mode"}, Value{std::string{"analyzer"}}}}, "mode analyzer");
  auto const schema = device->schema();
  EXPECT_TRUE(schema.device_label.starts_with("R&S FSH20 (")) << schema.device_label;
  auto const start = std::chrono::steady_clock::now();
  auto const values = device->read({}, progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_LT(seconds_since(start), 3.0);
  ASSERT_NE(find(*values, "mode"), nullptr);
  EXPECT_EQ(show(*find(*values, "mode")), "analyzer");
  ASSERT_NE(find(*values, "sweep.points"), nullptr);
  EXPECT_EQ(std::get<std::int64_t>(*find(*values, "sweep.points")), 631);
  for(Parameter const &parameter : schema.parameters) {
    if(parameter.access != Access::write) {
      EXPECT_NE(find(*values, parameter.id), nullptr) << "no value of " << parameter.id;
    }
  }
  std::println("[M] options {}, battery_percent {}, power_source {}", show(*find(*values, "options")), show(*find(*values, "battery_percent")),
               show(*find(*values, "power_source")));
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off");
  std::this_thread::sleep_for(1100ms);
  BenchSink first;
  EXPECT_TRUE(device->acquire(first).has_value());
  BenchSink second;
  EXPECT_TRUE(device->acquire(second).has_value());
  EXPECT_TRUE(first.frames().empty());
  EXPECT_TRUE(second.frames().empty());
}

TEST_F(FshHardware, AFshInNetworkModeOpensInTheNetworkAnalyzerMode) {
  // The generator runs for under a second at its kept level (at most 0 dBm, -10 dBm at port 1) until the probe lowers it.
  {
    auto socket = transport::TcpSocket::connect(*host_name, 5555, 3s);
    ASSERT_TRUE(socket.has_value()) << socket.error().message;
    ASSERT_TRUE(socket->write("INST NAN\n").has_value());
    auto const start = std::chrono::steady_clock::now();
    bool entered = false;
    while(!entered && seconds_since(start) < 20.0) {
      ASSERT_TRUE(socket->write("INST?\n").has_value());
      auto const reply = socket->read_until("\n", 1s);
      entered = reply.has_value() && reply->starts_with("NAN");
      if(!entered) {
        std::this_thread::sleep_for(500ms);
      }
    }
    ASSERT_TRUE(entered) << "the FSH did not enter NAN";
    std::println("[M] the FSH answered NAN {:.1f} s after INST NAN", seconds_since(start));
    ASSERT_TRUE(socket->write("SOUR:TG:POW -40\n").has_value());
  }
  FshOptions options;
  options.status_interval = 1h;
  auto const start = std::chrono::steady_clock::now();
  auto opened = connect(true, options);
  double const took = seconds_since(start);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device = std::move(*opened);
  std::println("[M] open from the network analyzer mode took {:.1f} s", took);
  EXPECT_LE(took, 5.0); // no mode switch: the open reads the network analyzer settings
  auto const values = device->read({Id{"mode"}}, progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_EQ(show((*values)[0].second), "network_analyzer");
  EXPECT_EQ(device->schema().streams.front().id, Id{"s_parameters"});
}

// The frame's shape only: the noise floor needs the cabling of AFshSweepsOnceSeesTheNoiseFloor.
TEST_F(FshHardware, AFshSweepsOnce) {
  open();
  write_ok(standard_write(), "standard");
  auto const start = std::chrono::steady_clock::now();
  auto const frames = measure(1, 15s);
  std::println("one sweep at 0.02 s took {:.3f} s", seconds_since(start));
  ASSERT_EQ(frames.size(), 1U);
  auto const &frame = *frames[0];
  ASSERT_EQ(frame.channels.size(), 1U);
  auto const &levels = std::get<std::vector<float>>(frame.channels[0].data);
  ASSERT_EQ(levels.size(), 631U);
  EXPECT_TRUE(std::ranges::all_of(levels, [](float level) { return std::isfinite(level); }));
  auto sorted = levels;
  std::ranges::sort(sorted);
  std::println("[M] trace min {:.1f} median {:.1f} max {:.1f} dBm", static_cast<double>(sorted.front()), static_cast<double>(sorted[315]),
               static_cast<double>(sorted.back()));
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_DOUBLE_EQ(grid.start, 432.92e6);
  EXPECT_DOUBLE_EQ(grid.stop, 434.92e6);
  EXPECT_FALSE(frame.uncalibrated);
  EXPECT_FALSE(frame.overload);
}

// Cabling fsh_input_10db: port 2 through the 10 dB attenuator into port 1, tracking generator off.
TEST_F(FshHardware, AFshSweepsOnceSeesTheNoiseFloor) {
  if(!test_support::rf_setup("fsh_input_10db")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=fsh_input_10db is not set (port 2 through the 10 dB attenuator into port 1, generator off)";
  }
  open();
  write_ok(standard_write(), "standard");
  auto const frames = measure(1, 15s);
  ASSERT_EQ(frames.size(), 1U);
  auto const &frame = *frames[0];
  ASSERT_EQ(frame.channels.size(), 1U);
  auto levels = std::get<std::vector<float>>(frame.channels[0].data);
  ASSERT_EQ(levels.size(), 631U);
  std::ranges::sort(levels);
  std::println("[M] trace median {:.1f} dBm", static_cast<double>(levels[315]));
  EXPECT_LT(levels[315], -80.0F) << "the noise floor at the attenuated input is above -80 dBm (a recorded trace: -99 to -90 dBm, median -94.4)";
}

TEST_F(FshHardware, AFshSweepsInZeroSpanAndWithAnAverage) {
  open();
  write_ok(standard_write(), "standard");
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off");
  write_ok({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}}, "zero span");
  auto const armed = device->run("single_sweep", {}, progress);
  ASSERT_TRUE(armed.has_value()) << armed.error().message;
  auto start = std::chrono::steady_clock::now();
  auto frames = measure(1, 15s);
  std::println("a zero-span sweep of 0.1 s took {:.3f} s", seconds_since(start));
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0]->x.unit, "s");
  auto const &grid = std::get<Grid>(frames[0]->x.points);
  std::println("zero-span axis {:.6f} to {:.6f} s, {} points", grid.start, grid.stop, grid.count);
  EXPECT_DOUBLE_EQ(grid.start, 0.0);
  EXPECT_DOUBLE_EQ(grid.stop, 0.1); // the axis runs to the sweep time the session set
  EXPECT_EQ(std::get<std::vector<float>>(frames[0]->channels[0].data).size(), 631U);

  write_ok({{Id{"sweep.span"}, Value{2e6}},
            {Id{"sweep_time.auto"}, Value{true}},
            {Id{"trace[1].mode"}, Value{std::string{"average"}}},
            {Id{"trace[1].average_count"}, Value{std::int64_t{4}}}},
           "average");
  auto const rearmed = device->run("single_sweep", {}, progress);
  ASSERT_TRUE(rearmed.has_value()) << rearmed.error().message;
  start = std::chrono::steady_clock::now();
  frames = measure(1, 20s);
  std::println("four averaged sweeps took {:.3f} s", seconds_since(start));
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(show(*find(frames[0]->provenance, "trace[1].mode")), "average");
  EXPECT_EQ(std::get<std::int64_t>(*find(frames[0]->provenance, "trace[1].average_count")), 4);
}

TEST_F(FshHardware, AFshSweepOfTenSecondsReportsProgress) {
  open();
  write_ok(standard_write(), "standard");
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off");
  write_ok({{Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{10.0}}}, "sweep time 10 s");
  double const estimate = 10.0 + 0.3;
  auto const arm = [&] {
    auto const done = device->run("single_sweep", {}, progress);
    ASSERT_TRUE(done.has_value()) << done.error().message;
  };

  // One frame, reports, no busy.
  {
    arm();
    BenchSink sink;
    sink.idle_after_frames(1);
    sink.stop_in(40s);
    auto const start = std::chrono::steady_clock::now();
    ASSERT_TRUE(device->acquire(sink).has_value());
    double const took = seconds_since(start);
    std::println("a sweep of 10 s took {:.3f} s", took);
    ASSERT_EQ(sink.frames().size(), 1U);
    EXPECT_GE(took, 0.5 * estimate);
    EXPECT_LE(took, 1.5 * estimate);
    auto const reports = sink.reports();
    EXPECT_GE(reports.size(), 10U);
    EXPECT_TRUE(std::ranges::is_sorted(reports));
    EXPECT_TRUE(std::ranges::all_of(reports, [](double fraction) { return fraction <= 0.99; }));
    EXPECT_EQ(sink.busy_count(), 0U);
  }

  // Pause 2 s after INIT; a read during the sweep, then that frame arrives.
  {
    arm();
    BenchSink sink;
    sink.pause_in(2s);
    ASSERT_TRUE(device->acquire(sink).has_value());
    EXPECT_TRUE(sink.frames().empty());
    auto const start = std::chrono::steady_clock::now();
    auto const values = device->read({}, progress);
    ASSERT_TRUE(values.has_value()) << values.error().message;
    EXPECT_LT(seconds_since(start), 3.0);
    std::println("read({{}}) during a sweep took {:.3f} s", seconds_since(start));
    auto const frames = measure(1, 40s);
    EXPECT_EQ(frames.size(), 1U);
  }

  // A write of rbw during a sweep aborts it; the next frame has the new sequence and rbw.
  {
    arm();
    BenchSink sink;
    sink.pause_in(2s);
    ASSERT_TRUE(device->acquire(sink).has_value());
    auto const start = std::chrono::steady_clock::now();
    auto const report = write({{Id{"rbw"}, Value{10e3}}}, "rbw during a sweep");
    EXPECT_LT(seconds_since(start), 5.0);
    std::println("write of rbw during a sweep took {:.3f} s", seconds_since(start));
    arm();
    auto const frames = measure(1, 40s);
    ASSERT_EQ(frames.size(), 1U);
    EXPECT_EQ(frames[0]->settings_sequence, report.settings_sequence);
    EXPECT_DOUBLE_EQ(std::get<double>(*find(frames[0]->provenance, "rbw")), 10e3);
  }

  // Continuous off keeps the paused sweep; single_sweep arms one.
  {
    arm();
    BenchSink sink;
    sink.pause_in(2s);
    ASSERT_TRUE(device->acquire(sink).has_value());
    write_ok({{Id{"continuous"}, Value{false}}}, "continuous off during a sweep");
    EXPECT_EQ(measure(1, 40s).size(), 1U) << "the paused sweep's frame";
    EXPECT_EQ(measure(1, 2s).size(), 0U) << "no frame without arming";
    arm();
    EXPECT_EQ(measure(1, 40s).size(), 1U) << "the armed sweep";
  }
}

TEST_F(FshHardware, AFshCloseDuringASweepReturnsWithin200Ms) {
  open();
  write_ok(standard_write(), "standard");
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off");
  write_ok({{Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{30.0}}}, "sweep time 30 s");
  auto const armed = device->run("single_sweep", {}, progress);
  ASSERT_TRUE(armed.has_value()) << armed.error().message;
  BenchSink sink;
  std::atomic<bool> returned{false};
  std::optional<SteadyTime> returned_at;
  std::thread worker{[&] {
    auto const result = device->acquire(sink);
    returned_at = std::chrono::steady_clock::now();
    returned.store(true);
    EXPECT_FALSE(result.has_value());
  }};
  std::this_thread::sleep_for(2s);
  auto const closed_at = std::chrono::steady_clock::now();
  sink.request_close();
  worker.join();
  ASSERT_TRUE(returned_at.has_value());
  double const close_took = std::chrono::duration<double>(*returned_at - closed_at).count();
  std::println("[M] close returned after {:.3f} s", close_took);
  EXPECT_LT(close_took, 0.2);
  auto const start = std::chrono::steady_clock::now();
  device.reset();
  EXPECT_LT(seconds_since(start), 0.2);
}

class RunnerRecorder final : public RunnerEvents {
public:
  void schema([[maybe_unused]] Schema schema, [[maybe_unused]] Values values, std::uint64_t sequence) override { see(sequence); }
  void values(Values values, std::uint64_t sequence) override {
    {
      std::scoped_lock const lock{mutex};
      received_values.push_back(std::move(values));
    }
    see(sequence);
  }
  void frame(std::shared_ptr<Frame const> frame) override {
    {
      std::scoped_lock const lock{mutex};
      frame_times.push_back(std::chrono::steady_clock::now());
      frame_arrivals.emplace_back(frame_times.back(), frame->settings_sequence);
    }
    see(frame->settings_sequence);
  }
  void busy([[maybe_unused]] std::optional<SteadyTime> expected_end, [[maybe_unused]] std::string note) override {}
  void unresponsive([[maybe_unused]] std::optional<SteadyTime> expected_end) override { unresponsive_seen.store(true); }
  void progress([[maybe_unused]] OperationId id, [[maybe_unused]] double fraction, [[maybe_unused]] std::string note) override {}
  void closed([[maybe_unused]] std::optional<Error> error) override {
    {
      std::scoped_lock const lock{mutex};
      closed_seen = true;
    }
    cv.notify_all();
  }

  void see(std::uint64_t sequence) {
    {
      std::scoped_lock const lock{mutex};
      if(sequence < last_sequence && sequence != 0) {
        decreased = true;
      }
      last_sequence = std::max(last_sequence, sequence);
    }
    cv.notify_all();
  }
  template <class Predicate> bool wait_for(Predicate &&predicate, std::chrono::milliseconds timeout) {
    std::unique_lock lock{mutex};
    return cv.wait_for(lock, timeout, std::forward<Predicate>(predicate));
  }
  [[nodiscard]] std::size_t frames() {
    std::scoped_lock const lock{mutex};
    return frame_times.size();
  }
  [[nodiscard]] std::vector<std::pair<SteadyTime, std::uint64_t>> frame_log() {
    std::scoped_lock const lock{mutex};
    return frame_arrivals;
  }
  [[nodiscard]] std::optional<SteadyTime> last_frame() {
    std::scoped_lock const lock{mutex};
    return frame_times.empty() ? std::nullopt : std::optional<SteadyTime>{frame_times.back()};
  }
  [[nodiscard]] bool saw(Id const &id, Value const &wanted) {
    std::scoped_lock const lock{mutex};
    return std::ranges::any_of(received_values, [&](auto const &event) {
      auto const *value = find(event, id);
      return value != nullptr && value_equals(*value, wanted);
    });
  }

  std::mutex mutex;
  std::condition_variable cv;
  std::atomic<bool> unresponsive_seen{false};
  bool decreased = false;
  bool closed_seen = false;
  std::uint64_t last_sequence = 0;
  std::vector<Values> received_values;
  std::vector<SteadyTime> frame_times;
  std::vector<std::pair<SteadyTime, std::uint64_t>> frame_arrivals;
};

TEST_F(FshHardware, AFshDeliversAtLeastTwoFramesPerSecondInContinuousMode) {
  open();
  write_ok(standard_write(), "standard"); // the sweep time reads back 0.02 s
  RunnerRecorder recorder;
  SteadyClock const clock;
  auto runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  auto const start = std::chrono::steady_clock::now();
  runner->watch();
  std::atomic<int> state{0};
  std::atomic<std::uint64_t> write_sequence{0};
  auto const issue = std::chrono::steady_clock::now();
  runner->write({{Id{"rbw"}, Value{10e3}}}, [&](Result<WriteReport> report) {
    if(report.has_value()) {
      write_sequence.store(report->settings_sequence);
      state.store(1);
    } else {
      state.store(2);
    }
  });
  ASSERT_TRUE(recorder.wait_for([&] { return state.load() != 0; }, 30s));
  ASSERT_EQ(state.load(), 1) << "the write during the run failed";
  while(seconds_since(start) < 10.0) {
    std::this_thread::sleep_for(100ms);
  }
  EXPECT_GE(recorder.frames(), 20U) << "fewer than two frames per second in continuous mode";
  // Every frame after the first one following the write carries the write's settings sequence or later.
  auto const log = recorder.frame_log();
  std::size_t first_following = log.size();
  for(std::size_t const index : std::views::iota(std::size_t{0}, log.size())) {
    if(log[index].first >= issue) {
      first_following = index;
      break;
    }
  }
  ASSERT_LT(first_following, log.size()) << "no frame arrived after the write";
  for(std::size_t const index : std::views::iota(first_following + 1, log.size())) {
    EXPECT_GE(log[index].second, write_sequence.load())
        << "frame " << index << " carries sequence " << log[index].second << ", the write's is " << write_sequence.load();
  }
  EXPECT_FALSE(recorder.unresponsive_seen.load());
  EXPECT_FALSE(recorder.decreased) << "the settings sequence went down";
  runner->close();
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.closed_seen; }, 5s));
}

TEST_F(FshHardware, AFshRunsInARunnerForSixtySeconds) {
  open();
  write_ok(standard_write(), "standard");
  RunnerRecorder recorder;
  SteadyClock const clock;
  auto runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  auto const start = std::chrono::steady_clock::now();
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return !recorder.frame_times.empty(); }, 15s)) << "no frame within 15 s";

  std::atomic<int> state{0};
  runner->write({{Id{"rbw"}, Value{10e3}}}, [&](Result<WriteReport> report) { state.store(report.has_value() ? 1 : 2); });
  ASSERT_TRUE(recorder.wait_for([&] { return state.load() != 0; }, 30s) || state.load() != 0);
  while(state.load() == 0 && seconds_since(start) < 40.0) {
    std::this_thread::sleep_for(50ms);
  }
  ASSERT_EQ(state.load(), 1) << "the write during acquisition";
  EXPECT_TRUE(recorder.saw(Id{"rbw"}, Value{10e3}));

  while(seconds_since(start) < 15.0) {
    std::this_thread::sleep_for(100ms);
  }
  state.store(0);
  runner->write({{Id{"continuous"}, Value{false}}}, [&](Result<WriteReport> report) { state.store(report.has_value() ? 1 : 2); });
  while(state.load() == 0 && seconds_since(start) < 30.0) {
    std::this_thread::sleep_for(50ms);
  }
  ASSERT_EQ(state.load(), 1) << "the write of continuous";
  std::this_thread::sleep_for(2s);
  auto const frames_after_off = recorder.frames();
  while(seconds_since(start) < 55.0) {
    std::this_thread::sleep_for(100ms);
  }
  EXPECT_GE(frames_after_off, 2U);
  EXPECT_EQ(recorder.frames(), frames_after_off) << "frames came after continuous was off";
  EXPECT_FALSE(recorder.unresponsive_seen.load());
  EXPECT_FALSE(recorder.decreased) << "the settings sequence went down";
  runner->close();
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.closed_seen; }, 5s));
}

TEST_F(FshHardware, AFshContinuousStatusPollSeesADisplayChange) {
  open(300ms);
  auto const found = device->read({Id{"ref_level"}, Id{"display.range"}, Id{"unit.power"}}, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  double const ref0 = std::get<double>(*find(*found, "ref_level"));
  double const range0 = std::get<double>(*find(*found, "display.range"));
  std::string const unit0 = std::get<std::string>(*find(*found, "unit.power"));
  write_ok({{Id{"unit.power"}, Value{std::string{"DBM"}}}}, "unit DBM");
  std::println("[M] display values at the start: ref_level {}, display.range {}, unit {}", show(*find(*found, "ref_level")),
               show(*find(*found, "display.range")), unit0);
  // Also when one of the test's asserts fails before the changes end.
  restore_lines = {"UNIT:POW " + unit0, "DISP:TRAC:Y:RLEV " + scpi_number(ref0), "DISP:TRAC:Y " + scpi_number(range0)};

  // The first poll reads the values the session found and reports nothing.
  std::this_thread::sleep_for(400ms);
  BenchSink first;
  first.idle_after_frames(1);
  first.stop_in(20s);
  auto const first_done = device->acquire(first);
  ASSERT_TRUE(first_done.has_value()) << (first_done.has_value() ? "" : first_done.error().message);
  ASSERT_EQ(first.frames().size(), 1U);
  EXPECT_TRUE(first.changed().empty()) << "the first poll reports the values as found";
  auto const sequence = first.frames()[0]->settings_sequence;

  // The FSH accepts a second connection while one is open.
  {
    auto second = transport::TcpSocket::connect(*host_name, 5555, 3s);
    ASSERT_TRUE(second.has_value()) << second.error().message;
    ASSERT_TRUE(second->write("DISP:TRAC:Y:RLEV -40\n").has_value());
    ASSERT_TRUE(second->write("DISP:TRAC:Y 80\n").has_value());
    ASSERT_TRUE(second->write("UNIT:POW DBUV\n").has_value());
  }

  std::this_thread::sleep_for(400ms);
  BenchSink middle;
  middle.idle_after_frames(1);
  middle.stop_in(20s);
  auto const middle_done = device->acquire(middle);
  ASSERT_TRUE(middle_done.has_value()) << (middle_done.has_value() ? "" : middle_done.error().message);
  auto const changed = middle.changed();
  ASSERT_EQ(changed.size(), 1U) << "the poll that reads the change reports it once";
  ASSERT_NE(find(changed[0], "ref_level"), nullptr);
  ASSERT_NE(find(changed[0], "display.range"), nullptr);
  ASSERT_NE(find(changed[0], "unit.power"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0], "ref_level")), 66.99) << "−40 dBm converts to 66.99 dBµV";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0], "display.range")), 80.0);
  EXPECT_EQ(show(*find(changed[0], "unit.power")), "DBUV");
  ASSERT_EQ(middle.frames().size(), 1U);
  EXPECT_EQ(middle.frames()[0]->settings_sequence, sequence + 1) << "ref_level is shapes_data: the sequence rises first";

  // Nothing changed: the poll reports nothing.
  std::this_thread::sleep_for(400ms);
  BenchSink third;
  third.idle_after_frames(1);
  third.stop_in(20s);
  auto const third_done = device->acquire(third);
  ASSERT_TRUE(third_done.has_value()) << (third_done.has_value() ? "" : third_done.error().message);
  EXPECT_TRUE(third.changed().empty()) << "the next poll reports nothing";
  ASSERT_EQ(third.frames().size(), 1U);
}

TEST_F(FshHardware, AFshSwitchesTheGpsReceiverAndReadsBackItsState) {
  open(1h);
  auto const gps_ids = std::array<Id, 7>{Id{"gps.receiver"},       Id{"gps.correction"},    Id{"position.fix"},       Id{"position.latitude"},
                                         Id{"position.longitude"}, Id{"position.altitude"}, Id{"position.satellites"}};
  std::vector<Id> const wanted{gps_ids.begin(), gps_ids.end()};
  auto const found = device->read(wanted, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  auto const receiver = std::get<bool>(*find(*found, "gps.receiver"));
  restore_lines = {std::string{receiver ? "SYST:POS:GPS ON" : "SYST:POS:GPS OFF"}};
  std::println("[M] gps as found: receiver {}, correction {}, fix {}, latitude {}", show(*find(*found, "gps.receiver")),
               show(*find(*found, "gps.correction")), show(*find(*found, "position.fix")), show(*find(*found, "position.latitude")));
  auto const report = write({{Id{"gps.receiver"}, Value{!receiver}}}, "receiver to the opposite of the found state");
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(show(report.results[0].value), receiver ? "false" : "true");
  auto const back = write({{Id{"gps.receiver"}, Value{receiver}}}, "receiver back to the found state");
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;
  EXPECT_EQ(show(back.results[0].value), receiver ? "true" : "false");
  auto const read_back = device->read(wanted, progress);
  ASSERT_TRUE(read_back.has_value()) << read_back.error().message;
  EXPECT_EQ(show(*find(*read_back, "gps.receiver")), show(*find(*found, "gps.receiver")));
  // Without a GPS receiver the fix is none and the coordinates and the satellites carry no value; with a fix all of them do.
  auto const fix = std::get<std::string>(*find(*read_back, "position.fix"));
  bool const has_coordinates = find(*read_back, "position.latitude")->index() != 0U;
  if(fix == "none") {
    EXPECT_FALSE(has_coordinates) << "no fix, no coordinate";
    EXPECT_EQ(find(*read_back, "position.longitude")->index(), 0U);
    EXPECT_EQ(find(*read_back, "position.altitude")->index(), 0U);
    EXPECT_EQ(find(*read_back, "position.satellites")->index(), 0U);
  } else {
    EXPECT_TRUE(has_coordinates);
    EXPECT_NE(find(*read_back, "position.longitude")->index(), 0U);
    EXPECT_NE(find(*read_back, "position.altitude")->index(), 0U);
    EXPECT_NE(find(*read_back, "position.satellites")->index(), 0U);
  }
  std::println("[M] gps after the switch: fix {}, latitude {}, satellites {}", fix, show(*find(*read_back, "position.latitude")),
               show(*find(*read_back, "position.satellites")));
}

TEST_F(FshHardware, AFshWaitsForAnExternalTriggerAndIsCancelled) {
  open(1h);
  std::vector<Id> const wanted{Id{"trigger.source"}, Id{"trigger.slope"}, Id{"input_impedance"}, Id{"clock.source"}};
  auto const found = device->read(wanted, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  std::string const source0 = std::get<std::string>(*find(*found, "trigger.source"));
  std::string const slope0 = std::get<std::string>(*find(*found, "trigger.slope"));
  double const impedance0 = std::get<double>(*find(*found, "input_impedance"));
  std::string const reference0 = std::get<std::string>(*find(*found, "clock.source"));
  restore_lines = {"TRIG:SOUR " + scpi_name(source0), "TRIG:SLOP " + scpi_name(slope0), "INP:IMP " + scpi_number(impedance0),
                   "ROSC:SOUR " + scpi_name(reference0)};
  auto const report = write({{Id{"trigger.source"}, Value{std::string{"external"}}}}, "trigger source external");
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(show(report.results[0].value), "external");

  // INIT:CONT ON, and then no query while the FSH waits for its trigger.
  BenchSink waiting;
  std::atomic<bool> returned{false};
  std::optional<SteadyTime> returned_at;
  std::thread worker{[&] {
    auto const result = device->acquire(waiting);
    returned_at = std::chrono::steady_clock::now();
    returned.store(true);
    EXPECT_FALSE(result.has_value());
    if(!result.has_value()) {
      EXPECT_EQ(result.error().code, Code::cancelled);
    }
  }};
  std::this_thread::sleep_for(2s);
  auto const closed_at = std::chrono::steady_clock::now();
  waiting.request_close();
  worker.join();
  ASSERT_TRUE(returned_at.has_value());
  double const watch_took = std::chrono::duration<double>(*returned_at - closed_at).count();
  std::println("the watch's cancel returned after {:.3f} s", watch_took);
  EXPECT_LT(watch_took, 0.2);
  EXPECT_TRUE(waiting.frames().empty()) << "the watch delivers no frame while it waits";
  auto const watch_notes = waiting.notes();
  EXPECT_TRUE(std::ranges::find(watch_notes, std::string{"waiting for trigger"}) != watch_notes.end()) << "the progress says it waits for a trigger";

  // It waits for the trigger like the watch does.
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off");
  auto const armed = device->run("single_sweep", {}, progress);
  ASSERT_TRUE(armed.has_value()) << armed.error().message;
  BenchSink poll_wait;
  std::atomic<bool> returned_single{false};
  std::optional<SteadyTime> returned_single_at;
  std::thread worker_single{[&] {
    auto const result = device->acquire(poll_wait);
    returned_single_at = std::chrono::steady_clock::now();
    returned_single.store(true);
    EXPECT_FALSE(result.has_value());
    if(!result.has_value()) {
      EXPECT_EQ(result.error().code, Code::cancelled);
    }
  }};
  std::this_thread::sleep_for(2s);
  auto const closed_single_at = std::chrono::steady_clock::now();
  poll_wait.request_close();
  worker_single.join();
  ASSERT_TRUE(returned_single_at.has_value());
  double const single_took = std::chrono::duration<double>(*returned_single_at - closed_single_at).count();
  std::println("the measurement's cancel returned after {:.3f} s", single_took);
  EXPECT_LT(single_took, 0.2);
  EXPECT_TRUE(poll_wait.frames().empty()) << "the measurement delivers no frame while it waits";
  auto const poll_notes = poll_wait.notes();
  EXPECT_TRUE(std::ranges::find(poll_notes, std::string{"waiting for trigger"}) != poll_notes.end()) << "the progress says it waits for a trigger";

  // The connection still works.
  auto const during = device->read(wanted, progress);
  ASSERT_TRUE(during.has_value()) << "the read answers while the FSH waits";
  EXPECT_EQ(show(*find(*during, "trigger.source")), "external");

  // The write drops the waiting measurement with its ABOR.
  auto const back = write({{Id{"trigger.source"}, Value{source0}}}, "the source found back");
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;
  auto const restored = device->read(wanted, progress);
  ASSERT_TRUE(restored.has_value()) << restored.error().message;
  EXPECT_EQ(show(*find(*restored, "trigger.source")), source0);

  // No query between the watch's start and its end, and after the measurement's INIT only the *ESR? polls.
  if(auto const dir = record_dir(); dir.has_value()) {
    auto const sent = recording_tx(*dir / (std::string{::testing::UnitTest::GetInstance()->current_test_info()->name()} + ".jsonl"));
    auto const watch_start = std::ranges::find(sent, std::string{"INIT:CONT ON\n"});
    ASSERT_NE(watch_start, sent.end());
    auto const watch_end = std::find_if(watch_start + 1, sent.end(), [](auto const &line) { return line == "INIT:CONT OFF\n"; });
    EXPECT_EQ(watch_start + 1, watch_end) << "the watch wrote no query while it waits";
    auto const init = std::ranges::find(sent, std::string{"*CLS;:INIT;*OPC\n"});
    ASSERT_NE(init, sent.end());
    auto after = init + 1;
    while(after != sent.end() && *after == "*ESR?\n") {
      ++after;
    }
    EXPECT_GE(after - (init + 1), 3) << "the *ESR? polls while the measurement waits";
    ASSERT_NE(after, sent.end());
    EXPECT_TRUE(after->starts_with("FREQ:CENT?")) << "the write after the polls is the read's settings query";
    EXPECT_TRUE(std::ranges::none_of(sent, [](auto const &line) { return line.starts_with("TRAC:DATA?"); }))
        << "no trace query was sent while the FSH waited";
    EXPECT_TRUE(std::ranges::find(sent, std::string{"TRIG:SOUR EXT\n"}) != sent.end()) << "the measurement ran under the user's source";
  }
}

TEST_F(FshHardware, AFshReadsTheDeviceMarkerResults) {
  open(1h);
  write_ok(standard_write(), "standard");
  double const frequency = 433.92e6;

  auto raw = transport::TcpSocket::connect(*host_name, 5555, 3s);
  ASSERT_TRUE(raw.has_value()) << raw.error().message;
  auto const ask_raw = [&](char const *query) -> std::string {
    EXPECT_TRUE(raw->write(std::string{query} + "\n").has_value());
    auto reply = raw->read_until("\n", 5s);
    EXPECT_TRUE(reply.has_value()) << query << ": " << (reply.has_value() ? "" : reply.error().message);
    return reply.value_or(std::string{});
  };
  char const *const save_query =
      "CALC:MARK1:STAT?;:CALC:MARK1:COUN:STAT?;:CALC:MARK1:FUNC:NOIS:STAT?;:CALC:MARK1:FUNC:NDBD:STAT?;:CALC:MARK1:FUNC:NDBD?";
  auto const save0 = ask_raw(save_query);
  std::println("the save line as found: {}", save0);
  std::vector<std::string> parts;
  for(std::size_t start = 0;;) {
    auto const end = save0.find(';', start);
    parts.push_back(save0.substr(start, end == std::string::npos ? end : end - start));
    if(end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  ASSERT_EQ(parts.size(), 5U) << save0;
  auto const on_off = [](std::string const &flag) { return flag == "1" ? "ON" : "OFF"; };
  restore_lines = {std::string{"CALC:MARK1 "} + on_off(parts[0]),
                   std::string{"CALC:MARK1:COUN "} + on_off(parts[1]),
                   std::string{"CALC:MARK1:FUNC:NOIS "} + on_off(parts[2]),
                   std::string{"CALC:MARK1:FUNC:NDBD:STAT "} + on_off(parts[3]),
                   "CALC:MARK1:FUNC:NDBD " + parts[4],
                   "INIT:CONT ON"};

  auto const counter = device->run("frequency_counter", {{Id{"frequency"}, Value{frequency}}}, progress);
  ASSERT_TRUE(counter.has_value()) << counter.error().message;
  ASSERT_NE(find(*counter, "frequency"), nullptr);
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(*counter, "frequency")) || std::holds_alternative<double>(*find(*counter, "frequency")));
  std::println("the counter's answer: {}", show(*find(*counter, "frequency")));
  EXPECT_EQ(ask_raw(save_query), save0) << "the save line is as found after the counter";

  auto const noise = device->run("noise_marker", {{Id{"frequency"}, Value{frequency}}}, progress);
  ASSERT_TRUE(noise.has_value()) << noise.error().message;
  ASSERT_NE(find(*noise, "noise"), nullptr);
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(*noise, "noise")) || std::holds_alternative<double>(*find(*noise, "noise")));
  std::println("the noise marker's answer (the level unit per Hz): {}", show(*find(*noise, "noise")));
  EXPECT_EQ(ask_raw(save_query), save0) << "the save line is as found after the noise marker";

  auto const ndb = device->run("ndb_down", {{Id{"frequency"}, Value{frequency}}, {Id{"db"}, Value{6.0}}}, progress);
  ASSERT_TRUE(ndb.has_value()) << ndb.error().message;
  for(char const *id : {"left_frequency", "right_frequency", "bandwidth"}) {
    ASSERT_NE(find(*ndb, id), nullptr) << id;
    EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(*ndb, id)) || std::holds_alternative<double>(*find(*ndb, id)));
    std::println("{} {}", id, show(*find(*ndb, id)));
  }
  EXPECT_EQ(ask_raw(save_query), save0) << "the save line is as found after N dB down";

  // The marker actions need a frequency window: under zero span the run is refused and sends nothing.
  write_ok({{Id{"sweep.span"}, Value{0.0}}}, "span 0");
  auto const refused = device->run("noise_marker", {{Id{"frequency"}, Value{frequency}}}, progress);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, Code::invalid_argument);
  EXPECT_NE(refused.error().message.find("the marker actions need a frequency window"), std::string::npos) << refused.error().message;
  write_ok({{Id{"sweep.span"}, Value{2e6}}}, "the span back");
}

} // namespace
