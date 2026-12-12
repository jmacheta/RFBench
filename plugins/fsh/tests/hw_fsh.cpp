// The hardware tests of doc/plugins/fsh.md §5 and doc/development/hardware_bench.md: the FSH20 on this bench at RFBENCH_FSH_HOST, with
// recordings for the unit tests. They skip unless RFBENCH_HARDWARE=1 and RFBENCH_FSH_HOST are set, and a test whose FSH does not
// answer *IDN? within 5 s of the fixture's probe skips with a message naming it; with RFBENCH_RECORD_DIR set, each records to
// <dir>/<test>.jsonl. Port 2 is cabled through 10 dB to port 1; no test switches the generator on.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/transport/tcp_socket.hpp"

#include "fsh_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::fsh;
using namespace std::chrono_literals;
using steady_time = std::chrono::steady_clock::time_point;

std::optional<std::string> fsh_host() {
  char const *enabled = std::getenv("RFBENCH_HARDWARE");
  char const *host = std::getenv("RFBENCH_FSH_HOST");
  if (enabled == nullptr || std::string_view{enabled} != "1" || host == nullptr || std::string_view{host}.empty()) {
    return std::nullopt;
  }
  return std::string{host};
}

std::optional<std::filesystem::path> record_dir() {
  char const *value = std::getenv("RFBENCH_RECORD_DIR");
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
      [&](auto const &a) -> bool {
        using T = std::decay_t<decltype(a)>;
        if constexpr (std::is_same_v<T, device::Table>) {
          auto const &b = std::get<device::Table>(right);
          return a.columns == b.columns && a.rows == b.rows;
        } else {
          return a == std::get<T>(right);
        }
      },
      left);
}

std::string show(Value const &value) {
  return std::visit(
      [](auto const &v) -> std::string {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, std::monostate>) {
          return "none";
        } else if constexpr (std::is_same_v<T, bool>) {
          return v ? "true" : "false";
        } else if constexpr (std::is_same_v<T, std::int64_t> || std::is_same_v<T, double>) {
          return std::to_string(v);
        } else if constexpr (std::is_same_v<T, std::string>) {
          return v;
        } else {
          return "(composite)";
        }
      },
      value);
}

std::string_view outcome_name(Outcome outcome) {
  return outcome == Outcome::applied ? "applied" : (outcome == Outcome::coerced ? "coerced" : "rejected");
}

// The Progress and Sink of the bench: it records what the plugin reports and ends acquire by one of its rules (idle after a number of
// frames, pause or idle at a time, close on request, always idle at a limit so that no call can run on).
class BenchSink final : public Sink {
public:
  void report(double fraction, std::string_view) override {
    std::lock_guard lock{mutex_};
    reports_.push_back(fraction);
  }
  void busy_until(steady_time, std::string_view) override {
    std::lock_guard lock{mutex_};
    ++busy_count_;
  }
  void not_busy() override {
    std::lock_guard lock{mutex_};
    ++not_busy_count_;
  }
  [[nodiscard]] StopReason stop_requested() const override {
    if (close_.load()) {
      return StopReason::close;
    }
    std::lock_guard lock{mutex_};
    auto const now = std::chrono::steady_clock::now();
    if (pause_at_ && now >= *pause_at_) {
      return StopReason::pause;
    }
    if ((idle_after_ != 0 && frames_.size() >= idle_after_) || (limit_ && now >= *limit_)) {
      return StopReason::idle;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    std::lock_guard lock{mutex_};
    frames_.push_back(std::make_shared<Frame>(std::move(frame)));
  }
  void changed(Values values, std::uint64_t) override {
    std::lock_guard lock{mutex_};
    changed_.push_back(std::move(values));
  }
  void schema_changed() override {}

  void idle_after_frames(std::size_t count) {
    std::lock_guard lock{mutex_};
    idle_after_ = count;
  }
  void pause_in(std::chrono::milliseconds delay) {
    std::lock_guard lock{mutex_};
    pause_at_ = std::chrono::steady_clock::now() + delay;
  }
  void stop_in(std::chrono::milliseconds limit) {
    std::lock_guard lock{mutex_};
    limit_ = std::chrono::steady_clock::now() + limit;
  }
  void request_close() { close_.store(true); }

  [[nodiscard]] std::vector<std::shared_ptr<Frame const>> frames() const {
    std::lock_guard lock{mutex_};
    return {frames_.begin(), frames_.end()};
  }
  [[nodiscard]] std::vector<double> reports() const {
    std::lock_guard lock{mutex_};
    return reports_;
  }
  [[nodiscard]] std::size_t busy_count() const {
    std::lock_guard lock{mutex_};
    return busy_count_;
  }
  [[nodiscard]] std::size_t not_busy_count() const {
    std::lock_guard lock{mutex_};
    return not_busy_count_;
  }
  [[nodiscard]] std::vector<Values> changed() const {
    std::lock_guard lock{mutex_};
    return changed_;
  }

private:
  mutable std::mutex mutex_;
  std::atomic<bool> close_{false};
  std::size_t idle_after_ = 0;
  std::optional<steady_time> pause_at_;
  std::optional<steady_time> limit_;
  std::vector<std::shared_ptr<Frame>> frames_;
  std::vector<double> reports_;
  std::size_t busy_count_ = 0;
  std::size_t not_busy_count_ = 0;
  std::vector<Values> changed_;
};

class QuietHost final : public Host {
public:
  void log(Level, std::string) override {}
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

double seconds_since(steady_time start) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); }

// A number the way the FSH's SCPI takes it.
std::string scpi_number(double value) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "%g", value);
  return std::string{buffer};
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

// The bench FSH: opened over a recorded TCP socket, and reopened after every test so that it ends in spectrum mode with no output.
class FshHardware : public ::testing::Test {
protected:
  void SetUp() override {
    host_name_ = fsh_host();
    if (!host_name_) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 and RFBENCH_FSH_HOST are required";
    }
    // Level 1 finds the FSH by *IDN? within 5 s (plan P5h); the probe's connection closes with the socket.
    auto socket = transport::TcpSocket::connect(*host_name_, 5555, 3s);
    if (!socket) {
      GTEST_SKIP() << "no R&S FSH at " << *host_name_ << ": " << socket.error().message;
    }
    if (!socket->write("*IDN?\n").has_value() || !socket->read_until("\n", 5s).has_value()) {
      GTEST_SKIP() << "the R&S FSH at " << *host_name_ << " does not answer *IDN? within 5 s";
    }
    probed_ = true;
  }

  void TearDown() override {
    device_.reset(); // writes ABOR when a measurement is pending
    if (!probed_) {
      return;
    }
    if (!restore_.empty()) { // back to what the test found, also when one of its asserts failed
      auto socket = transport::TcpSocket::connect(*host_name_, 5555, 3s);
      EXPECT_TRUE(socket.has_value()) << (socket ? "" : socket.error().message);
      if (socket) {
        for (auto const &line : restore_) {
          EXPECT_TRUE(socket->write(line + "\n").has_value());
        }
      }
    }
    auto reopened = connect(false, {});
    EXPECT_TRUE(reopened.has_value()) << (reopened ? "" : reopened.error().message); // open leaves SAN and the generator off (§5)
  }

  Result<std::unique_ptr<Device>> connect(bool recorded, FshOptions options, std::optional<std::string> name = std::nullopt) {
    auto socket = transport::TcpSocket::connect(*host_name_, 5555, 3s);
    if (!socket) {
      return std::unexpected{to_device_error(socket.error())};
    }
    std::unique_ptr<transport::Stream> stream = std::make_unique<transport::TcpSocket>(std::move(*socket));
    if (recorded) {
      if (auto const dir = record_dir()) {
        std::filesystem::create_directories(*dir);
        auto const file = *dir / ((name ? *name : ::testing::UnitTest::GetInstance()->current_test_info()->name()) + std::string{".jsonl"});
        auto wrapped = transport::record(std::move(stream), file);
        if (!wrapped) {
          return std::unexpected{to_device_error(wrapped.error())};
        }
        stream = std::move(*wrapped);
      }
    }
    return open_fsh(std::move(stream), host_, progress_, options);
  }

  // Opens the test's recorded session; status_interval 1 h unless the test says otherwise.
  void open(std::chrono::milliseconds status_interval = 1h) {
    FshOptions options;
    options.status_interval = status_interval;
    auto opened = connect(true, options);
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device_ = std::move(*opened);
  }

  // Writes, logs every outcome, and returns the report.
  WriteReport write(Values const &changes, char const *what) {
    auto const start = std::chrono::steady_clock::now();
    auto report = device_->write(changes, progress_);
    EXPECT_TRUE(report.has_value()) << what << ": " << (report ? "" : report.error().message);
    if (!report) {
      return {};
    }
    EXPECT_LT(seconds_since(start), 15.0) << what << ": a write takes more than 15 s";
    for (auto const &r : report->results) {
      std::printf("[M] %-28s %-26s %-8s -> %s %s\n", what, r.id.c_str(), std::string{outcome_name(r.outcome)}.c_str(), show(r.value).c_str(),
                  r.message.c_str());
    }
    for (auto const &[id, value] : report->changed) {
      std::printf("[M]   changed %s = %s\n", id.c_str(), show(value).c_str());
    }
    return *report;
  }

  void write_ok(Values const &changes, char const *what) {
    auto const report = write(changes, what);
    for (auto const &r : report.results) {
      EXPECT_NE(r.outcome, Outcome::rejected) << what << ": " << r.id << ": " << r.message;
    }
  }

  // One acquire call that ends idle after the frames, or at the limit.
  std::vector<std::shared_ptr<Frame const>> measure(std::size_t frames, std::chrono::milliseconds limit) {
    BenchSink sink;
    sink.idle_after_frames(frames);
    sink.stop_in(limit);
    auto const done = device_->acquire(sink);
    EXPECT_TRUE(done.has_value()) << (done ? "" : done.error().message);
    return sink.frames();
  }

  QuietHost host_;
  BenchSink progress_;
  std::optional<std::string> host_name_;
  bool probed_ = false; // the fixture's SetUp answered *IDN?; only then does TearDown reopen
  std::vector<std::string> restore_; // SCPI lines that bring the instrument back to what the test found; TearDown writes them
  std::unique_ptr<Device> device_;
};

TEST_F(FshHardware, AFshIsDiscoveredAndIdentified) {
  FshDriver driver;
  DiscoveryContext context;
  context.configured = {"fsh:" + *host_name_};
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 1u);
  EXPECT_TRUE(found[0].label.starts_with("R&S FSH20")) << found[0].label;
  EXPECT_FALSE(found[0].serial.empty());
  EXPECT_FALSE(found[0].in_use);

  auto opened = driver.open(found[0].address, host_, progress_);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device_ = std::move(*opened);

  // M5: a second connection while one is open.
  auto second = transport::TcpSocket::connect(*host_name_, 5555, 3s);
  if (!second) {
    std::printf("[M5] the second connection is refused: %s\n", second.error().message.c_str());
  } else {
    bool const written = second->write("*IDN?\n").has_value();
    auto const reply = second->read_until("\n", 3s);
    std::printf("[M5] the second connection is accepted; written %d; reply: %s\n", written,
                reply ? reply->c_str() : reply.error().message.c_str());
  }
  auto const values = device_->read({}, progress_);
  ASSERT_TRUE(values.has_value()) << "the open device after the second connection: " << values.error().message;
  std::printf("[M5] a read({}) of the open device after it: ok, %zu values\n", values->size());
}

TEST_F(FshHardware, AFshOpens) {
  open(1000ms);
  auto const schema = device_->schema();
  EXPECT_TRUE(schema.device_label.starts_with("R&S FSH20 (")) << schema.device_label;
  auto const start = std::chrono::steady_clock::now();
  auto const values = device_->read({}, progress_);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_LT(seconds_since(start), 3.0);
  ASSERT_NE(find(*values, "mode"), nullptr);
  EXPECT_EQ(show(*find(*values, "mode")), "analyzer");
  ASSERT_NE(find(*values, "sweep.points"), nullptr);
  EXPECT_EQ(std::get<std::int64_t>(*find(*values, "sweep.points")), 631);
  for (Parameter const &p : schema.parameters) {
    if (p.access != Access::write) {
      EXPECT_NE(find(*values, p.id), nullptr) << "no value of " << p.id;
    }
  }
  std::printf("[M] options %s, battery_percent %s, power_source %s\n", show(*find(*values, "options")).c_str(),
              show(*find(*values, "battery_percent")).c_str(), show(*find(*values, "power_source")).c_str());
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off");
  std::this_thread::sleep_for(1100ms);
  BenchSink first;
  EXPECT_TRUE(device_->acquire(first).has_value());
  BenchSink second;
  EXPECT_TRUE(device_->acquire(second).has_value());
  EXPECT_TRUE(first.frames().empty());
  EXPECT_TRUE(second.frames().empty());
}

TEST_F(FshHardware, AFshInNetworkModeIsSwitchedToTheAnalyzerAtOpen) {
  // The generator runs for under a second at its kept level (at most 0 dBm, -10 dBm at port 1) until open lowers it (§5).
  {
    auto socket = transport::TcpSocket::connect(*host_name_, 5555, 3s);
    ASSERT_TRUE(socket.has_value()) << socket.error().message;
    ASSERT_TRUE(socket->write("INST NAN\n").has_value());
    auto const start = std::chrono::steady_clock::now();
    bool entered = false;
    while (!entered && seconds_since(start) < 20.0) {
      ASSERT_TRUE(socket->write("INST?\n").has_value());
      auto const reply = socket->read_until("\n", 1s);
      entered = reply && reply->starts_with("NAN");
      if (!entered) {
        std::this_thread::sleep_for(500ms);
      }
    }
    ASSERT_TRUE(entered) << "the FSH did not enter NAN";
    std::printf("[M] the FSH answered NAN %.1f s after INST NAN\n", seconds_since(start));
    ASSERT_TRUE(socket->write("SOUR:TG:POW -40\n").has_value());
  }
  FshOptions options;
  options.status_interval = 1h;
  auto const start = std::chrono::steady_clock::now();
  auto opened = connect(true, options);
  double const took = seconds_since(start);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device_ = std::move(*opened);
  std::printf("[M] open from the network analyzer mode took %.1f s\n", took);
  EXPECT_GE(took, 10.0);
  EXPECT_LE(took, 20.0);
  auto const values = device_->read({Id{"mode"}}, progress_);
  ASSERT_TRUE(values.has_value()) << values.error().message;
  EXPECT_EQ(show((*values)[0].second), "analyzer");
}

TEST_F(FshHardware, AFshSweepsOnce) {
  open();
  write_ok(standard_write(), "standard");
  auto const start = std::chrono::steady_clock::now();
  auto const frames = measure(1, 15s);
  std::printf("[M6] one sweep at 0.02 s took %.3f s\n", seconds_since(start));
  ASSERT_EQ(frames.size(), 1u);
  auto const &frame = *frames[0];
  ASSERT_EQ(frame.channels.size(), 1u);
  auto const &levels = std::get<std::vector<float>>(frame.channels[0].data);
  ASSERT_EQ(levels.size(), 631u);
  EXPECT_TRUE(std::ranges::all_of(levels, [](float v) { return std::isfinite(v); }));
  auto sorted = levels;
  std::ranges::sort(sorted);
  std::printf("[M] trace min %.1f median %.1f max %.1f dBm\n", static_cast<double>(sorted.front()), static_cast<double>(sorted[315]),
              static_cast<double>(sorted.back()));
  EXPECT_LT(sorted[315], -80.0f);
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_DOUBLE_EQ(grid.start, 432.92e6);
  EXPECT_DOUBLE_EQ(grid.stop, 434.92e6);
  EXPECT_FALSE(frame.uncalibrated);
  EXPECT_FALSE(frame.overload);
}

TEST_F(FshHardware, AFshSweepsInZeroSpanAndWithAnAverage) {
  open();
  write_ok(standard_write(), "standard");
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off"); // the single-measurement sessions of §5
  write_ok({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{0.1}}}, "zero span");
  auto const armed = device_->run("single_sweep", {}, progress_);
  ASSERT_TRUE(armed.has_value()) << armed.error().message;
  auto start = std::chrono::steady_clock::now();
  auto frames = measure(1, 15s);
  std::printf("[M6] a zero-span sweep of 0.1 s took %.3f s\n", seconds_since(start));
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames[0]->x.unit, "s");
  auto const &grid = std::get<Grid>(frames[0]->x.points);
  std::printf("[M3] zero-span axis %.6f to %.6f s, %u points\n", grid.start, grid.stop, grid.count);
  EXPECT_DOUBLE_EQ(grid.start, 0.0);
  EXPECT_EQ(std::get<std::vector<float>>(frames[0]->channels[0].data).size(), 631u);

  write_ok({{Id{"sweep.span"}, Value{2e6}},
            {Id{"sweep_time.auto"}, Value{true}},
            {Id{"trace[1].mode"}, Value{std::string{"average"}}},
            {Id{"trace[1].average_count"}, Value{std::int64_t{4}}}},
           "average");
  auto const rearmed = device_->run("single_sweep", {}, progress_);
  ASSERT_TRUE(rearmed.has_value()) << rearmed.error().message;
  start = std::chrono::steady_clock::now();
  frames = measure(1, 20s);
  std::printf("[M6] four averaged sweeps took %.3f s\n", seconds_since(start));
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(show(*find(frames[0]->provenance, "trace[1].mode")), "average");
  EXPECT_EQ(std::get<std::int64_t>(*find(frames[0]->provenance, "trace[1].average_count")), 4);
}

TEST_F(FshHardware, AFshReadsBackEverySetting) {
  open();
  write_ok(standard_write(), "standard");
  auto const real = [](char const *id, double v) { return Values{{Id{id}, Value{v}}}; };
  auto const flag = [](char const *id, bool v) { return Values{{Id{id}, Value{v}}}; };
  auto const text = [](char const *id, char const *v) { return Values{{Id{id}, Value{std::string{v}}}}; };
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
  auto const found = device_->read({Id{"unit.power"}}, progress_);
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
  std::ranges::sort(changes, [&](auto const &a, auto const &b) { return rank(a.first) > rank(b.first); });
  auto const report = write(changes, "every setting");
  ASSERT_EQ(report.results.size(), changes.size());
  for (std::size_t i = 0; i < changes.size(); ++i) {
    EXPECT_EQ(report.results[i].id, changes[i].first);
    EXPECT_NE(report.results[i].outcome, Outcome::rejected) << report.results[i].id << ": " << report.results[i].message;
  }
  EXPECT_EQ(report.schema_changed, unit0 != "DBUV") << "the write changed the unit";
  // The unit and the reference level go back to what the session found (bench rules).
  write_ok({{Id{"unit.power"}, Value{unit0}}, {Id{"ref_level"}, Value{-30.0}}}, "restore the unit and the level");
  auto const back = device_->read({Id{"unit.power"}}, progress_);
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
    auto const done = device_->run("single_sweep", {}, progress_);
    ASSERT_TRUE(done.has_value()) << done.error().message;
  };

  // Phase 1: one frame, reports, no busy.
  {
    arm();
    BenchSink sink;
    sink.idle_after_frames(1);
    sink.stop_in(40s);
    auto const start = std::chrono::steady_clock::now();
    ASSERT_TRUE(device_->acquire(sink).has_value());
    double const took = seconds_since(start);
    std::printf("[M6] a sweep of 10 s took %.3f s\n", took);
    ASSERT_EQ(sink.frames().size(), 1u);
    EXPECT_GE(took, 0.5 * estimate);
    EXPECT_LE(took, 1.5 * estimate);
    auto const reports = sink.reports();
    EXPECT_GE(reports.size(), 10u);
    EXPECT_TRUE(std::ranges::is_sorted(reports));
    EXPECT_TRUE(std::ranges::all_of(reports, [](double f) { return f <= 0.99; }));
    EXPECT_EQ(sink.busy_count(), 0u);
  }

  // Phase 2: pause 2 s after INIT; a read during the sweep (M7), then that frame arrives.
  {
    arm();
    BenchSink sink;
    sink.pause_in(2s);
    ASSERT_TRUE(device_->acquire(sink).has_value());
    EXPECT_TRUE(sink.frames().empty());
    auto const start = std::chrono::steady_clock::now();
    auto const values = device_->read({}, progress_);
    ASSERT_TRUE(values.has_value()) << values.error().message;
    EXPECT_LT(seconds_since(start), 3.0);
    std::printf("[M7] read({}) during a sweep took %.3f s\n", seconds_since(start));
    auto const frames = measure(1, 40s);
    EXPECT_EQ(frames.size(), 1u);
  }

  // Phase 3: a write of rbw during a sweep aborts it; the next frame has the new sequence and rbw.
  {
    arm();
    BenchSink sink;
    sink.pause_in(2s);
    ASSERT_TRUE(device_->acquire(sink).has_value());
    auto const start = std::chrono::steady_clock::now();
    auto const report = write({{Id{"rbw"}, Value{10e3}}}, "rbw during a sweep");
    EXPECT_LT(seconds_since(start), 5.0);
    std::printf("[M7] write of rbw during a sweep took %.3f s\n", seconds_since(start));
    arm();
    auto const frames = measure(1, 40s);
    ASSERT_EQ(frames.size(), 1u);
    EXPECT_EQ(frames[0]->settings_sequence, report.settings_sequence);
    EXPECT_DOUBLE_EQ(std::get<double>(*find(frames[0]->provenance, "rbw")), 10e3);
  }

  // Phase 4: continuous off keeps the paused sweep; single_sweep arms one.
  {
    arm();
    BenchSink sink;
    sink.pause_in(2s);
    ASSERT_TRUE(device_->acquire(sink).has_value());
    write_ok({{Id{"continuous"}, Value{false}}}, "continuous off during a sweep");
    EXPECT_EQ(measure(1, 40s).size(), 1u) << "the paused sweep's frame";
    EXPECT_EQ(measure(1, 2s).size(), 0u) << "no frame without arming";
    arm();
    EXPECT_EQ(measure(1, 40s).size(), 1u) << "the armed sweep";
  }
}

TEST_F(FshHardware, AFshCloseDuringASweepReturnsWithin200Ms) {
  open();
  write_ok(standard_write(), "standard");
  write_ok({{Id{"continuous"}, Value{false}}}, "continuous off"); // the single-measurement sessions of §5
  write_ok({{Id{"sweep_time.auto"}, Value{false}}, {Id{"sweep_time"}, Value{30.0}}}, "sweep time 30 s");
  auto const armed = device_->run("single_sweep", {}, progress_);
  ASSERT_TRUE(armed.has_value()) << armed.error().message;
  BenchSink sink;
  std::atomic<bool> returned{false};
  std::optional<steady_time> returned_at;
  std::thread worker{[&] {
    auto const result = device_->acquire(sink);
    returned_at = std::chrono::steady_clock::now();
    returned.store(true);
    EXPECT_FALSE(result.has_value());
  }};
  std::this_thread::sleep_for(2s);
  auto const closed_at = std::chrono::steady_clock::now();
  sink.request_close();
  worker.join();
  double const close_took = std::chrono::duration<double>(*returned_at - closed_at).count();
  std::printf("[M] close returned after %.3f s\n", close_took);
  EXPECT_LT(close_took, 0.2);
  auto const start = std::chrono::steady_clock::now();
  device_.reset();
  EXPECT_LT(seconds_since(start), 0.2);
}

// What the runner reports; the sequences it saw and the frames it delivered.
class RunnerRecorder final : public RunnerEvents {
public:
  void schema(Schema, Values, std::uint64_t sequence) override { see(sequence); }
  void values(Values values, std::uint64_t sequence) override {
    {
      std::lock_guard lock{mutex_};
      values_.push_back(std::move(values));
    }
    see(sequence);
  }
  void frame(std::shared_ptr<Frame const> frame) override {
    {
      std::lock_guard lock{mutex_};
      frame_times_.push_back(std::chrono::steady_clock::now());
      frame_log_.emplace_back(frame_times_.back(), frame->settings_sequence);
    }
    see(frame->settings_sequence);
  }
  void busy(std::optional<steady_time>, std::string) override {}
  void unresponsive(std::optional<steady_time>) override { unresponsive_.store(true); }
  void progress(OperationId, double, std::string) override {}
  void closed(std::optional<Error>) override {
    {
      std::lock_guard lock{mutex_};
      closed_ = true;
    }
    cv_.notify_all();
  }

  void see(std::uint64_t sequence) {
    {
      std::lock_guard lock{mutex_};
      if (sequence < last_sequence_ && sequence != 0) {
        decreased_ = true;
      }
      last_sequence_ = std::max(last_sequence_, sequence);
    }
    cv_.notify_all();
  }
  template <class Predicate> bool wait_for(Predicate &&predicate, std::chrono::milliseconds timeout) {
    std::unique_lock lock{mutex_};
    return cv_.wait_for(lock, timeout, predicate);
  }
  [[nodiscard]] std::size_t frames() {
    std::lock_guard lock{mutex_};
    return frame_times_.size();
  }
  [[nodiscard]] std::vector<std::pair<steady_time, std::uint64_t>> frame_log() {
    std::lock_guard lock{mutex_};
    return frame_log_;
  }
  [[nodiscard]] std::optional<steady_time> last_frame() {
    std::lock_guard lock{mutex_};
    return frame_times_.empty() ? std::nullopt : std::optional<steady_time>{frame_times_.back()};
  }
  [[nodiscard]] bool saw(Id const &id, Value const &wanted) {
    std::lock_guard lock{mutex_};
    for (auto const &event : values_) {
      if (auto const *value = find(event, id); value != nullptr && value_equals(*value, wanted)) {
        return true;
      }
    }
    return false;
  }

  std::mutex mutex_;
  std::condition_variable cv_;
  std::atomic<bool> unresponsive_{false};
  bool decreased_ = false;
  bool closed_ = false;
  std::uint64_t last_sequence_ = 0;
  std::vector<Values> values_;
  std::vector<steady_time> frame_times_;
  std::vector<std::pair<steady_time, std::uint64_t>> frame_log_; // the arrival time and the settings sequence of every frame
};

TEST_F(FshHardware, AFshDeliversAtLeastTwoFramesPerSecondInContinuousMode) {
  open();
  write_ok(standard_write(), "standard"); // the sweep time reads back 0.02 s (§5)
  RunnerRecorder recorder;
  SteadyClock clock;
  auto runner = std::make_unique<DeviceRunner>(nullptr, std::move(device_), std::make_unique<QuietHost>(), recorder, clock);
  auto const start = std::chrono::steady_clock::now();
  runner->watch();
  // A write of rbw 10 kHz during the run; the frames after it carry its settings sequence.
  std::atomic<int> state{0};
  std::atomic<std::uint64_t> write_sequence{0};
  auto const issue = std::chrono::steady_clock::now();
  runner->write({{Id{"rbw"}, Value{10e3}}}, [&](Result<WriteReport> report) {
    if (report) {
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
  EXPECT_GE(recorder.frames(), 20u) << "fewer than two frames per second in continuous mode";
  // Every frame after the first one following the write carries the write's settings sequence or later (§5).
  auto const log = recorder.frame_log();
  std::size_t first_following = log.size();
  for (std::size_t i = 0; i < log.size(); ++i) {
    if (log[i].first >= issue) {
      first_following = i;
      break;
    }
  }
  ASSERT_LT(first_following, log.size()) << "no frame arrived after the write";
  for (std::size_t i = first_following + 1; i < log.size(); ++i) {
    EXPECT_GE(log[i].second, write_sequence.load())
        << "frame " << i << " carries sequence " << log[i].second << ", the write's is " << write_sequence.load();
  }
  EXPECT_FALSE(recorder.unresponsive_.load());
  EXPECT_FALSE(recorder.decreased_) << "the settings sequence went down";
  runner->close();
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.closed_; }, 5s));
}

TEST_F(FshHardware, AFshRunsInARunnerForSixtySeconds) {
  open();
  write_ok(standard_write(), "standard");
  RunnerRecorder recorder;
  SteadyClock clock;
  auto runner = std::make_unique<DeviceRunner>(nullptr, std::move(device_), std::make_unique<QuietHost>(), recorder, clock);
  auto const start = std::chrono::steady_clock::now();
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return !recorder.frame_times_.empty(); }, 15s)) << "no frame within 15 s";

  std::atomic<int> state{0};
  runner->write({{Id{"rbw"}, Value{10e3}}}, [&](Result<WriteReport> report) { state.store(report ? 1 : 2); });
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
  runner->write({{Id{"continuous"}, Value{false}}}, [&](Result<WriteReport> report) { state.store(report ? 1 : 2); });
  while (state.load() == 0 && seconds_since(start) < 30.0) {
    std::this_thread::sleep_for(50ms);
  }
  ASSERT_EQ(state.load(), 1) << "the write of continuous";
  std::this_thread::sleep_for(2s);
  auto const frames_after_off = recorder.frames();
  while (seconds_since(start) < 55.0) {
    std::this_thread::sleep_for(100ms);
  }
  EXPECT_GE(frames_after_off, 2u);
  EXPECT_EQ(recorder.frames(), frames_after_off) << "frames came after continuous was off";
  EXPECT_FALSE(recorder.unresponsive_.load());
  EXPECT_FALSE(recorder.decreased_) << "the settings sequence went down";
  runner->close();
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.closed_; }, 5s));
}

// fsh.md §5: the display range writes and reads back; it shapes no data, so the sequence stands (§2c).
TEST_F(FshHardware, AFshWritesAndReadsBackTheDisplayRange) {
  open();
  auto const before = device_->read({Id{"display.range"}}, progress_);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  ASSERT_NE(find(*before, "display.range"), nullptr);
  double const range0 = std::get<double>(*find(*before, "display.range"));
  restore_ = {"DISP:TRAC:Y " + scpi_number(range0)};

  auto const report = write({{Id{"display.range"}, Value{50.0}}}, "display.range 50");
  ASSERT_EQ(report.results.size(), 1u);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[0].value), 50.0); // field 21 of the read-back query
  EXPECT_EQ(report.settings_sequence, 1u); // the display range shapes no data: the sequence stands

  auto const after = device_->read({Id{"display.range"}}, progress_);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "display.range")), 50.0);

  write_ok({{Id{"display.range"}, Value{range0}}}, "restore the display range");
  auto const back = device_->read({Id{"display.range"}}, progress_);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*back, "display.range")), range0);
}

// P5y (device model §4, fsh.md §2b): the open reads the instrument's settings and resets none of them — a non-default
// RBW and attenuation set through the plugin survive the close and the next open, which reads them back as the
// instrument's. The settings stay as the test left them: keeping them is the behaviour under test.
TEST_F(FshHardware, AFshKeepsTheRbwAndAttenuationAcrossACloseAndOpen) {
  open();
  write_ok({{Id{"rbw"}, Value{10e3}}, {Id{"attenuation"}, Value{15.0}}}, "RBW 10 kHz, attenuation 15 dB");
  auto const before = device_->read({Id{"rbw"}, Id{"attenuation"}}, progress_);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  ASSERT_NE(find(*before, "rbw"), nullptr);
  ASSERT_NE(find(*before, "attenuation"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*before, "rbw")), 10e3);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*before, "attenuation")), 15.0);

  device_.reset(); // close: the instrument keeps its settings; the open resets none (fsh.md §2b)
  auto reopened = connect(false, {});
  ASSERT_TRUE(reopened.has_value()) << reopened.error().message;
  device_ = std::move(*reopened);

  auto const after = device_->read({Id{"rbw"}, Id{"attenuation"}}, progress_);
  ASSERT_TRUE(after.has_value()) << after.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "rbw")), 10e3) << "the next open reset the RBW";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*after, "attenuation")), 15.0) << "the next open reset the attenuation";
}

// fsh.md §5 (P5p1): the level unit writes and reads back, the schema and the frames follow it, and the instrument
// converts the reference level (M10, M11); the unit found at the start goes back.
TEST_F(FshHardware, AFshWritesAndReadsBackTheLevelUnit) {
  open();
  write_ok(standard_write(), "standard");
  auto const found = device_->read({Id{"unit.power"}}, progress_);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  ASSERT_NE(find(*found, "unit.power"), nullptr);
  std::string const unit0 = std::get<std::string>(*find(*found, "unit.power"));
  std::printf("[M10] the unit found at the start: %s\n", unit0.c_str());
  restore_ = {"UNIT:POW " + unit0};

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
      return 20.0 * std::log10(median) + 13.01;
    }
    return 10.0 * std::log10(median) + 30.0; // W
  };
  double dbm_median = 0;
  for (UnitCase const &c : cases) {
    bool const changes = std::string_view{c.scpi} != unit0;
    auto const report = write({{Id{"unit.power"}, Value{std::string{c.scpi}}}}, c.scpi);
    ASSERT_EQ(report.results.size(), 1u);
    EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
    EXPECT_EQ(show(report.results[0].value), c.scpi);
    EXPECT_EQ(report.schema_changed, changes) << "a unit write to another unit is a schema change";
    if (changes) {
      EXPECT_NE(find(report.changed, "unit.power"), nullptr);
      ASSERT_NE(find(report.changed, "ref_level"), nullptr) << "the instrument converts the reference level (M11)";
      std::printf("[M11] %s: ref_level reads back %s\n", c.scpi, show(*find(report.changed, "ref_level")).c_str());
    }
    for (Parameter const &p : device_->schema().parameters) {
      if (p.tag == "spectrum.ref_level") {
        EXPECT_EQ(p.unit, c.symbol) << "the schema's ref_level unit follows the selection";
      }
    }
    auto const frames = measure(1, 15s);
    ASSERT_EQ(frames.size(), 1u);
    EXPECT_EQ(frames[0]->channels[0].unit, c.symbol);
    EXPECT_EQ(show(*find(frames[0]->provenance, "unit.power")), c.scpi);
    auto levels = std::get<std::vector<float>>(frames[0]->channels[0].data);
    ASSERT_EQ(levels.size(), 631u);
    std::ranges::sort(levels);
    double const median = static_cast<double>(levels[315]);
    std::printf("[M11] %s: trace median %s\n", c.scpi, std::to_string(median).c_str());
    if (std::string_view{c.scpi} == "DBM") {
      dbm_median = median;
    } else {
      EXPECT_NEAR(to_dbm(c.scpi, median), dbm_median, 3.0) << "the noise floor in " << c.symbol << " is implausible";
    }
  }

  // The unit found at the start goes back and reads back (bench rules: leave the instrument as found).
  write_ok({{Id{"unit.power"}, Value{unit0}}}, "restore the unit");
  auto const back = device_->read({Id{"unit.power"}}, progress_);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_EQ(show(*find(*back, "unit.power")), unit0);
}

// fsh.md §5 (P5p2): the transducer selection, state and unit; the field-strength factor moves the axis and
// the frame unit (M13, M14); the test restores the selection, the state and the unit it found.
TEST_F(FshHardware, AFshSelectsAndSwitchesATransducerFactor) {
  open();
  // The found transducer values, through the targeted read of §2c (the state queries, no new catalog).
  auto const found = device_->read({Id{"correction.transducer[1].state"}, Id{"correction.transducer[1].select"},
                                    Id{"correction.transducer[1].unit"}, Id{"correction.transducer[2].state"},
                                    Id{"correction.transducer[2].select"}, Id{"correction.transducer[2].unit"}},
                                   progress_);
  ASSERT_TRUE(found.has_value()) << found.error().message;
  auto const text_of = [](Values const &values, char const *id) -> std::string {
    auto const *value = find(values, id);
    return value != nullptr && std::holds_alternative<std::string>(*value) ? std::get<std::string>(*value) : std::string{};
  };
  std::string const sel1_0 = text_of(found.value(), "correction.transducer[1].select");
  std::string const unit1_0 = text_of(found.value(), "correction.transducer[1].unit");
  std::string const sel2_0 = text_of(found.value(), "correction.transducer[2].select");
  std::string const unit2_0 = text_of(found.value(), "correction.transducer[2].unit");
  std::printf("[M13] found: [1] %s state %s unit %s; [2] %s state %s unit %s\n", sel1_0.c_str(),
              show(*find(found.value(), "correction.transducer[1].state")).c_str(), unit1_0.c_str(), sel2_0.c_str(),
              show(*find(found.value(), "correction.transducer[2].state")).c_str(), unit2_0.c_str());
  write_ok(standard_write(), "standard");
  auto const level = device_->read({Id{"ref_level"}, Id{"unit.power"}}, progress_);
  ASSERT_TRUE(level.has_value()) << level.error().message;
  double const rlev0 = std::get<double>(*find(level.value(), "ref_level"));
  std::string const unit0 = std::get<std::string>(*find(level.value(), "unit.power"));

  // The primary factor: HE200A-500-3000.pritrd when the catalog holds it, else the first DBVM one.
  auto const choices_of = [&](char const *id) {
    for (Parameter const &p : device_->schema().parameters) {
      if (p.id == id) {
        return p.choices;
      }
    }
    return std::vector<Choice>{};
  };
  auto const primaries = choices_of("correction.transducer[1].select");
  std::string chosen;
  for (Choice const &c : primaries) {
    if (c.id == "HE200A-500-3000.pritrd") {
      chosen = c.id;
      break;
    }
  }
  if (chosen.empty()) {
    for (Choice const &c : primaries) { // the catalog carries no unit: select the candidates and read .unit (M14)
      auto const probe = write({{Id{"correction.transducer[1].select"}, Value{c.id}}}, ("probe " + c.id).c_str());
      if (probe.results.at(0).outcome == Outcome::rejected) {
        continue;
      }
      auto const unit = device_->read({Id{"correction.transducer[1].unit"}}, progress_);
      ASSERT_TRUE(unit.has_value()) << unit.error().message;
      if (text_of(unit.value(), "correction.transducer[1].unit") == "DBVM") {
        chosen = c.id;
        break;
      }
    }
  }
  ASSERT_FALSE(chosen.empty()) << "no DBVM primary factor in the catalog";
  std::printf("[M14] the chosen primary: %s\n", chosen.c_str());

  // The selection write: applied, the written file name read back, no schema change (the axis stands).
  auto const sel_report = write({{Id{"correction.transducer[1].select"}, Value{chosen}}}, "select");
  ASSERT_EQ(sel_report.results.size(), 1u);
  EXPECT_EQ(sel_report.results[0].outcome, Outcome::applied) << sel_report.results[0].message;
  EXPECT_EQ(show(sel_report.results[0].value), chosen);
  EXPECT_FALSE(sel_report.schema_changed);

  // The combined write, the reverse of the §2c order: SEL before ON before UNIT:POW, and DUVM accepted
  // only because the factor is on first (M14).
  auto const combo = write({{Id{"unit.power"}, Value{std::string{"DUVM"}}},
                            {Id{"correction.transducer[1].state"}, Value{true}},
                            {Id{"correction.transducer[1].select"}, Value{chosen}}},
                           "combined");
  ASSERT_EQ(combo.results.size(), 3u);
  for (auto const &r : combo.results) {
    EXPECT_EQ(r.outcome, Outcome::applied) << r.id << ": " << r.message;
  }
  EXPECT_TRUE(combo.schema_changed) << "the factor moved the axis to DUVM";
  ASSERT_NE(find(combo.changed, "unit.power"), nullptr);
  ASSERT_NE(find(combo.changed, "ref_level"), nullptr) << "the factor shifted the reference level (M14)";
  std::printf("[M14] ref_level after the factor: %s\n", show(*find(combo.changed, "ref_level")).c_str());
  auto const unit_after = device_->read({Id{"unit.power"}}, progress_);
  ASSERT_TRUE(unit_after.has_value()) << unit_after.error().message;
  EXPECT_EQ(show(*find(unit_after.value(), "unit.power")), "DUVM");
  auto const frames = measure(1, 20s);
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames[0]->channels[0].unit, "dBµV/m") << "the frame comes in the transducer's unit (M14)";
  for (char const *id : {"correction.transducer[1].state", "correction.transducer[1].select", "correction.transducer[1].unit",
                         "correction.transducer[2].state", "correction.transducer[2].select", "correction.transducer[2].unit"}) {
    EXPECT_NE(find(frames[0]->provenance, id), nullptr) << "provenance lacks " << id;
  }

  // Switching the factor off restores the axis and the five choices.
  write_ok({{Id{"correction.transducer[1].state"}, Value{false}}}, "state off");
  auto const unit_back = device_->read({Id{"unit.power"}}, progress_);
  ASSERT_TRUE(unit_back.has_value()) << unit_back.error().message;
  EXPECT_EQ(show(*find(unit_back.value(), "unit.power")), unit0);

  // The secondary FSH-Z38: select, on, off; the axis stays.
  auto const secondaries = choices_of("correction.transducer[2].select");
  std::string secondary;
  for (Choice const &c : secondaries) {
    if (c.id == "FSH-Z38.sectrd") {
      secondary = c.id;
      break;
    }
  }
  if (secondary.empty() && !secondaries.empty()) {
    secondary = secondaries.front().id;
  }
  ASSERT_FALSE(secondary.empty()) << "no secondary factor in the catalog";
  write_ok({{Id{"correction.transducer[2].select"}, Value{secondary}}}, "secondary select");
  write_ok({{Id{"correction.transducer[2].state"}, Value{true}}}, "secondary on");
  auto const unit_mid = device_->read({Id{"unit.power"}}, progress_);
  ASSERT_TRUE(unit_mid.has_value()) << unit_mid.error().message;
  EXPECT_EQ(show(*find(unit_mid.value(), "unit.power")), unit0) << "a dB secondary leaves the axis";
  write_ok({{Id{"correction.transducer[2].state"}, Value{false}}}, "secondary off");

  // Restore what the session found (bench rules): the selections — re-selected when they are catalog ids,
  // left selected-but-off and said aloud when they are none — the states, the unit and the reference level.
  auto const in_choices = [](std::vector<Choice> const &choices, std::string_view id) {
    return std::ranges::any_of(choices, [&](Choice const &c) { return c.id == id; });
  };
  if (!sel1_0.empty() && in_choices(primaries, sel1_0)) {
    write_ok({{Id{"correction.transducer[1].select"}, Value{sel1_0}}, {Id{"correction.transducer[1].state"}, Value{false}}},
             "restore the primary selection");
  } else {
    std::printf("[M13] the primary selection found (%s) is not a catalog id; the factor %s stays selected and off — there is no deselect\n",
                sel1_0.empty() ? "nothing" : sel1_0.c_str(), chosen.c_str());
    write_ok({{Id{"correction.transducer[1].state"}, Value{false}}}, "the chosen factor off");
  }
  if (!sel2_0.empty() && in_choices(secondaries, sel2_0)) {
    write_ok({{Id{"correction.transducer[2].select"}, Value{sel2_0}}, {Id{"correction.transducer[2].state"}, Value{false}}},
             "restore the secondary selection");
  } else {
    std::printf("[M13] the secondary selection found (%s) is not a catalog id; %s stays selected and off\n",
                sel2_0.empty() ? "nothing" : sel2_0.c_str(), secondary.c_str());
    write_ok({{Id{"correction.transducer[2].state"}, Value{false}}}, "the secondary off");
  }
  write_ok({{Id{"unit.power"}, Value{unit0}}, {Id{"ref_level"}, Value{rlev0}}}, "restore the unit and the level");
  auto const restored = device_->read({Id{"correction.transducer[1].state"}, Id{"correction.transducer[1].select"},
                                       Id{"correction.transducer[2].state"}, Id{"correction.transducer[2].select"},
                                       Id{"unit.power"}, Id{"ref_level"}},
                                      progress_);
  ASSERT_TRUE(restored.has_value()) << restored.error().message;
  std::printf("[M13] restored: [1] %s %s; [2] %s %s; unit %s; ref_level %s\n",
              show(*find(restored.value(), "correction.transducer[1].select")).c_str(),
              show(*find(restored.value(), "correction.transducer[1].state")).c_str(),
              show(*find(restored.value(), "correction.transducer[2].select")).c_str(),
              show(*find(restored.value(), "correction.transducer[2].state")).c_str(),
              show(*find(restored.value(), "unit.power")).c_str(), show(*find(restored.value(), "ref_level")).c_str());
}

// fsh.md §5: an edge entry that would leave the span negative collapses the window onto the written edge, 10 Hz the
// smallest span the FSH accepts (§2c); the window goes back to what the session found.
TEST_F(FshHardware, AFshCoercesAWindowWithStartAboveStop) {
  open();
  auto const before = device_->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress_);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  double const start0 = std::get<double>(*find(*before, "sweep.start"));
  double const stop0 = std::get<double>(*find(*before, "sweep.stop"));
  restore_ = {"FREQ:STAR " + scpi_number(start0), "FREQ:STOP " + scpi_number(stop0)};

  auto const above = write({{Id{"sweep.start"}, Value{stop0 + 10e6}}}, "start above stop");
  ASSERT_EQ(above.results.size(), 1u);
  EXPECT_EQ(above.results[0].outcome, Outcome::coerced) << above.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(above.results[0].value), stop0 + 10e6);
  auto const collapsed = device_->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress_);
  ASSERT_TRUE(collapsed.has_value()) << collapsed.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*collapsed, "sweep.start")), stop0 + 10e6);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*collapsed, "sweep.stop")), stop0 + 10e6 + 10);

  auto const below = write({{Id{"sweep.stop"}, Value{start0}}}, "stop below start");
  ASSERT_EQ(below.results.size(), 1u);
  EXPECT_EQ(below.results[0].outcome, Outcome::coerced) << below.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(below.results[0].value), start0);
  auto const low = device_->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress_);
  ASSERT_TRUE(low.has_value()) << low.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*low, "sweep.start")), start0 - 10);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*low, "sweep.stop")), start0);

  write_ok({{Id{"sweep.start"}, Value{start0}}, {Id{"sweep.stop"}, Value{stop0}}}, "restore the window");
  auto const back = device_->read({Id{"sweep.start"}, Id{"sweep.stop"}}, progress_);
  ASSERT_TRUE(back.has_value()) << back.error().message;
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*back, "sweep.start")), start0);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(*back, "sweep.stop")), stop0);
}

// fsh.md §5: the continuous status poll reads the flags, the two display values and the unit in one round trip; a
// front-panel change reaches the plot through changed, the sequence raised by one (ref_level and unit.power are
// shapes_data, §2d step 1), and a unit change is a schema change. The test writes DBUV from the DBM the bench keeps.
TEST_F(FshHardware, AFshContinuousStatusPollSeesADisplayChange) {
  open(300ms);
  auto const before = device_->read({Id{"ref_level"}, Id{"display.range"}, Id{"unit.power"}}, progress_);
  ASSERT_TRUE(before.has_value()) << before.error().message;
  double const ref0 = std::get<double>(*find(*before, "ref_level"));
  double const range0 = std::get<double>(*find(*before, "display.range"));
  std::string const unit0 = std::get<std::string>(*find(*before, "unit.power"));
  ASSERT_EQ(unit0, "DBM") << "the bench unit is DBM; every test restores the unit it found";
  std::printf("[M] display values at the start: ref_level %s, display.range %s, unit %s\n",
              show(*find(*before, "ref_level")).c_str(), show(*find(*before, "display.range")).c_str(), unit0.c_str());
  // TearDown writes these back, also when one of the test's asserts fails before the changes end.
  restore_ = {"UNIT:POW " + unit0, "DISP:TRAC:Y:RLEV " + scpi_number(ref0), "DISP:TRAC:Y " + scpi_number(range0)};

  // The first watch: the poll reads the values the session found and reports nothing.
  std::this_thread::sleep_for(400ms);
  BenchSink first;
  first.idle_after_frames(1);
  first.stop_in(20s);
  auto const first_done = device_->acquire(first);
  ASSERT_TRUE(first_done.has_value()) << (first_done ? "" : first_done.error().message);
  ASSERT_EQ(first.frames().size(), 1u);
  EXPECT_TRUE(first.changed().empty()) << "the first poll reports the values as found";
  auto const sequence = first.frames()[0]->settings_sequence;

  // A second connection changes the display values and the unit (M5: the FSH accepts it while one connection is open).
  {
    auto second = transport::TcpSocket::connect(*host_name_, 5555, 3s);
    ASSERT_TRUE(second.has_value()) << second.error().message;
    ASSERT_TRUE(second->write("DISP:TRAC:Y:RLEV -40\n").has_value());
    ASSERT_TRUE(second->write("DISP:TRAC:Y 80\n").has_value());
    ASSERT_TRUE(second->write("UNIT:POW DBUV\n").has_value());
  }

  std::this_thread::sleep_for(400ms);
  BenchSink middle;
  middle.idle_after_frames(1);
  middle.stop_in(20s);
  auto const middle_done = device_->acquire(middle);
  ASSERT_TRUE(middle_done.has_value()) << (middle_done ? "" : middle_done.error().message);
  auto const changed = middle.changed();
  ASSERT_EQ(changed.size(), 1u) << "the poll that reads the change reports it once";
  ASSERT_NE(find(changed[0], "ref_level"), nullptr);
  ASSERT_NE(find(changed[0], "display.range"), nullptr);
  ASSERT_NE(find(changed[0], "unit.power"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0], "ref_level")), 66.99) << "−40 dBm converts to 66.99 dBµV (M11)";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(changed[0], "display.range")), 80.0);
  EXPECT_EQ(show(*find(changed[0], "unit.power")), "DBUV");
  ASSERT_EQ(middle.frames().size(), 1u);
  EXPECT_EQ(middle.frames()[0]->settings_sequence, sequence + 1) << "ref_level is shapes_data: the sequence rises first";

  // The next poll, unchanged, reports nothing.
  std::this_thread::sleep_for(400ms);
  BenchSink third;
  third.idle_after_frames(1);
  third.stop_in(20s);
  auto const third_done = device_->acquire(third);
  ASSERT_TRUE(third_done.has_value()) << (third_done ? "" : third_done.error().message);
  EXPECT_TRUE(third.changed().empty()) << "the next poll reports nothing";
  ASSERT_EQ(third.frames().size(), 1u);
}

} // namespace
