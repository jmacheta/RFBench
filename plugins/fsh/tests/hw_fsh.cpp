// The hardware tests of doc/plugins/fsh.md §5 and doc/development/hardware_bench.md: the FSH20 on this bench at RFBENCH_FSH_HOST, with
// recordings for the unit tests. They skip unless RFBENCH_HARDWARE=1 and RFBENCH_FSH_HOST are set, and a test whose FSH does not
// answer *IDN? within 5 s of the fixture's probe skips with a message naming it; with RFBENCH_RECORD_DIR set, each records to
// <dir>/<test>.jsonl. Port 2 is cabled through 10 dB to port 1; the P7b network analyzer tests run the tracking generator at the
// bench rule's level (-20 dBm, rule 3) while a sweep runs, and the fixture's teardown switches the instrument back to SAN with a mode write after its reopen, where the
// generator is off. The advanced tests AFshSweepsOnceSeesTheNoiseFloor and AFshMeasuresTheThruOfTheTrackingGenerator (label
// hardware_rf) skip unless RFBENCH_RF_SETUP names the setup fsh_input_10db.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <print>
#include <ranges>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/test_support/hw_tiers.hpp"
#include "rfbench/transport/tcp_socket.hpp"

#include "rfbench/plugins/fsh/fsh_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::fsh;
using namespace std::chrono_literals;
using SteadyTime = std::chrono::steady_clock::time_point;

std::optional<std::string> fsh_host() {
  char const *host = std::getenv("RFBENCH_FSH_HOST"); // NOLINT(concurrency-mt-unsafe): the bench test is single-threaded, so getenv never races
  if (!test_support::hardware_requested() || host == nullptr || std::string_view{host}.empty()) {
    return std::nullopt;
  }
  return std::string{host};
}

std::optional<std::filesystem::path> record_dir() {
  char const *value = std::getenv("RFBENCH_RECORD_DIR"); // NOLINT(concurrency-mt-unsafe): the bench test is single-threaded, so getenv never races
  if (value == nullptr || std::string_view{value}.empty()) {
    return std::nullopt;
  }
  return std::filesystem::path{value};
}

bool value_equals(Value const &left, Value const &right) {
  if (left.index() != right.index()) {
    return false;
  }
  return std::visit(
      [&](auto const &first) -> bool {
        using T = std::decay_t<decltype(first)>;
        if constexpr (std::is_same_v<T, device::Table>) {
          auto const &second = std::get<device::Table>(right);
          return first.columns == second.columns && first.rows == second.rows;
        } else {
          return first == std::get<T>(right);
        }
      },
      left);
}

std::string show(Value const &value) {
  return std::visit(
      [](auto const &given) -> std::string {
        using T = std::decay_t<decltype(given)>;
        if constexpr (std::is_same_v<T, std::monostate>) {
          return "none";
        } else if constexpr (std::is_same_v<T, bool>) {
          return given ? "true" : "false";
        } else if constexpr (std::is_same_v<T, std::int64_t> || std::is_same_v<T, double>) {
          return std::to_string(given);
        } else if constexpr (std::is_same_v<T, std::string>) {
          return given;
        } else {
          return "(composite)";
        }
      },
      value);
}

std::string_view outcome_name(Outcome outcome) {
  if (outcome == Outcome::applied) {
    return "applied";
  }
  if (outcome == Outcome::coerced) {
    return "coerced";
  }
  return "rejected";
}

// The Progress and Sink of the bench: it records what the plugin reports and ends acquire by one of its rules (idle after a number of
// frames, pause or idle at a time, close on request, always idle at a limit so that no call can run on).
class BenchSink final : public Sink {
public:
  void report(double fraction, std::string_view note) override {
    std::scoped_lock const lock{mutex};
    report_fractions.push_back(fraction);
    report_notes.emplace_back(note);
  }
  void busy_until([[maybe_unused]] SteadyTime expected_end, [[maybe_unused]] std::string_view note) override {
    std::scoped_lock const lock{mutex};
    ++busy_calls;
  }
  void not_busy() override {
    std::scoped_lock const lock{mutex};
    ++not_busy_calls;
  }
  [[nodiscard]] StopReason stop_requested() const override {
    if (close_requested.load()) {
      return StopReason::close;
    }
    std::scoped_lock const lock{mutex};
    auto const now = std::chrono::steady_clock::now();
    if (pause_at.has_value() && now >= *pause_at) {
      return StopReason::pause;
    }
    if ((idle_after != 0 && received_frames.size() >= idle_after) || (stop_at.has_value() && now >= *stop_at)) {
      return StopReason::idle;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    std::scoped_lock const lock{mutex};
    received_frames.push_back(std::make_shared<Frame>(std::move(frame)));
  }
  void changed(Values values, [[maybe_unused]] std::uint64_t sequence) override {
    std::scoped_lock const lock{mutex};
    received_changes.push_back(std::move(values));
  }
  void schema_changed() override {}

  void idle_after_frames(std::size_t count) {
    std::scoped_lock const lock{mutex};
    idle_after = count;
  }
  void pause_in(std::chrono::milliseconds delay) {
    std::scoped_lock const lock{mutex};
    pause_at = std::chrono::steady_clock::now() + delay;
  }
  void stop_in(std::chrono::milliseconds limit) {
    std::scoped_lock const lock{mutex};
    stop_at = std::chrono::steady_clock::now() + limit;
  }
  void request_close() { close_requested.store(true); }

  [[nodiscard]] std::vector<std::shared_ptr<Frame const>> frames() const {
    std::scoped_lock const lock{mutex};
    return {received_frames.begin(), received_frames.end()};
  }
  [[nodiscard]] std::vector<double> reports() const {
    std::scoped_lock const lock{mutex};
    return report_fractions;
  }
  [[nodiscard]] std::vector<std::string> notes() const {
    std::scoped_lock const lock{mutex};
    return report_notes;
  }
  [[nodiscard]] std::size_t busy_count() const {
    std::scoped_lock const lock{mutex};
    return busy_calls;
  }
  [[nodiscard]] std::size_t not_busy_count() const {
    std::scoped_lock const lock{mutex};
    return not_busy_calls;
  }
  [[nodiscard]] std::vector<Values> changed() const {
    std::scoped_lock const lock{mutex};
    return received_changes;
  }

private:
  mutable std::mutex mutex;
  std::atomic<bool> close_requested{false};
  std::size_t idle_after = 0;
  std::optional<SteadyTime> pause_at;
  std::optional<SteadyTime> stop_at;
  std::vector<std::shared_ptr<Frame>> received_frames;
  std::vector<double> report_fractions;
  std::vector<std::string> report_notes;
  std::size_t busy_calls = 0;
  std::size_t not_busy_calls = 0;
  std::vector<Values> received_changes;
};

class QuietHost final : public Host {
public:
  void log([[maybe_unused]] Level level, [[maybe_unused]] std::string message) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

Value const *find(Values const &values, std::string_view id) {
  for (auto const &[name, value] : values) {
    if (name == id) {
      return &value;
    }
  }
  return nullptr;
}

double seconds_since(SteadyTime start) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); }

// A number the way the FSH's SCPI takes it.
std::string scpi_number(double value) {
  std::array<char, 32> buffer{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg,cert-err33-c): std::format has no %g and the command bytes must stay as the manual spells them; the buffer is far larger than one number
  std::snprintf(buffer.data(), buffer.size(), "%g", value);
  return buffer.data();
}

// The SCPI name of one of the choice ids of the four P5p4 parameters (fsh.md §4).
std::string scpi_name(std::string_view id) {
  if (id == "free_run") {
    return "IMM";
  }
  if (id == "external") {
    return "EXT";
  }
  if (id == "internal") {
    return "INT";
  }
  if (id == "video") {
    return "VID";
  }
  if (id == "rising") {
    return "POS";
  }
  if (id == "falling") {
    return "NEG";
  }
  return std::string{id};
}

// The median of a frame's 631 levels, in the frame's unit.
double trace_median(Frame const &frame) {
  auto levels = std::get<std::vector<float>>(frame.channels[0].data);
  std::ranges::sort(levels);
  return static_cast<double>(levels[levels.size() / 2]);
}

// The commands the open no longer sends (P5z, fsh.md §2b): a recording of the open holds none of them.
constexpr std::array<std::string_view, 5> open_state_changes{"INIT:CONT", "FORM ", "FREQ:MODE", "TRIG:SOUR ", "SOUR:TG:POW"};

/**
 * Reads the data of every write of a recording, in order.
 *
 * @param file the recording to read
 *
 * @return the bytes of its "tx" lines; a line that is no JSON object counts as nothing
 */
std::vector<std::string> recording_tx(std::filesystem::path const &file) {
  std::vector<std::string> sent;
  std::ifstream input{file};
  std::string text;
  while (std::getline(input, text)) {
    auto const json = nlohmann::json::parse(text, nullptr, false);
    if (json.is_object() && json.value("dir", "") == "tx" && json.contains("data") && json["data"].is_string()) {
      sent.push_back(json["data"].get<std::string>());
    }
  }
  return sent;
}

// The one write of fsh.md §5 after open.
Values standard_write() {
  return {{Id{"sweep.center"}, Value{433.92e6}},
          {Id{"sweep.span"}, Value{2e6}},
          {Id{"rbw.auto"}, Value{false}},
          {Id{"rbw"}, Value{30e3}},
          {Id{"vbw.auto"}, Value{true}},
          {Id{"trace[1].mode"}, Value{std::string{"clear_write"}}},
          {Id{"trace[1].average_count"}, Value{std::int64_t{1}}},
          {Id{"ref_level"}, Value{-30.0}},
          {Id{"attenuation.auto"}, Value{false}},
          {Id{"attenuation"}, Value{10.0}},
          {Id{"preamp"}, Value{false}},
          {Id{"sweep_time.auto"}, Value{true}}};
}

// The one NAN write of fsh.md §5 after the mode switch: the tracking generator at the bench rule's level (rule 3).
Values standard_nan_write() {
  return {{Id{"sweep.start"}, Value{950e6}},
          {Id{"sweep.stop"}, Value{1.05e9}},
          {Id{"if_bandwidth"}, Value{10e3}},
          {Id{"s_parameters.select"}, Value{std::string{"transmission"}}},
          {Id{"generator.level"}, Value{-20.0}}};
}

// The bench FSH: opened over a recorded TCP socket, and reopened and written back to the analyzer mode after every test so that it ends in spectrum mode with no output.
class FshHardware : public ::testing::Test {
protected:
  void SetUp() override {
    host_name = fsh_host();
    if (!host_name.has_value()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 and RFBENCH_FSH_HOST are required";
    }
    // The basic tier finds the FSH by *IDN? within 5 s (plan P5h); the probe's connection closes with the socket.
    auto socket = transport::TcpSocket::connect(*host_name, 5555, 3s);
    if (!socket.has_value()) {
      GTEST_SKIP() << "no R&S FSH at " << *host_name << ": " << socket.error().message;
    }
    if (!socket->write("*IDN?\n").has_value() || !socket->read_until("\n", 5s).has_value()) {
      GTEST_SKIP() << "the R&S FSH at " << *host_name << " does not answer *IDN? within 5 s";
    }
    probed = true;
  }

  void TearDown() override {
    device.reset(); // writes ABOR when a measurement is pending
    if (!probed) {
      return;
    }
    if (!restore_lines.empty()) { // back to what the test found, also when one of its asserts failed
      auto socket = transport::TcpSocket::connect(*host_name, 5555, 3s);
      EXPECT_TRUE(socket.has_value()) << (socket.has_value() ? "" : socket.error().message);
      if (socket.has_value()) {
        for (auto const &line : restore_lines) {
          EXPECT_TRUE(socket->write(line + "\n").has_value());
        }
      }
    }
    auto reopened = connect(false, {});
    EXPECT_TRUE(reopened.has_value()) << (reopened.has_value() ? "" : reopened.error().message); // the open changes nothing, the mode included (§2b)
    if (reopened.has_value()) { // an instrument left in NAN goes back to SAN by the write of the mode (§2c); one in SAN is asked INST? only
      auto const back = (*reopened)->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, progress);
      EXPECT_TRUE(back.has_value()) << (back.has_value() ? "" : back.error().message);
    }
  }

  Result<std::unique_ptr<Device>> connect(bool recorded, FshOptions options, std::optional<std::string> name = std::nullopt,
                                          std::optional<std::filesystem::path> record_path = std::nullopt) {
    auto socket = transport::TcpSocket::connect(*host_name, 5555, 3s);
    if (!socket.has_value()) {
      return std::unexpected{to_device_error(socket.error())};
    }
    std::unique_ptr<transport::Stream> stream = std::make_unique<transport::TcpSocket>(std::move(*socket));
    std::optional<std::filesystem::path> file;
    if (record_path.has_value()) {
      file = *record_path; // the test's own recording, whatever RFBENCH_RECORD_DIR says
    } else if (recorded) {
      if (auto const dir = record_dir(); dir.has_value()) {
        std::filesystem::create_directories(*dir);
        file = *dir / ((name.has_value() ? *name : ::testing::UnitTest::GetInstance()->current_test_info()->name()) + std::string{".jsonl"});
      }
    }
    if (file.has_value()) {
      auto wrapped = transport::record(std::move(stream), *file);
      if (!wrapped.has_value()) {
        return std::unexpected{to_device_error(wrapped.error())};
      }
      stream = std::move(*wrapped);
    }
    return open_fsh(std::move(stream), host, progress, options);
  }

  // Opens the test's recorded session; status_interval 1 h unless the test says otherwise.
  void open(std::chrono::milliseconds status_interval = 1h) {
    FshOptions options;
    options.status_interval = status_interval;
    auto opened = connect(true, options);
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device = std::move(*opened);
  }

  // Writes, logs every outcome, and returns the report.
  WriteReport write(Values const &changes, char const *what) {
    auto const start = std::chrono::steady_clock::now();
    auto report = device->write(changes, progress);
    EXPECT_TRUE(report.has_value()) << what << ": " << (report.has_value() ? "" : report.error().message);
    if (!report.has_value()) {
      return {};
    }
    EXPECT_LT(seconds_since(start), 15.0) << what << ": a write takes more than 15 s";
    for (auto const &result : report->results) {
      std::println("[M] {:<28} {:<26} {:<8} -> {} {}", what, result.id, std::string{outcome_name(result.outcome)}, show(result.value),
                   result.message);
    }
    for (auto const &[id, value] : report->changed) {
      std::println("[M]   changed {} = {}", id, show(value));
    }
    return *report;
  }

  void write_ok(Values const &changes, char const *what) {
    auto const report = write(changes, what);
    for (auto const &result : report.results) {
      EXPECT_NE(result.outcome, Outcome::rejected) << what << ": " << result.id << ": " << result.message;
    }
  }

  // One acquire call that ends idle after the frames, or at the limit.
  std::vector<std::shared_ptr<Frame const>> measure(std::size_t frames, std::chrono::milliseconds limit) {
    BenchSink sink;
    sink.idle_after_frames(frames);
    sink.stop_in(limit);
    auto const done = device->acquire(sink);
    EXPECT_TRUE(done.has_value()) << (done.has_value() ? "" : done.error().message);
    return sink.frames();
  }

  QuietHost host;
  BenchSink progress;
  std::optional<std::string> host_name;
  bool probed = false; // the fixture's SetUp answered *IDN?; only then does TearDown reopen
  std::vector<std::string> restore_lines; // SCPI lines that bring the instrument back to what the test found; TearDown writes them
  std::unique_ptr<Device> device;
};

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

  // M5: a second connection while one is open.
  auto second = transport::TcpSocket::connect(*host_name, 5555, 3s);
  if (!second.has_value()) {
    std::println("[M5] the second connection is refused: {}", second.error().message);
  } else {
    bool const written = second->write("*IDN?\n").has_value();
    auto const reply = second->read_until("\n", 3s);
    std::println("[M5] the second connection is accepted; written {}; reply: {}", written,
                 reply.has_value() ? *reply : reply.error().message);
  }
  auto const values = device->read({}, progress);
  ASSERT_TRUE(values.has_value()) << "the open device after the second connection: " << values.error().message;
  std::println("[M5] a read({{}}) of the open device after it: ok, {} values", values->size());
}

TEST_F(FshHardware, AFshOpens) {
  open(1000ms);
  // P5h2 rule 1: the test writes the mode its assertion needs instead of assuming the instrument's previous state.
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
  for (Parameter const &parameter : schema.parameters) {
    if (parameter.access != Access::write) {
      EXPECT_NE(find(*values, parameter.id), nullptr) << "no value of " << parameter.id;
    }
  }
  std::println("[M] options {}, battery_percent {}, power_source {}", show(*find(*values, "options")),
               show(*find(*values, "battery_percent")), show(*find(*values, "power_source")));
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
  // The generator runs for under a second at its kept level (at most 0 dBm, -10 dBm at port 1) until the probe lowers it (§5).
  {
    auto socket = transport::TcpSocket::connect(*host_name, 5555, 3s);
    ASSERT_TRUE(socket.has_value()) << socket.error().message;
    ASSERT_TRUE(socket->write("INST NAN\n").has_value());
    auto const start = std::chrono::steady_clock::now();
    bool entered = false;
    while (!entered && seconds_since(start) < 20.0) {
      ASSERT_TRUE(socket->write("INST?\n").has_value());
      auto const reply = socket->read_until("\n", 1s);
      entered = reply.has_value() && reply->starts_with("NAN");
      if (!entered) {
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
  EXPECT_LE(took, 5.0); // no mode switch: the open reads the network analyzer settings (§2b)
  auto const values = device->read({Id{"mode"}}, progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_EQ(show((*values)[0].second), "network_analyzer");
  EXPECT_EQ(device->schema().streams.front().id, Id{"s_parameters"});
}

// The basic tier (plan P5h2): one continuous sweep, the frame's shape only — the noise floor at the input is the
// advanced test AFshSweepsOnceSeesTheNoiseFloor below.
TEST_F(FshHardware, AFshSweepsOnce) {
  open();
  write_ok(standard_write(), "standard");
  auto const start = std::chrono::steady_clock::now();
  auto const frames = measure(1, 15s);
  std::println("[M6] one sweep at 0.02 s took {:.3f} s", seconds_since(start));
  ASSERT_EQ(frames.size(), 1U);
  auto const &frame = *frames[0];
  ASSERT_EQ(frame.channels.size(), 1U);
  auto const &levels = std::get<std::vector<float>>(frame.channels[0].data);
  ASSERT_EQ(levels.size(), 631U);
  EXPECT_TRUE(std::ranges::all_of(levels, [](float level) { return std::isfinite(level); }));
  auto sorted = levels;
  std::ranges::sort(sorted);
  std::println("[M] trace min {:.1f} median {:.1f} max {:.1f} dBm", static_cast<double>(sorted.front()),
               static_cast<double>(sorted[315]), static_cast<double>(sorted.back()));
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_DOUBLE_EQ(grid.start, 432.92e6);
  EXPECT_DOUBLE_EQ(grid.stop, 434.92e6);
  EXPECT_FALSE(frame.uncalibrated);
  EXPECT_FALSE(frame.overload);
}

// P5h2 advanced tier: the noise floor at the input is an assertion on what the RF input sees, so it runs only with the
// cabling fsh_input_10db (port 2 through the 10 dB attenuator into port 1, tracking generator off).
TEST_F(FshHardware, AFshSweepsOnceSeesTheNoiseFloor) {
  if (!test_support::rf_setup("fsh_input_10db")) {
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
  EXPECT_LT(levels[315], -80.0F) << "the noise floor at the attenuated input is above -80 dBm (v1 trace: -99 to -90 dBm, median -94.4)";
}

TEST_F(FshHardware, AFshSweepsInZeroSpanAndWithAnAverage) {
  open();
  write_ok(standard_write(), "standard");
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off"); // the single-measurement sessions of §5
  write_ok({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}}, "zero span");
  auto const armed = device->run("single_sweep", {}, progress);
  ASSERT_TRUE(armed.has_value()) << armed.error().message;
  auto start = std::chrono::steady_clock::now();
  auto frames = measure(1, 15s);
  std::println("[M6] a zero-span sweep of 0.1 s took {:.3f} s", seconds_since(start));
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0]->x.unit, "s");
  auto const &grid = std::get<Grid>(frames[0]->x.points);
  std::println("[M3] zero-span axis {:.6f} to {:.6f} s, {} points", grid.start, grid.stop, grid.count);
  EXPECT_DOUBLE_EQ(grid.start, 0.0);
  EXPECT_DOUBLE_EQ(grid.stop, 0.1); // the axis runs to the sweep time the session set (device model §6)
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
  std::println("[M6] four averaged sweeps took {:.3f} s", seconds_since(start));
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(show(*find(frames[0]->provenance, "trace[1].mode")), "average");
  EXPECT_EQ(std::get<std::int64_t>(*find(frames[0]->provenance, "trace[1].average_count")), 4);
}

TEST_F(FshHardware, AFshReadsBackEverySetting) {
  open();
  write_ok(standard_write(), "standard");
  auto const real = [](char const *id, double value) { return Values{{Id{id}, Value{value}}}; };
  auto const flag = [](char const *id, bool value) { return Values{{Id{id}, Value{value}}}; };
  auto const text = [](char const *id, char const *value) { return Values{{Id{id}, Value{std::string{value}}}}; };
  struct Step {
    char const *what;
    Values changes;
  };
  std::vector<Step> steps{
      {"center", real("sweep.center", 433.5e6)},
      {"span", real("sweep.span", 4e6)},
      {"start", real("sweep.start", 433e6)},
      {"stop", real("sweep.stop", 435e6)},
      {"rbw 30 kHz", real("rbw", 30e3)},
      {"rbw 4 kHz", real("rbw", 4e3)},
      {"rbw.auto true", flag("rbw.auto", true)},
      {"rbw 100 kHz with rbw.auto on", real("rbw", 100e3)}, // M1: a lone value's effect on its auto switch
      {"rbw.auto false", flag("rbw.auto", false)},
      {"vbw 10 kHz", real("vbw", 10e3)},
      {"vbw.auto true", flag("vbw.auto", true)},
      {"vbw.auto false", flag("vbw.auto", false)},
      {"ref_level -30", real("ref_level", -30)},
      {"offset 3", real("ref_level.offset", 3)},
      {"offset 0", real("ref_level.offset", 0)},
      {"attenuation 10", real("attenuation", 10)},
      {"attenuation 7", real("attenuation", 7)},
      {"attenuation.auto true", flag("attenuation.auto", true)},
      {"attenuation 10 with auto on", real("attenuation", 10)}, // M1
      {"attenuation.auto false", flag("attenuation.auto", false)},
      {"preamp true", flag("preamp", true)},
      {"attenuation 40 with preamp", real("attenuation", 40)},
      {"preamp false", flag("preamp", false)},
      {"sweep_time 0.0001", real("sweep_time", 0.0001)}, // M3: the manual minimum
      {"sweep_time 0.001", real("sweep_time", 0.001)},
      {"sweep_time 0.01", real("sweep_time", 0.01)},
      {"sweep_time 0.5", real("sweep_time", 0.5)},
      {"sweep_time.auto true", flag("sweep_time.auto", true)},
  };
  for (char const *detector : {"auto_peak", "peak", "neg_peak", "sample", "rms"}) {
    steps.push_back({detector, text("detector", detector)});
  }
  for (char const *mode : {"clear_write", "max_hold", "min_hold", "average"}) {
    steps.push_back({"neg_peak before the trace mode", text("detector", "neg_peak")}); // M8: does the trace mode change the detector
    steps.push_back({mode, text("trace[1].mode", mode)});
  }
  steps.push_back({"count 4", Values{{Id{"trace[1].average_count"}, Value{std::int64_t{4}}}}});
  steps.push_back({"continuous false", flag("continuous", false)});
  steps.push_back({"continuous true", flag("continuous", true)});
  steps.push_back({"mode analyzer", text("mode", "analyzer")});
  steps.push_back({"center 433.92 MHz, span 30 GHz", Values{{Id{"sweep.center"}, Value{433.92e6}}, {Id{"sweep.span"}, Value{30e9}}}});
  for (Step const &step : steps) {
    (void)write(step.changes, step.what);
  }
}

TEST_F(FshHardware, AFshWritesEverySettingInOneWrite) {
  open();
  auto const found = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  std::string const unit0 = std::get<std::string>(*find(*found, "unit.power"));
  Values changes = standard_write();
  for (auto &[id, value] : changes) {
    if (id == "vbw.auto") { // the standard write has it true; this write sets it false with a vbw
      value = Value{false};
    }
  }
  changes.emplace_back(Id{"vbw"}, Value{10e3});
  changes.emplace_back(Id{"detector"}, Value{std::string{"rms"}});
  changes.emplace_back(Id{"ref_level.offset"}, Value{0.0});
  changes.emplace_back(Id{"unit.power"}, Value{std::string{"DBUV"}}); // the unit goes before the window and the level (§2c)
  changes.emplace_back(Id{"mode"}, Value{std::string{"analyzer"}});
  changes.emplace_back(Id{"continuous"}, Value{true});
  // The plugin's order is fixed (§2c); the request is in the reverse of it.
  auto const rank = [](Id const &id) {
    static std::vector<std::string> const order{"mode", "unit.power", "sweep.center", "sweep.span", "rbw.auto", "rbw", "vbw.auto", "vbw",
                                                "trace[1].mode", "trace[1].average_count", "detector", "ref_level.offset", "ref_level",
                                                "attenuation.auto", "attenuation", "preamp", "sweep_time.auto", "continuous"};
    return std::ranges::find(order, id) - order.begin();
  };
  std::ranges::sort(changes, [&](auto const &first, auto const &second) { return rank(first.first) > rank(second.first); });
  auto const report = write(changes, "every setting");
  ASSERT_EQ(report.results.size(), changes.size());
  for (std::size_t const index : std::views::iota(std::size_t{0}, changes.size())) {
    EXPECT_EQ(report.results[index].id, changes[index].first);
    EXPECT_NE(report.results[index].outcome, Outcome::rejected) << report.results[index].id << ": " << report.results[index].message;
  }
  EXPECT_EQ(report.schema_changed, unit0 != "DBUV") << "the write changed the unit";
  // The unit and the reference level go back to what the session found (bench rules).
  write_ok({{Id{"unit.power"}, Value{unit0}}, {Id{"ref_level"}, Value{-30.0}}}, "restore the unit and the level");
  auto const back = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_EQ(show(*find(*back, "unit.power")), unit0);
}

TEST_F(FshHardware, AFshSweepOfTenSecondsReportsProgress) {
  open();
  write_ok(standard_write(), "standard");
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off"); // the single-measurement sessions of §5
  write_ok({{Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{10.0}}}, "sweep time 10 s");
  double const estimate = 10.0 + 0.3;
  auto const arm = [&] {
    auto const done = device->run("single_sweep", {}, progress);
    ASSERT_TRUE(done.has_value()) << done.error().message;
  };

  // Phase 1: one frame, reports, no busy.
  {
    arm();
    BenchSink sink;
    sink.idle_after_frames(1);
    sink.stop_in(40s);
    auto const start = std::chrono::steady_clock::now();
    ASSERT_TRUE(device->acquire(sink).has_value());
    double const took = seconds_since(start);
    std::println("[M6] a sweep of 10 s took {:.3f} s", took);
    ASSERT_EQ(sink.frames().size(), 1U);
    EXPECT_GE(took, 0.5 * estimate);
    EXPECT_LE(took, 1.5 * estimate);
    auto const reports = sink.reports();
    EXPECT_GE(reports.size(), 10U);
    EXPECT_TRUE(std::ranges::is_sorted(reports));
    EXPECT_TRUE(std::ranges::all_of(reports, [](double fraction) { return fraction <= 0.99; }));
    EXPECT_EQ(sink.busy_count(), 0U);
  }

  // Phase 2: pause 2 s after INIT; a read during the sweep (M7), then that frame arrives.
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
    std::println("[M7] read({{}}) during a sweep took {:.3f} s", seconds_since(start));
    auto const frames = measure(1, 40s);
    EXPECT_EQ(frames.size(), 1U);
  }

  // Phase 3: a write of rbw during a sweep aborts it; the next frame has the new sequence and rbw.
  {
    arm();
    BenchSink sink;
    sink.pause_in(2s);
    ASSERT_TRUE(device->acquire(sink).has_value());
    auto const start = std::chrono::steady_clock::now();
    auto const report = write({{Id{"rbw"}, Value{10e3}}}, "rbw during a sweep");
    EXPECT_LT(seconds_since(start), 5.0);
    std::println("[M7] write of rbw during a sweep took {:.3f} s", seconds_since(start));
    arm();
    auto const frames = measure(1, 40s);
    ASSERT_EQ(frames.size(), 1U);
    EXPECT_EQ(frames[0]->settings_sequence, report.settings_sequence);
    EXPECT_DOUBLE_EQ(std::get<double>(*find(frames[0]->provenance, "rbw")), 10e3);
  }

  // Phase 4: continuous off keeps the paused sweep; single_sweep arms one.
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
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off"); // the single-measurement sessions of §5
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

// What the runner reports; the sequences it saw and the frames it delivered.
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
      if (sequence < last_sequence && sequence != 0) {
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
  std::vector<std::pair<SteadyTime, std::uint64_t>> frame_arrivals; // the arrival time and the settings sequence of every frame
};

TEST_F(FshHardware, AFshDeliversAtLeastTwoFramesPerSecondInContinuousMode) {
  open();
  write_ok(standard_write(), "standard"); // the sweep time reads back 0.02 s (§5)
  RunnerRecorder recorder;
  SteadyClock const clock;
  auto runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  auto const start = std::chrono::steady_clock::now();
  runner->watch();
  // A write of rbw 10 kHz during the run; the frames after it carry its settings sequence.
  std::atomic<int> state{0};
  std::atomic<std::uint64_t> write_sequence{0};
  auto const issue = std::chrono::steady_clock::now();
  runner->write({{Id{"rbw"}, Value{10e3}}}, [&](Result<WriteReport> report) {
    if (report.has_value()) {
      write_sequence.store(report->settings_sequence);
      state.store(1);
    } else {
      state.store(2);
    }
  });
  ASSERT_TRUE(recorder.wait_for([&] { return state.load() != 0; }, 30s));
  ASSERT_EQ(state.load(), 1) << "the write during the run failed";
  while (seconds_since(start) < 10.0) {
    std::this_thread::sleep_for(100ms);
  }
  EXPECT_GE(recorder.frames(), 20U) << "fewer than two frames per second in continuous mode";
  // Every frame after the first one following the write carries the write's settings sequence or later (§5).
  auto const log = recorder.frame_log();
  std::size_t first_following = log.size();
  for (std::size_t const index : std::views::iota(std::size_t{0}, log.size())) {
    if (log[index].first >= issue) {
      first_following = index;
      break;
    }
  }
  ASSERT_LT(first_following, log.size()) << "no frame arrived after the write";
  for (std::size_t const index : std::views::iota(first_following + 1, log.size())) {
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
  while (state.load() == 0 && seconds_since(start) < 40.0) {
    std::this_thread::sleep_for(50ms);
  }
  ASSERT_EQ(state.load(), 1) << "the write during acquisition";
  EXPECT_TRUE(recorder.saw(Id{"rbw"}, Value{10e3}));

  while (seconds_since(start) < 15.0) {
    std::this_thread::sleep_for(100ms);
  }
  state.store(0);
  runner->write({{Id{"continuous"}, Value{false}}}, [&](Result<WriteReport> report) { state.store(report.has_value() ? 1 : 2); });
  while (state.load() == 0 && seconds_since(start) < 30.0) {
    std::this_thread::sleep_for(50ms);
  }
  ASSERT_EQ(state.load(), 1) << "the write of continuous";
  std::this_thread::sleep_for(2s);
  auto const frames_after_off = recorder.frames();
  while (seconds_since(start) < 55.0) {
    std::this_thread::sleep_for(100ms);
  }
  EXPECT_GE(frames_after_off, 2U);
  EXPECT_EQ(recorder.frames(), frames_after_off) << "frames came after continuous was off";
  EXPECT_FALSE(recorder.unresponsive_seen.load());
  EXPECT_FALSE(recorder.decreased) << "the settings sequence went down";
  runner->close();
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.closed_seen; }, 5s));
}

// fsh.md §5: the display range writes and reads back; it shapes no data, so the sequence stands (§2c).
TEST_F(FshHardware, AFshWritesAndReadsBackTheDisplayRange) {
  open();
  auto const before = device->read({Id{"display.range"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  ASSERT_NE(find(*before, "display.range"), nullptr);
  double const range0 = std::get<double>(*find(*before, "display.range"));
  restore_lines = {"DISP:TRAC:Y " + scpi_number(range0)};

  auto const report = write({{Id{"display.range"}, Value{50.0}}}, "display.range 50");
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[0].value), 50.0); // field 21 of the read-back query
  EXPECT_EQ(report.settings_sequence, 1U); // the display range shapes no data: the sequence stands

  auto const after = device->read({Id{"display.range"}}, progress);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "display.range")), 50.0);

  write_ok({{Id{"display.range"}, Value{range0}}}, "restore the display range");
  auto const back = device->read({Id{"display.range"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*back, "display.range")), range0);
}

// P5y (device model §4, fsh.md §2b): the open reads the instrument's settings and resets none of them — a non-default
// RBW and attenuation set through the plugin survive the close and the next open, which reads them back as the
// instrument's. The settings stay as the test left them: keeping them is the behaviour under test.
TEST_F(FshHardware, AFshKeepsTheRbwAndAttenuationAcrossACloseAndOpen) {
  open();
  write_ok({{Id{"rbw"}, Value{10e3}}, {Id{"attenuation"}, Value{15.0}}}, "RBW 10 kHz, attenuation 15 dB");
  auto const before = device->read({Id{"rbw"}, Id{"attenuation"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  ASSERT_NE(find(*before, "rbw"), nullptr);
  ASSERT_NE(find(*before, "attenuation"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*before, "rbw")), 10e3);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*before, "attenuation")), 15.0);

  device.reset(); // close: the instrument keeps its settings; the open resets none (fsh.md §2b)
  auto reopened = connect(false, {});
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  device = std::move(*reopened);

  auto const after = device->read({Id{"rbw"}, Id{"attenuation"}}, progress);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "rbw")), 10e3) << "the next open reset the RBW";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "attenuation")), 15.0) << "the next open reset the attenuation";
}

// P5z (device model §4, fsh.md §2b): the open changes nothing — the non-default RBW and attenuation of the previous
// write survive the close and the next open, and the recording of that open holds no state-changing command: none of
// the commands the open no longer sends is in it.
TEST_F(FshHardware, AFshKeepsTheRbwAndAttenuationAndTheOpenChangesNothing) {
  open();
  write_ok({{Id{"rbw"}, Value{10e3}}, {Id{"attenuation"}, Value{15.0}}}, "RBW 10 kHz, attenuation 15 dB");

  device.reset(); // close: the instrument keeps its settings; the open resets none (fsh.md §2b)
  std::filesystem::path const recording = std::filesystem::temp_directory_path() / "p5z_fsh_open_recording.jsonl";
  std::filesystem::remove(recording);
  auto reopened = connect(false, FshOptions{}, std::nullopt, recording);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  device = std::move(*reopened);

  auto const after = device->read({Id{"rbw"}, Id{"attenuation"}}, progress);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  ASSERT_NE(find(*after, "rbw"), nullptr);
  ASSERT_NE(find(*after, "attenuation"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "rbw")), 10e3) << "the next open reset the RBW";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "attenuation")), 15.0) << "the next open reset the attenuation";

  for (std::string const &sent : recording_tx(recording)) {
    for (std::string_view const forbidden : open_state_changes) {
      EXPECT_FALSE(sent.starts_with(forbidden)) << "the open sent a state-changing command: " << sent;
    }
  }
}

// fsh.md §5 (P5p1): the level unit writes and reads back, the schema and the frames follow it, and the instrument
// converts the reference level (M10, M11); the unit found at the start goes back.
TEST_F(FshHardware, AFshWritesAndReadsBackTheLevelUnit) {
  open();
  write_ok(standard_write(), "standard");
  auto const found = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  ASSERT_NE(find(*found, "unit.power"), nullptr);
  std::string const unit0 = std::get<std::string>(*find(*found, "unit.power"));
  std::println("[M10] the unit found at the start: {}", unit0);
  restore_lines = {"UNIT:POW " + unit0};

  struct UnitCase {
    char const *scpi;
    char const *symbol;
  };
  std::vector<UnitCase> const cases{{"DBM", "dBm"}, {"DBUV", "dBµV"}, {"DBMV", "dBmV"}, {"V", "V"}, {"W", "W"}};
  // The median of a frame back to dBm at 50 Ω (fsh.md §3): 0 dBm is 223.6 mV, so dBµV = dBm + 106.99, dBmV = dBm + 46.99.
  auto const to_dbm = [](std::string_view scpi, double median) {
    if (scpi == "DBUV") {
      return median - 106.99;
    }
    if (scpi == "DBMV") {
      return median - 46.99;
    }
    if (scpi == "V") {
      return (20.0 * std::log10(median)) + 13.01;
    }
    return (10.0 * std::log10(median)) + 30.0; // W
  };
  double dbm_median = 0;
  for (UnitCase const &unit_case : cases) {
    bool const changes = std::string_view{unit_case.scpi} != unit0;
    auto const report = write({{Id{"unit.power"}, Value{std::string{unit_case.scpi}}}}, unit_case.scpi);
    ASSERT_EQ(report.results.size(), 1U);
    EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
    EXPECT_EQ(show(report.results[0].value), unit_case.scpi);
    EXPECT_EQ(report.schema_changed, changes) << "a unit write to another unit is a schema change";
    if (changes) {
      EXPECT_NE(find(report.changed, "unit.power"), nullptr);
      ASSERT_NE(find(report.changed, "ref_level"), nullptr) << "the instrument converts the reference level (M11)";
      std::println("[M11] {}: ref_level reads back {}", unit_case.scpi, show(*find(report.changed, "ref_level")));
    }
    for (Parameter const &parameter : device->schema().parameters) {
      if (parameter.tag == "spectrum.ref_level") {
        EXPECT_EQ(parameter.unit, unit_case.symbol) << "the schema's ref_level unit follows the selection";
      }
    }
    auto const frames = measure(1, 15s);
    ASSERT_EQ(frames.size(), 1U);
    EXPECT_EQ(frames[0]->channels[0].unit, unit_case.symbol);
    EXPECT_EQ(show(*find(frames[0]->provenance, "unit.power")), unit_case.scpi);
    auto levels = std::get<std::vector<float>>(frames[0]->channels[0].data);
    ASSERT_EQ(levels.size(), 631U);
    std::ranges::sort(levels);
    auto const median = static_cast<double>(levels[315]);
    std::println("[M11] {}: trace median {}", unit_case.scpi, std::to_string(median));
    if (std::string_view{unit_case.scpi} == "DBM") {
      dbm_median = median;
    } else {
      EXPECT_NEAR(to_dbm(unit_case.scpi, median), dbm_median, 3.0) << "the noise floor in " << unit_case.symbol << " is implausible";
    }
  }

  // The unit found at the start goes back and reads back (bench rules: leave the instrument as found).
  write_ok({{Id{"unit.power"}, Value{unit0}}}, "restore the unit");
  auto const back = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_EQ(show(*find(*back, "unit.power")), unit0);
}

// fsh.md §5 (P5p2): the transducer selection, state and unit; the field-strength factor moves the axis and
// the frame unit (M13, M14); the test restores the selection, the state and the unit it found.
TEST_F(FshHardware, AFshSelectsAndSwitchesATransducerFactor) {
  open();
  // The found transducer values, through the targeted read of §2c (the state queries, no new catalog).
  auto const found = device->read({Id{"correction.transducer[1].state"}, Id{"correction.transducer[1].select"},
                                    Id{"correction.transducer[1].unit"}, Id{"correction.transducer[2].state"},
                                    Id{"correction.transducer[2].select"}, Id{"correction.transducer[2].unit"}},
                                   progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  auto const text_of = [](Values const &values, char const *id) -> std::string {
    auto const *value = find(values, id);
    return value != nullptr && std::holds_alternative<std::string>(*value) ? std::get<std::string>(*value) : std::string{};
  };
  std::string const sel1_0 = text_of(found.value(), "correction.transducer[1].select");
  std::string const unit1_0 = text_of(found.value(), "correction.transducer[1].unit");
  std::string const sel2_0 = text_of(found.value(), "correction.transducer[2].select");
  std::string const unit2_0 = text_of(found.value(), "correction.transducer[2].unit");
  std::println("[M13] found: [1] {} state {} unit {}; [2] {} state {} unit {}", sel1_0,
               show(*find(found.value(), "correction.transducer[1].state")), unit1_0, sel2_0,
               show(*find(found.value(), "correction.transducer[2].state")), unit2_0);
  write_ok(standard_write(), "standard");
  auto const level = device->read({Id{"ref_level"}, Id{"unit.power"}}, progress);
  ASSERT_TRUE(level.has_value()) << level.error().message;
  double const rlev0 = std::get<double>(*find(level.value(), "ref_level"));
  std::string const unit0 = std::get<std::string>(*find(level.value(), "unit.power"));

  // The primary factor: HE200A-500-3000.pritrd when the catalog holds it, else the first DBVM one.
  auto const choices_of = [&](char const *id) {
    for (Parameter const &parameter : device->schema().parameters) {
      if (parameter.id == id) {
        return parameter.choices;
      }
    }
    return std::vector<Choice>{};
  };
  auto const primaries = choices_of("correction.transducer[1].select");
  std::string chosen;
  for (Choice const &choice : primaries) {
    if (choice.id == "HE200A-500-3000.pritrd") {
      chosen = choice.id;
      break;
    }
  }
  if (chosen.empty()) {
    for (Choice const &choice : primaries) { // the catalog carries no unit: select the candidates and read .unit (M14)
      auto const probe = write({{Id{"correction.transducer[1].select"}, Value{choice.id}}}, ("probe " + choice.id).c_str());
      if (probe.results.at(0).outcome == Outcome::rejected) {
        continue;
      }
      auto const unit = device->read({Id{"correction.transducer[1].unit"}}, progress);
      ASSERT_TRUE(unit.has_value()) << unit.error().message;
      if (text_of(unit.value(), "correction.transducer[1].unit") == "DBVM") {
        chosen = choice.id;
        break;
      }
    }
  }
  ASSERT_FALSE(chosen.empty()) << "no DBVM primary factor in the catalog";
  std::println("[M14] the chosen primary: {}", chosen);

  // The selection write: applied, the written file name read back, no schema change (the axis stands).
  auto const sel_report = write({{Id{"correction.transducer[1].select"}, Value{chosen}}}, "select");
  ASSERT_EQ(sel_report.results.size(), 1U);
  EXPECT_EQ(sel_report.results[0].outcome, Outcome::applied) << sel_report.results[0].message;
  EXPECT_EQ(show(sel_report.results[0].value), chosen);
  EXPECT_FALSE(sel_report.schema_changed);

  // The combined write, the reverse of the §2c order: SEL before ON before UNIT:POW, and DUVM accepted
  // only because the factor is on first (M14).
  auto const combo = write({{Id{"unit.power"}, Value{std::string{"DUVM"}}},
                            {Id{"correction.transducer[1].state"}, Value{true}},
                            {Id{"correction.transducer[1].select"}, Value{chosen}}},
                           "combined");
  ASSERT_EQ(combo.results.size(), 3U);
  for (auto const &result : combo.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_TRUE(combo.schema_changed) << "the factor moved the axis to DUVM";
  ASSERT_NE(find(combo.changed, "unit.power"), nullptr);
  ASSERT_NE(find(combo.changed, "ref_level"), nullptr) << "the factor shifted the reference level (M14)";
  std::println("[M14] ref_level after the factor: {}", show(*find(combo.changed, "ref_level")));
  auto const unit_after = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(unit_after.has_value()) << unit_after.error().message;
  EXPECT_EQ(show(*find(unit_after.value(), "unit.power")), "DUVM");
  auto const frames = measure(1, 20s);
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0]->channels[0].unit, "dBµV/m") << "the frame comes in the transducer's unit (M14)";
  for (char const *id : {"correction.transducer[1].state", "correction.transducer[1].select", "correction.transducer[1].unit",
                         "correction.transducer[2].state", "correction.transducer[2].select", "correction.transducer[2].unit"}) {
    EXPECT_NE(find(frames[0]->provenance, id), nullptr) << "provenance lacks " << id;
  }

  // Switching the factor off restores the axis and the five choices.
  write_ok({{Id{"correction.transducer[1].state"}, Value{false}}}, "state off");
  auto const unit_back = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(unit_back.has_value()) << unit_back.error().message;
  EXPECT_EQ(show(*find(unit_back.value(), "unit.power")), unit0);

  // The secondary FSH-Z38: select, on, off; the axis stays.
  auto const secondaries = choices_of("correction.transducer[2].select");
  std::string secondary;
  for (Choice const &choice : secondaries) {
    if (choice.id == "FSH-Z38.sectrd") {
      secondary = choice.id;
      break;
    }
  }
  if (secondary.empty() && !secondaries.empty()) {
    secondary = secondaries.front().id;
  }
  ASSERT_FALSE(secondary.empty()) << "no secondary factor in the catalog";
  write_ok({{Id{"correction.transducer[2].select"}, Value{secondary}}}, "secondary select");
  write_ok({{Id{"correction.transducer[2].state"}, Value{true}}}, "secondary on");
  auto const unit_mid = device->read({Id{"unit.power"}}, progress);
  ASSERT_TRUE(unit_mid.has_value()) << unit_mid.error().message;
  EXPECT_EQ(show(*find(unit_mid.value(), "unit.power")), unit0) << "a dB secondary leaves the axis";
  write_ok({{Id{"correction.transducer[2].state"}, Value{false}}}, "secondary off");

  // Restore what the session found (bench rules): the selections — re-selected when they are catalog ids,
  // left selected-but-off and said aloud when they are none — the states, the unit and the reference level.
  auto const in_choices = [](std::vector<Choice> const &choices, std::string_view id) {
    return std::ranges::any_of(choices, [&](Choice const &choice) { return choice.id == id; });
  };
  if (!sel1_0.empty() && in_choices(primaries, sel1_0)) {
    write_ok({{Id{"correction.transducer[1].select"}, Value{sel1_0}}, {Id{"correction.transducer[1].state"}, Value{false}}},
             "restore the primary selection");
  } else {
    std::println("[M13] the primary selection found ({}) is not a catalog id; the factor {} stays selected and off — there is no deselect",
                 sel1_0.empty() ? "nothing" : sel1_0.c_str(), chosen);
    write_ok({{Id{"correction.transducer[1].state"}, Value{false}}}, "the chosen factor off");
  }
  if (!sel2_0.empty() && in_choices(secondaries, sel2_0)) {
    write_ok({{Id{"correction.transducer[2].select"}, Value{sel2_0}}, {Id{"correction.transducer[2].state"}, Value{false}}},
             "restore the secondary selection");
  } else {
    std::println("[M13] the secondary selection found ({}) is not a catalog id; {} stays selected and off",
                 sel2_0.empty() ? "nothing" : sel2_0.c_str(), secondary);
    write_ok({{Id{"correction.transducer[2].state"}, Value{false}}}, "the secondary off");
  }
  write_ok({{Id{"unit.power"}, Value{unit0}}, {Id{"ref_level"}, Value{rlev0}}}, "restore the unit and the level");
  auto const restored = device->read({Id{"correction.transducer[1].state"}, Id{"correction.transducer[1].select"},
                                       Id{"correction.transducer[2].state"}, Id{"correction.transducer[2].select"},
                                       Id{"unit.power"}, Id{"ref_level"}},
                                      progress);
  ASSERT_TRUE(restored.has_value()) << restored.error().message;
  std::println("[M13] restored: [1] {} {}; [2] {} {}; unit {}; ref_level {}",
               show(*find(restored.value(), "correction.transducer[1].select")),
               show(*find(restored.value(), "correction.transducer[1].state")),
               show(*find(restored.value(), "correction.transducer[2].select")),
               show(*find(restored.value(), "correction.transducer[2].state")), show(*find(restored.value(), "unit.power")),
               show(*find(restored.value(), "ref_level")));
}

// fsh.md §5: an edge entry that would leave the span negative collapses the window onto the written edge, 10 Hz the
// smallest span the FSH accepts (§2c); the window goes back to what the session found.
TEST_F(FshHardware, AFshCoercesAWindowWithStartAboveStop) {
  open();
  auto const before = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  double const start0 = std::get<double>(*find(*before, "sweep.start"));
  double const stop0 = std::get<double>(*find(*before, "sweep.stop"));
  restore_lines = {"FREQ:STAR " + scpi_number(start0), "FREQ:STOP " + scpi_number(stop0)};

  auto const above = write({{Id{"sweep.start"}, Value{stop0 + 10e6}}}, "start above stop");
  ASSERT_EQ(above.results.size(), 1U);
  EXPECT_EQ(above.results[0].outcome, Outcome::coerced) << above.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(above.results[0].value), stop0 + 10e6);
  auto const collapsed = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(collapsed.has_value()) << collapsed.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*collapsed, "sweep.start")), stop0 + 10e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*collapsed, "sweep.stop")), stop0 + 10e6 + 10);

  auto const below = write({{Id{"sweep.stop"}, Value{start0}}}, "stop below start");
  ASSERT_EQ(below.results.size(), 1U);
  EXPECT_EQ(below.results[0].outcome, Outcome::coerced) << below.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(below.results[0].value), start0);
  auto const low = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(low.has_value()) << low.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*low, "sweep.start")), start0 - 10);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*low, "sweep.stop")), start0);

  write_ok({{Id{"sweep.start"}, Value{start0}}, {Id{"sweep.stop"}, Value{stop0}}}, "restore the window");
  auto const back = device->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*back, "sweep.start")), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*back, "sweep.stop")), stop0);
}

// fsh.md §5: the continuous status poll reads the flags, the two display values and the unit in one round trip; a
// front-panel change reaches the plot through changed, the sequence raised by one (ref_level and unit.power are
// shapes_data, §2d step 1), and a unit change is a schema change. The test writes DBUV from the DBM it writes first.
TEST_F(FshHardware, AFshContinuousStatusPollSeesADisplayChange) {
  open(300ms);
  // P5h2 rule 1: the test reads the display values as found, then writes the unit its conversion assertions need;
  // the teardown puts the found unit and values back.
  auto const found = device->read({Id{"ref_level"}, Id{"display.range"}, Id{"unit.power"}}, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  double const ref0 = std::get<double>(*find(*found, "ref_level"));
  double const range0 = std::get<double>(*find(*found, "display.range"));
  std::string const unit0 = std::get<std::string>(*find(*found, "unit.power"));
  write_ok({{Id{"unit.power"}, Value{std::string{"DBM"}}}}, "unit DBM");
  std::println("[M] display values at the start: ref_level {}, display.range {}, unit {}", show(*find(*found, "ref_level")),
               show(*find(*found, "display.range")), unit0);
  // TearDown writes these back, also when one of the test's asserts fails before the changes end.
  restore_lines = {"UNIT:POW " + unit0, "DISP:TRAC:Y:RLEV " + scpi_number(ref0), "DISP:TRAC:Y " + scpi_number(range0)};

  // The first watch: the poll reads the values the session found and reports nothing.
  std::this_thread::sleep_for(400ms);
  BenchSink first;
  first.idle_after_frames(1);
  first.stop_in(20s);
  auto const first_done = device->acquire(first);
  ASSERT_TRUE(first_done.has_value()) << (first_done.has_value() ? "" : first_done.error().message);
  ASSERT_EQ(first.frames().size(), 1U);
  EXPECT_TRUE(first.changed().empty()) << "the first poll reports the values as found";
  auto const sequence = first.frames()[0]->settings_sequence;

  // A second connection changes the display values and the unit (M5: the FSH accepts it while one connection is open).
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
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0], "ref_level")), 66.99) << "−40 dBm converts to 66.99 dBµV (M11)";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0], "display.range")), 80.0);
  EXPECT_EQ(show(*find(changed[0], "unit.power")), "DBUV");
  ASSERT_EQ(middle.frames().size(), 1U);
  EXPECT_EQ(middle.frames()[0]->settings_sequence, sequence + 1) << "ref_level is shapes_data: the sequence rises first";

  // The next poll, unchanged, reports nothing.
  std::this_thread::sleep_for(400ms);
  BenchSink third;
  third.idle_after_frames(1);
  third.stop_in(20s);
  auto const third_done = device->acquire(third);
  ASSERT_TRUE(third_done.has_value()) << (third_done.has_value() ? "" : third_done.error().message);
  EXPECT_TRUE(third.changed().empty()) << "the next poll reports nothing";
  ASSERT_EQ(third.frames().size(), 1U);
}

// The P5p3 hardware test (fsh.md §5): the receiver state read at the open, the switch to the opposite of the
// found state and back with its read-back, and what the bench's receiver gives (M15). The found state goes back
// in the body and in the fixture's restore_lines, also when an assert fails.
TEST_F(FshHardware, AFshSwitchesTheGpsReceiverAndReadsBackItsState) {
  open(1h);
  auto const gps_ids = std::array<Id, 7>{Id{"gps.receiver"}, Id{"gps.correction"}, Id{"position.fix"}, Id{"position.latitude"},
                                         Id{"position.longitude"}, Id{"position.altitude"}, Id{"position.satellites"}};
  std::vector<Id> const wanted{gps_ids.begin(), gps_ids.end()};
  auto const found = device->read(wanted, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  auto const receiver = std::get<bool>(*find(*found, "gps.receiver"));
  restore_lines = {std::string{receiver ? "SYST:POS:GPS ON" : "SYST:POS:GPS OFF"}};
  std::println("[M] gps as found: receiver {}, correction {}, fix {}, latitude {}", show(*find(*found, "gps.receiver")),
               show(*find(*found, "gps.correction")), show(*find(*found, "position.fix")),
               show(*find(*found, "position.latitude")));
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
  // What the bench's receiver gives (M15): with no GPS receiver connected the fix is none and the coordinates and
  // the satellites carry no value; with a fix all three coordinates and the satellite count carry a value. The
  // report must be consistent either way, and what it holds is logged, not failed on.
  auto const fix = std::get<std::string>(*find(*read_back, "position.fix"));
  bool const has_coordinates = find(*read_back, "position.latitude")->index() != 0U;
  if (fix == "none") {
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
  std::println("[M] gps after the switch: fix {}, latitude {}, satellites {}", fix,
               show(*find(*read_back, "position.latitude")), show(*find(*read_back, "position.satellites")));
}

// fsh.md §5 (P5p4): the four settings — trigger source, slope, impedance and reference source — written in one
// combined write in the reverse of the §2c order, all applied with their read-backs, and the found values back. The
// bench's reference state is logged as M18.
TEST_F(FshHardware, AFshWritesAndReadsBackTheTriggerAndTheImpedanceAndTheReference) {
  open(1h);
  std::vector<Id> const wanted{Id{"trigger.source"}, Id{"trigger.slope"}, Id{"input_impedance"},
                               Id{"clock.source"}};
  auto const found = device->read(wanted, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  std::string const source0 = std::get<std::string>(*find(*found, "trigger.source"));
  std::string const slope0 = std::get<std::string>(*find(*found, "trigger.slope"));
  double const impedance0 = std::get<double>(*find(*found, "input_impedance"));
  std::string const reference0 = std::get<std::string>(*find(*found, "clock.source"));
  std::println("[M18] the four as found: source {} slope {} impedance {} reference {}", source0, slope0,
               show(*find(*found, "input_impedance")), reference0);
  // TearDown writes these back, also when one of the test's asserts fails before the restore ends.
  restore_lines = {"TRIG:SOUR " + scpi_name(source0), "TRIG:SLOP " + scpi_name(slope0),
                   "INP:IMP " + scpi_number(impedance0), "ROSC:SOUR " + scpi_name(reference0)};

  auto const other_source = source0 == "free_run" ? std::string{"external"} : std::string{"free_run"};
  auto const other_slope = slope0 == "rising" ? std::string{"falling"} : std::string{"rising"};
  auto const other_impedance = impedance0 == 50 ? 75.0 : 50.0;
  auto const other_reference = reference0 == "internal" ? std::string{"external"} : std::string{"internal"};
  auto const report = write({{Id{"clock.source"}, Value{other_reference}},
                             {Id{"trigger.slope"}, Value{other_slope}},
                             {Id{"trigger.source"}, Value{other_source}},
                             {Id{"input_impedance"}, Value{other_impedance}}},
                            "the four in the reverse of the §2c order");
  ASSERT_EQ(report.results.size(), 4U);
  for (auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_EQ(show(report.results[0].value), other_reference);
  EXPECT_EQ(show(report.results[1].value), other_slope);
  EXPECT_EQ(show(report.results[2].value), other_source);
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[3].value), other_impedance);
  for (char const *id : {"trigger.source", "trigger.slope", "input_impedance", "clock.source"}) {
    EXPECT_NE(find(report.changed, id), nullptr) << "changed holds " << id;
  }
  std::println("[M] sequence after the combined write: {}", report.settings_sequence);

  auto const back = write({{Id{"trigger.source"}, Value{source0}}, {Id{"trigger.slope"}, Value{slope0}},
                           {Id{"input_impedance"}, Value{impedance0}}, {Id{"clock.source"}, Value{reference0}}},
                          "the four found back");
  ASSERT_EQ(back.results.size(), 4U);
  for (auto const &result : back.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const read_back = device->read(wanted, progress);
  ASSERT_TRUE(read_back.has_value()) << read_back.error().message;
  EXPECT_EQ(show(*find(*read_back, "trigger.source")), source0);
  EXPECT_EQ(show(*find(*read_back, "trigger.slope")), slope0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*read_back, "input_impedance")), impedance0);
  EXPECT_EQ(show(*find(*read_back, "clock.source")), reference0);
}

// fsh.md §5 (P5p4): the 75 Ω setting corrects the levels (M17): the two frames' medians differ by more than 1 dB and
// the second frame's provenance carries the impedance. The impedance found at the start goes back.
TEST_F(FshHardware, AFshWritesTheImpedanceAndTheLevelsFollow) {
  open();
  write_ok(standard_write(), "standard");
  auto const found = device->read({Id{"input_impedance"}}, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  double const impedance0 = std::get<double>(*find(*found, "input_impedance"));
  restore_lines = {"INP:IMP " + scpi_number(impedance0)};
  std::println("[M17] impedance as found: {}", show(*find(*found, "input_impedance")));
  // P5h2 rule 1: the test writes the impedance its level assertions need.
  write_ok({{Id{"input_impedance"}, Value{50.0}}}, "impedance 50");
  auto const frames50 = measure(1, 15s);
  ASSERT_EQ(frames50.size(), 1U);
  double const median50 = trace_median(*frames50[0]);
  std::println("[M17] median at 50 ohm: {:.2f} dBm", median50);
  auto const report = write({{Id{"input_impedance"}, Value{75.0}}}, "impedance 75");
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[0].value), 75.0);
  auto const frames75 = measure(1, 15s);
  ASSERT_EQ(frames75.size(), 1U);
  double const median75 = trace_median(*frames75[0]);
  std::println("[M17] median at 75 ohm: {:.2f} dBm (shift {:+.2f} dB)", median75, median75 - median50);
  EXPECT_GT(std::abs(median75 - median50), 1.0) << "the 75 ohm setting corrects the levels (fsh.md §3)";
  auto const &provenance = frames75[0]->provenance;
  ASSERT_NE(find(provenance, "input_impedance"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(provenance, "input_impedance")), 75.0);
  write_ok({{Id{"input_impedance"}, Value{impedance0}}}, "the impedance found back");
  auto const back = device->read({Id{"input_impedance"}}, progress);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*back, "input_impedance")), impedance0);
}

// fsh.md §5 (P5p4): the wait for an external trigger that never comes ends with the user's cancel (M16): the
// continuous watch writes no query while it waits and reports "waiting for trigger"; the single measurement runs
// under the user's source and its only writes while waiting are the *ESR? polls; the next read answers with the
// connection still working. The found four go back in the body and in the fixture's restore_lines, also on failure.
TEST_F(FshHardware, AFshWaitsForAnExternalTriggerAndIsCancelled) {
  open(1h);
  std::vector<Id> const wanted{Id{"trigger.source"}, Id{"trigger.slope"}, Id{"input_impedance"},
                               Id{"clock.source"}};
  auto const found = device->read(wanted, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  std::string const source0 = std::get<std::string>(*find(*found, "trigger.source"));
  std::string const slope0 = std::get<std::string>(*find(*found, "trigger.slope"));
  double const impedance0 = std::get<double>(*find(*found, "input_impedance"));
  std::string const reference0 = std::get<std::string>(*find(*found, "clock.source"));
  restore_lines = {"TRIG:SOUR " + scpi_name(source0), "TRIG:SLOP " + scpi_name(slope0),
                   "INP:IMP " + scpi_number(impedance0), "ROSC:SOUR " + scpi_name(reference0)};
  auto const report = write({{Id{"trigger.source"}, Value{std::string{"external"}}}}, "trigger source external");
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(show(report.results[0].value), "external");

  // The continuous watch: it writes INIT:CONT ON and then no query while the FSH waits for its trigger.
  BenchSink waiting;
  std::atomic<bool> returned{false};
  std::optional<SteadyTime> returned_at;
  std::thread worker{[&] {
    auto const result = device->acquire(waiting);
    returned_at = std::chrono::steady_clock::now();
    returned.store(true);
    EXPECT_FALSE(result.has_value());
    if (!result.has_value()) {
      EXPECT_EQ(result.error().code, Code::cancelled);
    }
  }};
  std::this_thread::sleep_for(2s);
  auto const closed_at = std::chrono::steady_clock::now();
  waiting.request_close();
  worker.join();
  ASSERT_TRUE(returned_at.has_value());
  double const watch_took = std::chrono::duration<double>(*returned_at - closed_at).count();
  std::println("[M16] the watch's cancel returned after {:.3f} s", watch_took);
  EXPECT_LT(watch_took, 0.2);
  EXPECT_TRUE(waiting.frames().empty()) << "the watch delivers no frame while it waits";
  auto const watch_notes = waiting.notes();
  EXPECT_TRUE(std::ranges::find(watch_notes, std::string{"waiting for trigger"}) != watch_notes.end())
      << "the progress says it waits for a trigger";

  // The single measurement: it runs under the user's source and waits for the trigger like the watch does.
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
    if (!result.has_value()) {
      EXPECT_EQ(result.error().code, Code::cancelled);
    }
  }};
  std::this_thread::sleep_for(2s);
  auto const closed_single_at = std::chrono::steady_clock::now();
  poll_wait.request_close();
  worker_single.join();
  ASSERT_TRUE(returned_single_at.has_value());
  double const single_took = std::chrono::duration<double>(*returned_single_at - closed_single_at).count();
  std::println("[M16] the measurement's cancel returned after {:.3f} s", single_took);
  EXPECT_LT(single_took, 0.2);
  EXPECT_TRUE(poll_wait.frames().empty()) << "the measurement delivers no frame while it waits";
  auto const poll_notes = poll_wait.notes();
  EXPECT_TRUE(std::ranges::find(poll_notes, std::string{"waiting for trigger"}) != poll_notes.end())
      << "the progress says it waits for a trigger";

  // The connection works: the next read answers with the four, the source still external.
  auto const during = device->read(wanted, progress);
  ASSERT_TRUE(during.has_value()) << "the read answers while the FSH waits";
  EXPECT_EQ(show(*find(*during, "trigger.source")), "external");

  // The found source back: the write drops the waiting measurement with its ABOR.
  auto const back = write({{Id{"trigger.source"}, Value{source0}}}, "the source found back");
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;
  auto const restored = device->read(wanted, progress);
  ASSERT_TRUE(restored.has_value()) << restored.error().message;
  EXPECT_EQ(show(*find(*restored, "trigger.source")), source0);

  // The recording (M16): no query between the watch's start and its end, and after the measurement's INIT only the
  // *ESR? polls — no trace query anywhere, and the measurement ran under the user's source.
  if (auto const dir = record_dir(); dir.has_value()) {
    auto const sent = recording_tx(*dir / (std::string{::testing::UnitTest::GetInstance()->current_test_info()->name()} +
                                           ".jsonl"));
    auto const watch_start = std::ranges::find(sent, std::string{"INIT:CONT ON\n"});
    ASSERT_NE(watch_start, sent.end());
    auto const watch_end = std::find_if(watch_start + 1, sent.end(),
                                        [](auto const &line) { return line == "INIT:CONT OFF\n"; });
    EXPECT_EQ(watch_start + 1, watch_end) << "the watch wrote no query while it waits";
    auto const init = std::ranges::find(sent, std::string{"*CLS;:INIT;*OPC\n"});
    ASSERT_NE(init, sent.end());
    auto after = init + 1;
    while (after != sent.end() && *after == "*ESR?\n") {
      ++after;
    }
    EXPECT_GE(after - (init + 1), 3) << "the *ESR? polls while the measurement waits";
    ASSERT_NE(after, sent.end());
    EXPECT_TRUE(after->starts_with("FREQ:CENT?")) << "the write after the polls is the read's settings query";
    EXPECT_TRUE(std::ranges::none_of(sent, [](auto const &line) { return line.starts_with("TRAC:DATA?"); }))
        << "no trace query was sent while the FSH waited";
    EXPECT_TRUE(std::ranges::find(sent, std::string{"TRIG:SOUR EXT\n"}) != sent.end())
        << "the measurement ran under the user's source";
  }
}

// fsh.md §5 (Q7k): the five minor settings write and read back (M19–M23); the sequence rises for the two shapes_data
// ones alone; an out-of-range write is rejected with the queue message and keeps its value; the found values go back
// in the body and in the fixture's restore_lines, also on failure.
TEST_F(FshHardware, AFshWritesAndReadsBackTheMinorSettings) {
  open(1h);
  std::vector<Id> const wanted{Id{"freq.offset"}, Id{"sweep.center_step"}, Id{"display.ref_position"},
                               Id{"display.scale"}, Id{"trigger.level"}};
  auto const found = device->read(wanted, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  double const offset0 = std::get<double>(*find(*found, "freq.offset"));
  double const step0 = std::get<double>(*find(*found, "sweep.center_step"));
  double const position0 = std::get<double>(*find(*found, "display.ref_position"));
  std::string const scale0 = std::get<std::string>(*find(*found, "display.scale"));
  double const level0 = std::get<double>(*find(*found, "trigger.level"));
  std::println("[M19–M23] the five as found: offset {} step {} position {} scale {} level {}",
               show(*find(*found, "freq.offset")), show(*find(*found, "sweep.center_step")),
               show(*find(*found, "display.ref_position")), scale0, show(*find(*found, "trigger.level")));
  restore_lines = {"FREQ:OFFS " + scpi_number(offset0),
                   "FREQ:CENT:STEP " + scpi_number(step0),
                   "DISP:TRAC:Y:RPOS " + scpi_number(position0),
                   "DISP:TRAC:Y:SPAC " + std::string{scale0 == "linear" ? "LIN" : "LOG"},
                   "TRIG:LEV:VID " + scpi_number(level0)};

  write_ok(standard_write(), "standard");

  // Each setting alone, to a value that differs from the found one (§2c: every write ends with the settings query).
  auto const offset_report = write({{Id{"freq.offset"}, Value{1000.0}}}, "freq.offset 1000");
  ASSERT_EQ(offset_report.results.size(), 1U);
  EXPECT_EQ(offset_report.results[0].outcome, Outcome::applied) << offset_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(offset_report.results[0].value), 1000.0);
  EXPECT_NE(find(offset_report.changed, "freq.offset"), nullptr);
  // M20: the window replies carry the offset while it is set — the plugin's window values follow the read-back center.
  auto const window = device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"sweep.center"}}, progress);
  ASSERT_TRUE(window.has_value()) << window.error().message;
  std::println("[M20] the window while the offset is set: start {} stop {} center {}", show(*find(*window, "sweep.start")),
               show(*find(*window, "sweep.stop")), show(*find(*window, "sweep.center")));
  std::uint64_t const offset_sequence = offset_report.settings_sequence;

  auto const step_report = write({{Id{"sweep.center_step"}, Value{250000.0}}}, "sweep.center_step 250000");
  ASSERT_EQ(step_report.results.size(), 1U);
  EXPECT_EQ(step_report.results[0].outcome, Outcome::applied) << step_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(step_report.results[0].value), 250000.0);
  EXPECT_NE(find(step_report.changed, "sweep.center_step"), nullptr);
  EXPECT_EQ(step_report.settings_sequence, offset_sequence) << "the center step shapes no data";

  auto const position_report = write({{Id{"display.ref_position"}, Value{5.0}}}, "display.ref_position 5");
  ASSERT_EQ(position_report.results.size(), 1U);
  EXPECT_EQ(position_report.results[0].outcome, Outcome::applied) << position_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(position_report.results[0].value), 5.0); // the device rounds to whole numbers (M21)
  EXPECT_NE(find(position_report.changed, "display.ref_position"), nullptr);
  EXPECT_EQ(position_report.settings_sequence, offset_sequence);

  auto const scale_report = write({{Id{"display.scale"}, Value{std::string{"linear"}}}}, "display.scale linear");
  ASSERT_EQ(scale_report.results.size(), 1U);
  EXPECT_EQ(scale_report.results[0].outcome, Outcome::applied) << scale_report.results[0].message;
  EXPECT_EQ(show(scale_report.results[0].value), "linear");
  EXPECT_NE(find(scale_report.changed, "display.scale"), nullptr);
  EXPECT_EQ(scale_report.settings_sequence, offset_sequence);

  auto const level_report = write({{Id{"trigger.level"}, Value{30.0}}}, "trigger.level 30");
  ASSERT_EQ(level_report.results.size(), 1U);
  EXPECT_EQ(level_report.results[0].outcome, Outcome::applied) << level_report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(level_report.results[0].value), 30.0);
  EXPECT_NE(find(level_report.changed, "trigger.level"), nullptr);
  EXPECT_EQ(level_report.settings_sequence, offset_sequence + 1) << "the trigger level is shapes_data";

  // One combined write in the reverse of the §2c order applies all five.
  auto const combined = write({{Id{"trigger.level"}, Value{40.0}},
                               {Id{"display.ref_position"}, Value{6.0}},
                               {Id{"display.scale"}, Value{std::string{"log"}}},
                               {Id{"sweep.center_step"}, Value{500000.0}},
                               {Id{"freq.offset"}, Value{2000.0}}},
                              "the five in the reverse of the §2c order");
  ASSERT_EQ(combined.results.size(), 5U);
  for (auto const &result : combined.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  EXPECT_EQ(combined.settings_sequence, level_report.settings_sequence + 1);
  EXPECT_DOUBLE_EQ(std::get<double>(combined.results[0].value), 40.0);
  EXPECT_DOUBLE_EQ(std::get<double>(combined.results[1].value), 6.0);
  EXPECT_EQ(show(combined.results[2].value), "log");
  EXPECT_DOUBLE_EQ(std::get<double>(combined.results[3].value), 500000.0);
  EXPECT_DOUBLE_EQ(std::get<double>(combined.results[4].value), 2000.0);
  for (char const *id : {"trigger.level", "display.ref_position", "display.scale", "sweep.center_step", "freq.offset"}) {
    EXPECT_NE(find(combined.changed, id), nullptr) << "changed holds " << id;
  }

  // The out-of-range writes are rejected with the queue messages and keep their values (§2c).
  auto const too_far = write({{Id{"freq.offset"}, Value{200e9}}}, "freq.offset 200 GHz");
  ASSERT_EQ(too_far.results.size(), 1U);
  EXPECT_EQ(too_far.results[0].outcome, Outcome::rejected);
  std::println("[M20] freq.offset 200 GHz: {}", too_far.results[0].message);
  auto const level_high = write({{Id{"trigger.level"}, Value{150.0}}}, "trigger.level 150");
  ASSERT_EQ(level_high.results.size(), 1U);
  EXPECT_EQ(level_high.results[0].outcome, Outcome::rejected);
  std::println("[M19] trigger.level 150: {}", level_high.results[0].message);
  auto const step_low = write({{Id{"sweep.center_step"}, Value{0.5}}}, "sweep.center_step 0.5");
  ASSERT_EQ(step_low.results.size(), 1U);
  EXPECT_EQ(step_low.results[0].outcome, Outcome::rejected);
  std::println("[M23] sweep.center_step 0.5: {}", step_low.results[0].message);
  auto const position_high = write({{Id{"display.ref_position"}, Value{11.0}}}, "display.ref_position 11");
  ASSERT_EQ(position_high.results.size(), 1U);
  EXPECT_EQ(position_high.results[0].outcome, Outcome::rejected);
  std::println("[M21] display.ref_position 11: {}", position_high.results[0].message);
  auto const kept = device->read(wanted, progress);
  ASSERT_TRUE(kept.has_value()) << kept.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*kept, "freq.offset")), 2000.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*kept, "sweep.center_step")), 500000.0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*kept, "display.ref_position")), 6.0);
  EXPECT_EQ(show(*find(*kept, "display.scale")), "log");
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*kept, "trigger.level")), 40.0);

  // The found values go back and read back.
  auto const back = write({{Id{"freq.offset"}, Value{offset0}},
                           {Id{"sweep.center_step"}, Value{step0}},
                           {Id{"display.ref_position"}, Value{position0}},
                           {Id{"display.scale"}, Value{scale0}},
                           {Id{"trigger.level"}, Value{level0}}},
                          "the five found back");
  ASSERT_EQ(back.results.size(), 5U);
  for (auto const &result : back.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  auto const read_back = device->read(wanted, progress);
  ASSERT_TRUE(read_back.has_value()) << read_back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*read_back, "freq.offset")), offset0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*read_back, "sweep.center_step")), step0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*read_back, "display.ref_position")), position0);
  EXPECT_EQ(show(*find(*read_back, "display.scale")), scale0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*read_back, "trigger.level")), level0);
}

// fsh.md §5 (Q7k): the three device marker results read through their actions (M24–M27): each runs one synchronised
// sweep under marker 1 and puts the device back as it was — the raw connection reads the save line back as it was
// found before it. Over the floor the results carry no value; logged. Under zero span the action is refused with
// invalid_argument naming the frequency window, and the span goes back in the body (the recording holds the writes).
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
  std::println("[M24] the save line as found: {}", save0);
  std::vector<std::string> parts;
  for (std::size_t start = 0;;) {
    auto const end = save0.find(';', start);
    parts.push_back(save0.substr(start, end == std::string::npos ? end : end - start));
    if (end == std::string::npos) {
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
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(*counter, "frequency")) ||
              std::holds_alternative<double>(*find(*counter, "frequency")));
  std::println("[M25] the counter's answer: {}", show(*find(*counter, "frequency")));
  EXPECT_EQ(ask_raw(save_query), save0) << "the save line is as found after the counter (M24)";

  auto const noise = device->run("noise_marker", {{Id{"frequency"}, Value{frequency}}}, progress);
  ASSERT_TRUE(noise.has_value()) << noise.error().message;
  ASSERT_NE(find(*noise, "noise"), nullptr);
  EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(*noise, "noise")) ||
              std::holds_alternative<double>(*find(*noise, "noise")));
  std::println("[M26] the noise marker's answer (the level unit per Hz): {}", show(*find(*noise, "noise")));
  EXPECT_EQ(ask_raw(save_query), save0) << "the save line is as found after the noise marker (M24)";

  auto const ndb = device->run("ndb_down", {{Id{"frequency"}, Value{frequency}}, {Id{"db"}, Value{6.0}}}, progress);
  ASSERT_TRUE(ndb.has_value()) << ndb.error().message;
  for (char const *id : {"left_frequency", "right_frequency", "bandwidth"}) {
    ASSERT_NE(find(*ndb, id), nullptr) << id;
    EXPECT_TRUE(std::holds_alternative<std::monostate>(*find(*ndb, id)) ||
                std::holds_alternative<double>(*find(*ndb, id)));
    std::println("[M27] {} {}", id, show(*find(*ndb, id)));
  }
  EXPECT_EQ(ask_raw(save_query), save0) << "the save line is as found after N dB down (M24)";

  // The marker actions need a frequency window: under zero span the run is refused and sends nothing (§2c).
  write_ok({{Id{"sweep.span"}, Value{0.0}}}, "span 0");
  auto const refused = device->run("noise_marker", {{Id{"frequency"}, Value{frequency}}}, progress);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, Code::invalid_argument);
  EXPECT_NE(refused.error().message.find("the marker actions need a frequency window"), std::string::npos)
      << refused.error().message;
  write_ok({{Id{"sweep.span"}, Value{2e6}}}, "the span back");
}

// fsh.md §5 (P7b): the mode switch both ways — into the network analyzer with one write, a read({}) that holds every
// readable id and no spectrum id, and back to the spectrum schema. The switch is logged within the mode_switch_limit
// (M31); the teardown reopens and writes the analyzer mode (SAN, the generator off).
TEST_F(FshHardware, AFshSwitchesToTheNetworkAnalyzerAndBack) {
  open();
  auto const start = std::chrono::steady_clock::now();
  auto const into = write({{Id{"mode"}, Value{std::string{"network_analyzer"}}}}, "mode network_analyzer");
  double const into_took = seconds_since(start);
  std::println("[M31] the switch to NAN took {:.1f} s", into_took);
  ASSERT_EQ(into.results.size(), 1U);
  EXPECT_EQ(into.results[0].outcome, Outcome::applied) << into.results[0].message;
  EXPECT_TRUE(into.schema_changed) << "the schema is mode-dependent (§2c)";
  EXPECT_LT(into_took, 18.0) << "the switch took longer than the mode_switch_limit (M31: 3.7-6.0 s)";

  auto const values = device->read({}, progress);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_EQ(show(*find(*values, "mode")), "network_analyzer");
  for (Parameter const &parameter : device->schema().parameters) {
    if (parameter.access != Access::write) {
      EXPECT_NE(find(*values, parameter.id), nullptr) << "no value of " << parameter.id;
    }
  }
  for (char const *id : {"rbw", "ref_level", "unit.power", "detector", "trigger.source", "sweep.center", "sweep.span",
                         "freq.offset", "correction.transducer[1].select", "gps.receiver", "position.fix"}) {
    EXPECT_EQ(find(*values, id), nullptr) << "the NAN schema carries no " << id;
  }

  auto const back_start = std::chrono::steady_clock::now();
  auto const back = write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, "mode analyzer");
  std::println("[M31] the switch back to SAN took {:.1f} s", seconds_since(back_start));
  ASSERT_EQ(back.results.size(), 1U);
  EXPECT_EQ(back.results[0].outcome, Outcome::applied) << back.results[0].message;
  EXPECT_TRUE(back.schema_changed);
  auto const read_back = device->read({Id{"mode"}}, progress);
  ASSERT_TRUE(read_back.has_value()) << read_back.error().message;
  EXPECT_EQ(show((*read_back)[0].second), "analyzer");
}

// fsh.md §5 (P7b): the standard NAN write with every entry applied or coerced with the read-back, the 50 kHz start
// rejected with the queue message (M36), -23.5 dBm coerced to -24 (M33) and the reflection selection a schema change
// with the stream's channels following (M35). The found values go back and read back; the teardown reopens and writes the analyzer mode.
TEST_F(FshHardware, AFshWritesAndReadsBackTheNetworkAnalyzerSettings) {
  open();
  write_ok({{Id{"mode"}, Value{std::string{"network_analyzer"}}}}, "mode network_analyzer");
  auto const found = device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"if_bandwidth"},
                                   Id{"s_parameters.select"}, Id{"generator.level"}},
                                  progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  double const start0 = std::get<double>(*find(*found, "sweep.start"));
  double const stop0 = std::get<double>(*find(*found, "sweep.stop"));
  double const bandwidth0 = std::get<double>(*find(*found, "if_bandwidth"));
  std::string const select0 = std::get<std::string>(*find(*found, "s_parameters.select"));
  double const level0 = std::get<double>(*find(*found, "generator.level"));
  std::println("[M] NAN settings as found: window {} to {} Hz, IF bandwidth {} Hz, select {}, level {} dBm", start0, stop0,
               bandwidth0, select0, level0);
  // TearDown writes these back, also when one of the test's asserts fails before the found values go back.
  restore_lines = {"FREQ:STAR " + scpi_number(start0),
                   "FREQ:STOP " + scpi_number(stop0),
                   "MEAS:FUNC:SEL " + std::string{select0 == "reflection" ? "S22" : "S12"},
                   "SOUR:TG:POW " + scpi_number(level0)};

  auto const report = write(standard_nan_write(), "standard NAN");
  ASSERT_EQ(report.results.size(), 5U);
  for (auto const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  auto const after = device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"if_bandwidth"}, Id{"generator.level"}}, progress);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "sweep.start")), 950e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "sweep.stop")), 1.05e9);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "if_bandwidth")), 10e3);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "generator.level")), -20.0);

  // The 100 kHz floor of §2c: the 50 kHz start is refused with the queue's message (M36).
  auto const refused = write({{Id{"sweep.start"}, Value{50e3}}}, "start 50 kHz");
  ASSERT_EQ(refused.results.size(), 1U);
  EXPECT_EQ(refused.results[0].outcome, Outcome::rejected);
  std::println("[M36] the 50 kHz start: {}", refused.results[0].message);
  EXPECT_NE(refused.results[0].message.find("-222"), std::string::npos) << refused.results[0].message;

  // The level rounds to whole dB (M33): -23.5 is coerced to -24.
  auto const level = write({{Id{"generator.level"}, Value{-23.5}}}, "level -23.5");
  ASSERT_EQ(level.results.size(), 1U);
  EXPECT_EQ(level.results[0].outcome, Outcome::coerced) << level.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(level.results[0].value), -24.0);
  std::println("[M33] -23.5 dBm reads back {}", show(level.results[0].value));

  // The selection: the schema's channels follow (a schema change, M35) and the read-back holds it.
  auto const select = write({{Id{"s_parameters.select"}, Value{std::string{"reflection"}}}}, "select reflection");
  ASSERT_EQ(select.results.size(), 1U);
  EXPECT_NE(select.results[0].outcome, Outcome::rejected) << select.results[0].message;
  EXPECT_TRUE(select.schema_changed);
  EXPECT_EQ(device->schema().streams.front().channels, (std::vector<std::string>{"s22"}));
  EXPECT_EQ(show(select.results[0].value), "reflection");
  std::println("[M35] the selection reads back {}", show(select.results[0].value));

  // The found values go back and read back, then the mode; the teardown reopens and writes the analyzer mode (SAN, the generator off).
  write_ok({{Id{"sweep.start"}, Value{start0}},
            {Id{"sweep.stop"}, Value{stop0}},
            {Id{"if_bandwidth"}, Value{bandwidth0}},
            {Id{"s_parameters.select"}, Value{select0}},
            {Id{"generator.level"}, Value{level0}}},
           "restore the found");
  auto const restored = device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"if_bandwidth"},
                                      Id{"s_parameters.select"}, Id{"generator.level"}},
                                     progress);
  ASSERT_TRUE(restored.has_value()) << restored.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*restored, "sweep.start")), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*restored, "sweep.stop")), stop0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*restored, "if_bandwidth")), bandwidth0);
  EXPECT_EQ(show(*find(*restored, "s_parameters.select")), select0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*restored, "generator.level")), level0);
  write_ok({{Id{"mode"}, Value{std::string{"analyzer"}}}}, "mode analyzer");
}

// fsh.md §5 (P7b): the network analyzer's frames — the single measurement's s12 and s22 frames with the setup writes,
// the *ESR? polls, the flags line, CAL:STAT? and the two trace queries (§2d), and the continuous watch's frame with
// the 13-value poll due at once (M40). The teardown reopens and writes the analyzer mode.
TEST_F(FshHardware, AFshDeliversANetworkAnalyzerFrame) {
  open(300ms);
  write_ok({{Id{"mode"}, Value{std::string{"network_analyzer"}}}}, "mode network_analyzer");
  write_ok(standard_nan_write(), "standard NAN");
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off");
  auto const armed = device->run("single_sweep", {}, progress);
  ASSERT_TRUE(armed.has_value()) << armed.error().message;
  auto const start = std::chrono::steady_clock::now();
  auto const frames = measure(1, 15s);
  std::println("[M34] the single measurement took {:.2f} s", seconds_since(start));
  ASSERT_EQ(frames.size(), 1U);
  auto const &frame = *frames[0];
  EXPECT_EQ(frame.stream, "s_parameters");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, Id{"s12"});
  EXPECT_EQ(frame.channels[0].unit, "");
  auto const &data = std::get<std::vector<std::complex<float>>>(frame.channels[0].data);
  ASSERT_EQ(data.size(), 631U);
  EXPECT_TRUE(std::ranges::all_of(data, [](std::complex<float> value) {
    return std::isfinite(value.real()) && std::isfinite(value.imag());
  }));
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_DOUBLE_EQ(grid.start, 950e6);
  EXPECT_DOUBLE_EQ(grid.stop, 1.05e9);
  EXPECT_EQ(grid.count, 631U);
  for (char const *id : {"sweep.start", "sweep.stop", "if_bandwidth", "s_parameters.select", "generator.level",
                         "calibration.active"}) {
    EXPECT_NE(find(frame.provenance, id), nullptr) << "provenance lacks " << id;
  }
  std::println("[M38] the flags hold uncalibrated {} overload {}", frame.uncalibrated, frame.overload);

  // The reflection selection: the next frame's channel is s22.
  write_ok({{Id{"s_parameters.select"}, Value{std::string{"reflection"}}}}, "select reflection");
  auto const armed_second = device->run("single_sweep", {}, progress);
  ASSERT_TRUE(armed_second.has_value());
  auto const second = measure(1, 15s);
  ASSERT_EQ(second.size(), 1U);
  EXPECT_EQ(second[0]->stream, "s_parameters");
  EXPECT_EQ(second[0]->channels[0].id, Id{"s22"});

  // The continuous watch: the 13-value poll due at once (M40), the frame read while the sweep runs, then idle.
  write_ok({{Id{"continuous"}, Value{true}}}, "continuous on");
  auto const watched = measure(1, 20s);
  ASSERT_EQ(watched.size(), 1U);
  EXPECT_EQ(watched[0]->stream, "s_parameters");
  EXPECT_EQ(watched[0]->channels[0].id, Id{"s22"});
  std::println("[M40] the continuous frame's sequence {}", watched[0]->settings_sequence);
  write_ok({{Id{"mode"}, Value{std::string{"analyzer"}}}}, "mode analyzer");
}

// P7b advanced tier: the tracking generator through the 10 dB attenuator into port 1 — the thru's S12 reads back at
// the attenuator's loss, flat over the window (M37: median -9.92 dB, spread 0.27 dB). The task's "reads its level
// minus ~10 dB in SAN" is not runnable as written: the tracking generator is NAN-only (M28) and the FSH reports the
// factory-corrected ratio, level-independent (M33, M37) — this test asserts the corrected ratio instead. It runs only
// when RFBENCH_RF_SETUP names the setup fsh_input_10db.
TEST_F(FshHardware, AFshMeasuresTheThruOfTheTrackingGenerator) {
  if (!test_support::rf_setup("fsh_input_10db")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=fsh_input_10db is not set (port 2 through the 10 dB attenuator into port 1)";
  }
  open();
  write_ok({{Id{"mode"}, Value{std::string{"network_analyzer"}}}}, "mode network_analyzer");
  auto const found = device->read({Id{"sweep.start"}, Id{"sweep.stop"}, Id{"generator.level"}}, progress);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  double const start0 = std::get<double>(*find(*found, "sweep.start"));
  double const stop0 = std::get<double>(*find(*found, "sweep.stop"));
  double const level0 = std::get<double>(*find(*found, "generator.level"));
  std::println("[M] NAN level and window as found: {} dBm, {} to {} Hz", level0, start0, stop0);
  write_ok({{Id{"sweep.start"}, Value{950e6}},
            {Id{"sweep.stop"}, Value{1.05e9}},
            {Id{"if_bandwidth"}, Value{10e3}},
            {Id{"s_parameters.select"}, Value{std::string{"transmission"}}},
            {Id{"generator.level"}, Value{-20.0}}},
           "the thru's window and level"); // the generator at the bench rule's level (rule 3)
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off");
  auto const armed = device->run("single_sweep", {}, progress);
  ASSERT_TRUE(armed.has_value()) << armed.error().message;
  auto const frames = measure(1, 15s);
  ASSERT_EQ(frames.size(), 1U);
  auto const &frame = *frames[0];
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, Id{"s12"});
  auto const &data = std::get<std::vector<std::complex<float>>>(frame.channels[0].data);
  ASSERT_EQ(data.size(), 631U);
  std::vector<double> magnitudes;
  magnitudes.reserve(data.size());
  for (auto const &value : data) {
    magnitudes.push_back(20.0 * std::log10(std::abs(value)));
  }
  auto sorted = magnitudes;
  std::ranges::sort(sorted);
  std::println("[M37] the thru's S12: median {:.3f} dB, min {:.3f} dB, max {:.3f} dB, spread {:.3f} dB", sorted[315],
               sorted.front(), sorted.back(), sorted.back() - sorted.front());
  EXPECT_NEAR(sorted[315], -10.0, 1.5) << "the thru's median is not at the 10 dB attenuator's loss (M37: -9.92 dB)";
  EXPECT_LT(sorted.back() - sorted.front(), 1.5) << "the thru is not flat over the window (M37: spread 0.27 dB)";
  auto const phase_at = [&](std::size_t index) {
    return std::atan2(data[index].imag(), data[index].real()) * 180.0 / std::numbers::pi;
  };
  std::println("[M37] the phases: {:.1f}°, {:.1f}°, {:.1f}° at the first, middle and last point", phase_at(0), phase_at(315),
               phase_at(630));

  // The level and window found go back, then the mode; the teardown reopens and writes the analyzer mode (SAN, the generator off).
  write_ok({{Id{"sweep.start"}, Value{start0}}, {Id{"sweep.stop"}, Value{stop0}}, {Id{"generator.level"}, Value{level0}}},
           "restore the found level and window");
  write_ok({{Id{"mode"}, Value{std::string{"analyzer"}}}}, "mode analyzer");
}

} // namespace
