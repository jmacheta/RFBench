// The hardware tests of doc/plugins/rsa.md §5 and doc/development/hardware_bench.md: the RSA507A on this bench, through the vendor library
// wrapped in a bench guard. They skip unless RFBENCH_HARDWARE=1, and a test whose RSA is not found skips with a message naming it.
// ARsaSeesTheTrackingResponseAndItFollowsTheGeneratorLevel (level 2) skips unless RFBENCH_RSA_LOOPBACK_DB names the tracking
// generator's attenuation into the unit's own input. The generator stays at or below -20 dBm; the GNSS antenna power stays off;
// every output is off at the end of a test, also on failure.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <charconv>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/transport/usb_serial.hpp"

#include "rsa_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::rsa;
using namespace std::chrono_literals;
using steady_time = std::chrono::steady_clock::time_point;
namespace v = vendor;

bool hardware_requested() {
  char const *value = std::getenv("RFBENCH_HARDWARE"); // NOLINT(concurrency-mt-unsafe)
  return value != nullptr && std::string_view{value} == "1";
}

// ---- the bench guard (§5) ----

// Wraps and logs TRKGEN_SetEnable, TRKGEN_SetOutputLevel, GNSS_SetAntennaPower, DEVICE_Stop and DEVICE_Disconnect; refuses a generator level
// above -20 dBm and the GNSS antenna power on.
struct Guard {
  Api real;
  std::mutex mutex;
  std::vector<std::string> log;
  std::vector<std::string> refusals;
  std::vector<double> stop_ms;

  void note(std::string entry) {
    std::scoped_lock const lock{mutex};
    log.push_back(std::move(entry));
  }
  void refuse(std::string entry) {
    std::scoped_lock const lock{mutex};
    log.push_back("REFUSED " + entry);
    refusals.push_back(std::move(entry));
  }
  [[nodiscard]] std::vector<std::string> entries() {
    std::scoped_lock const lock{mutex};
    return log;
  }
  [[nodiscard]] bool refused() {
    std::scoped_lock const lock{mutex};
    return !refusals.empty();
  }
};

Guard &guard() {
  static Guard instance;
  return instance;
}

v::ReturnStatus guarded_enable(bool on) {
  guard().note(std::string{"TRKGEN_SetEnable("} + (on ? "true" : "false") + ")");
  return guard().real.TRKGEN_SetEnable(on);
}
v::ReturnStatus guarded_level(double dbm) {
  if (!(dbm <= -20.0)) {
    guard().refuse("TRKGEN_SetOutputLevel(" + std::to_string(dbm) + ")");
    return v::errorParameter;
  }
  guard().note("TRKGEN_SetOutputLevel(" + std::to_string(dbm) + ")");
  return guard().real.TRKGEN_SetOutputLevel(dbm);
}
v::ReturnStatus guarded_gnss(bool on) {
  if (on) {
    guard().refuse("GNSS_SetAntennaPower(true)");
    return v::errorParameter;
  }
  guard().note("GNSS_SetAntennaPower(false)");
  return guard().real.GNSS_SetAntennaPower(false);
}
v::ReturnStatus guarded_stop() {
  auto const start = std::chrono::steady_clock::now();
  guard().note("DEVICE_Stop");
  auto const status = guard().real.DEVICE_Stop();
  std::scoped_lock const lock{guard().mutex};
  guard().stop_ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
  return status;
}
v::ReturnStatus guarded_disconnect() {
  guard().note("DEVICE_Disconnect");
  return guard().real.DEVICE_Disconnect();
}

Api guarded(Api real) {
  guard().real = real;
  {
    std::scoped_lock const lock{guard().mutex};
    guard().log.clear();
    guard().refusals.clear();
    guard().stop_ms.clear();
  }
  real.TRKGEN_SetEnable = &guarded_enable;
  real.TRKGEN_SetOutputLevel = &guarded_level;
  real.GNSS_SetAntennaPower = &guarded_gnss;
  real.DEVICE_Stop = &guarded_stop;
  real.DEVICE_Disconnect = &guarded_disconnect;
  return real;
}

// ---- helpers ----

class BenchSink final : public Sink {
public:
  void report(double fraction, std::string_view) override {
    std::scoped_lock const lock{mutex_};
    ++reports_;
  }
  void busy_until(steady_time, std::string_view) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override {
    std::function<StopReason()> script;
    {
      std::scoped_lock const lock{mutex_};
      script = script_;
    }
    return script ? script() : StopReason::none;
  }
  void frame(Frame frame) override {
    std::scoped_lock const lock{mutex_};
    frames_.push_back(std::move(frame));
  }
  void changed(Values, std::uint64_t) override {}
  void schema_changed() override {}

  void script(std::function<StopReason()> script) {
    std::scoped_lock const lock{mutex_};
    script_ = std::move(script);
  }
  void pause_after_frames(std::size_t count) {
    script([this, count] { return frames().size() >= count ? StopReason::pause : StopReason::none; });
  }
  void pause_after_reports(std::size_t count) {
    script([this, count] { return reports() >= count ? StopReason::pause : StopReason::none; });
  }
  [[nodiscard]] std::vector<Frame> frames() const {
    std::scoped_lock const lock{mutex_};
    return frames_;
  }
  [[nodiscard]] std::size_t reports() const {
    std::scoped_lock const lock{mutex_};
    return reports_;
  }

private:
  mutable std::mutex mutex_;
  std::function<StopReason()> script_;
  std::vector<Frame> frames_;
  std::size_t reports_ = 0;
};

class QuietHost final : public Host {
public:
  void log(Level, std::string) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

double real_of(Values const &values, std::string_view id) {
  for (auto const &[value_id, value] : values) {
    if (value_id == id && std::holds_alternative<double>(value)) {
      return std::get<double>(value);
    }
  }
  return std::nan("");
}

Value const *find(Values const &values, std::string_view id) {
  for (auto const &[value_id, value] : values) {
    if (value_id == id) {
      return &value;
    }
  }
  return nullptr;
}

struct Stats {
  double min = 0, max = 0, median = 0;
  std::size_t argmax = 0;
  bool finite = true;
};

Stats stats_of(Frame const &frame) {
  auto data = std::get<std::vector<float>>(frame.channels.at(0).data);
  Stats s;
  s.argmax = static_cast<std::size_t>(std::ranges::max_element(data) - data.begin());
  s.finite = std::ranges::all_of(data, [](float x) { return std::isfinite(x); });
  std::ranges::sort(data);
  s.min = static_cast<double>(data.front());
  s.max = static_cast<double>(data.back());
  s.median = static_cast<double>(data[data.size() / 2]);
  return s;
}

class RsaHardware : public testing::Test {
protected:
  void SetUp() override {
    if (!hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    auto real = load_vendor_library(library_candidates());
    ASSERT_TRUE(real.has_value()) << real.error().message;
    api_ = guarded(*real);
    for (auto const &usb : transport::list_usb_devices()) {
      if (usb.vendor_id == 0x0699 && usb.product.starts_with("RSA") && !usb.serial.empty()) {
        serial_ = usb.serial;
        break;
      }
    }
    if (serial_.empty()) {
      GTEST_SKIP() << "no RSA (USB 0699, product RSA*) on the bus"; // level 1 skips when the instrument is absent
    }
    ready_ = true;
  }

  // Every output off, the device closed and the disconnect finished, also when the test failed (hardware_bench.md rule 4).
  void TearDown() override {
    if (!ready_) {
      return;
    }
    if (device_) {
      BenchSink quiet;
      (void)device_->write({{Id{"generator.output"}, Value{false}}}, quiet);
      device_.reset();
    }
    runner_.reset();
    EXPECT_TRUE(wait_until_released(30s)) << "the disconnect did not end";
    EXPECT_FALSE(guard().refused()) << "the bench guard refused a call";
    EXPECT_FALSE(claimed_serial().has_value());
  }

  Result<std::unique_ptr<Device>> open_device() { return open_rsa(api_, serial_, host_, sink_, clock_); }
  void open() {
    auto opened = open_device();
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device_ = std::move(*opened);
  }

  // A write that must not reject anything; the outcomes are printed when they are not "applied".
  std::optional<WriteReport> write_ok(Values changes, char const *what = "") {
    auto report = device_->write(changes, sink_);
    EXPECT_TRUE(report.has_value()) << what << ": " << (report ? "" : report.error().message);
    if (!report) {
      return std::nullopt;
    }
    for (auto const &r : report->results) {
      EXPECT_NE(r.outcome, Outcome::rejected) << what << ": " << r.id << ": " << r.message;
      if (r.outcome == Outcome::coerced) {
        std::printf("[coerced] %s %s\n", what, r.id.c_str());
      }
    }
    return *report;
  }

  // The first frame whose settings sequence is at least min_sequence, within limit.
  std::optional<Frame> next_frame(std::uint64_t min_sequence, std::chrono::seconds limit = 80s) {
    auto const end = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < end) {
      auto const have = sink_.frames().size();
      sink_.pause_after_frames(have + 1);
      auto const result = device_->acquire(sink_);
      EXPECT_TRUE(result.has_value()) << (result ? "" : result.error().message);
      if (!result) {
        return std::nullopt;
      }
      auto const frames = sink_.frames();
      if (frames.size() > have && frames.back().settings_sequence >= min_sequence) {
        return frames.back();
      }
    }
    ADD_FAILURE() << "no frame with settings sequence " << min_sequence << " in " << limit.count() << " s";
    return std::nullopt;
  }

  Api api_{};
  std::string serial_;
  bool ready_ = false;
  QuietHost host_;
  BenchSink sink_;
  SteadyClock clock_;
  std::unique_ptr<Device> device_;
  std::unique_ptr<DeviceRunner> runner_;
};

// Switches the generator off when the scope ends, also when the test fails.
class GeneratorOff {
public:
  explicit GeneratorOff(Device &device) : device_(device) {}
  ~GeneratorOff() {
    BenchSink quiet;
    (void)device_.write({{Id{"generator.output"}, Value{false}}}, quiet);
  }
  GeneratorOff(GeneratorOff const &) = delete;
  GeneratorOff &operator=(GeneratorOff const &) = delete;

private:
  Device &device_;
};

class RunnerRecorder final : public RunnerEvents {
public:
  void schema(Schema, Values, std::uint64_t) override {}
  void values(Values, std::uint64_t) override {}
  void frame(std::shared_ptr<Frame const> frame) override {
    {
      std::scoped_lock const lock{mutex_};
      ++frames_;
      last_ = std::move(frame);
    }
    cv_.notify_all();
  }
  void busy(std::optional<steady_time>, std::string) override {}
  void unresponsive(std::optional<steady_time>) override { unresponsive_ = true; }
  void progress(OperationId, double, std::string) override {
    {
      std::scoped_lock const lock{mutex_};
      ++progress_;
    }
    cv_.notify_all();
  }
  void closed(std::optional<Error> reason) override {
    {
      std::scoped_lock const lock{mutex_};
      ++closed_;
      if (reason) {
        close_error_ = reason->message;
        disconnected_ = reason->code == Code::disconnected;
      }
    }
    cv_.notify_all();
  }
  template <class Predicate> bool wait_for(Predicate &&predicate, std::chrono::milliseconds limit) {
    std::unique_lock lock{mutex_};
    return cv_.wait_for(lock, limit, std::forward<Predicate>(predicate));
  }
  std::mutex mutex_;
  std::condition_variable cv_;
  std::size_t frames_ = 0;
  std::size_t progress_ = 0;
  std::size_t closed_ = 0;
  std::atomic<bool> unresponsive_{false};
  bool disconnected_ = false;
  std::string close_error_;
  std::shared_ptr<Frame const> last_;
};

// The result of a runner write, waited for.
std::optional<WriteReport> runner_write(DeviceRunner &runner, RunnerRecorder &recorder, Values changes, std::chrono::milliseconds limit = 30s) {
  std::optional<Result<WriteReport>> done;
  runner.write(std::move(changes), [&](Result<WriteReport> r) {
    {
      std::scoped_lock const lock{recorder.mutex_};
      done = std::move(r);
    }
    recorder.cv_.notify_all();
  });
  if (!recorder.wait_for([&] { return done.has_value(); }, limit) || !done->has_value()) {
    return std::nullopt;
  }
  return **done;
}

TEST_F(RsaHardware, ARsaIsDiscovered) {
  int loads = 0;
  RsaDriver driver{[&]() -> Result<Api> {
                     ++loads;
                     return api_;
                   },
                   [] { return transport::list_usb_devices(); }};
  DiscoveryContext context;
  context.usb = transport::list_usb_devices();
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 1u);
  EXPECT_EQ(found[0].address, "rsa:" + serial_);
  EXPECT_EQ(found[0].serial, serial_);
  EXPECT_TRUE(found[0].label.starts_with("Tektronix RSA")) << found[0].label;
  EXPECT_FALSE(found[0].in_use);
  EXPECT_EQ(loads, 0);
}

TEST_F(RsaHardware, ARsaOpens) {
  open();
  auto const all = device_->read({}, sink_);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  EXPECT_EQ(std::get<std::string>(*find(*all, "info.model")), "RSA507A");
  EXPECT_EQ(std::get<std::string>(*find(*all, "info.serial")), serial_);
  // P5z: the open reads the device's state and changes nothing (rsa.md §2d), so the generator and the GNSS power are
  // what the device holds; the test prints them instead of expecting them off.
  std::printf("[open] generator.output %s, gnss.antenna_power %s\n", std::get<bool>(*find(*all, "generator.output")) ? "true" : "false",
              std::get<bool>(*find(*all, "gnss.antenna_power")) ? "true" : "false");
  auto const schema = device_->schema();
  std::printf("[open] %s fw=%s fpga=%s hw=%s api=%s\n", schema.device_label.c_str(), std::get<std::string>(*find(*all, "info.firmware")).c_str(),
              std::get<std::string>(*find(*all, "info.fpga")).c_str(), std::get<std::string>(*find(*all, "info.hardware")).c_str(),
              std::get<std::string>(*find(*all, "info.api_version")).c_str());
  for (auto const &p : schema.parameters) {
    if (p.id == "sweep.center") {
      EXPECT_DOUBLE_EQ(p.ranges.at(0).min, 9e3);
      EXPECT_DOUBLE_EQ(p.ranges.at(0).max, 7.5e9);
    }
    if (p.id == "sweep.points") {
      EXPECT_GE(p.ranges.at(0).min, 801.0);
      std::printf("[open] points %g..%g\n", p.ranges.at(0).min, p.ranges.at(0).max);
    }
    if (p.id == "rbw" || p.id == "sweep.span") {
      std::printf("[open] %s %g..%g\n", p.id.c_str(), p.ranges.at(0).min, p.ranges.at(0).max);
    }
  }
  std::printf("[open] sweep.center %g, span %g, rbw %g, points %lld, reference %g\n", real_of(*all, "sweep.center"), real_of(*all, "sweep.span"),
              real_of(*all, "rbw"), static_cast<long long>(std::get<std::int64_t>(*find(*all, "sweep.points"))), real_of(*all, "ref_level"));
}

TEST_F(RsaHardware, ARsaSpectrumWithTheGeneratorOffShowsTheNoiseFloor) {
  open();
  auto const report = write_ok({{Id{"sweep.center"}, Value{1.05e9}},
                                {Id{"sweep.span"}, Value{100e6}},
                                {Id{"sweep.points"}, Value{std::int64_t{801}}},
                                {Id{"rbw"}, Value{100e3}},
                                {Id{"ref_level"}, Value{-30.0}},
                                {Id{"preamp"}, Value{false}}});
  ASSERT_TRUE(report.has_value());
  auto const frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  auto const s = stats_of(*frame);
  std::printf("[noise] min %.2f median %.2f max %.2f dBm, max-median %.2f dB, %zu points, sequence %llu\n", s.min, s.median, s.max,
              s.max - s.median, std::get<std::vector<float>>(frame->channels[0].data).size(),
              static_cast<unsigned long long>(frame->settings_sequence));
  EXPECT_TRUE(s.finite);
  EXPECT_GE(s.min, -105.0);
  EXPECT_LE(s.max, -65.0);
  EXPECT_LE(s.median, -75.0);
  EXPECT_LT(s.max - s.median, 12.0);
}

TEST_F(RsaHardware, ARsaSeesTheTrackingResponseAndItFollowsTheGeneratorLevel) {
  // Level 2: the tracking generator runs through the attenuator RFBENCH_RSA_LOOPBACK_DB names into the RF input (plan P5h).
  char const *loopback = std::getenv("RFBENCH_RSA_LOOPBACK_DB"); // NOLINT(concurrency-mt-unsafe)
  if (loopback == nullptr || std::string_view{loopback}.empty()) {
    GTEST_SKIP() << "RFBENCH_RSA_LOOPBACK_DB is not set (the tracking generator's attenuation into the RF input)";
  }
  std::string const attenuation{loopback};
  double loopback_db = 0;
  auto const parsed = std::from_chars(attenuation.data(), attenuation.data() + attenuation.size(), loopback_db);
  if (parsed.ec != std::errc{} || parsed.ptr != attenuation.data() + attenuation.size() || !(loopback_db >= 20.0)) {
    FAIL() << "RFBENCH_RSA_LOOPBACK_DB must be a number of at least 20 dB, got '" << attenuation << "'";
  }
  open();
  GeneratorOff off{*device_};
  ASSERT_TRUE(write_ok({{Id{"sweep.center"}, Value{1e9}},
                        {Id{"sweep.span"}, Value{10e6}},
                        {Id{"sweep.points"}, Value{std::int64_t{801}}},
                        {Id{"rbw"}, Value{100e3}},
                        {Id{"ref_level"}, Value{-30.0}}})
                  .has_value());
  auto report = write_ok({{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}}, "generator on");
  ASSERT_TRUE(report.has_value());
  auto frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  auto const at20 = stats_of(*frame);
  std::printf("[tracking -20 dBm] max %.2f median %.2f peak(max-median) %.2f dB: %s; the maximum is at point %zu of 801 (center is 400)\n", at20.max,
              at20.median, at20.max - at20.median, at20.max - at20.median > 10.0 ? "a peak" : "flat", at20.argmax);
  EXPECT_NEAR(at20.max, -20.0 - loopback_db, 6.0); // the peak at the generator level minus the attenuator (plan P5h)

  report = write_ok({{Id{"generator.level"}, Value{-30.0}}}, "level -30");
  ASSERT_TRUE(report.has_value());
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  auto const at30 = stats_of(*frame);
  std::printf("[tracking -30 dBm] max %.2f median %.2f; difference %.2f dB\n", at30.max, at30.median, at20.max - at30.max);
  EXPECT_NEAR(at20.max - at30.max, 10.0, 2.0);

  report = write_ok({{Id{"generator.output"}, Value{false}}}, "generator off");
  ASSERT_TRUE(report.has_value());
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  auto const off_stats = stats_of(*frame);
  std::printf("[tracking off] max %.2f median %.2f\n", off_stats.max, off_stats.median);
  EXPECT_LE(off_stats.max, at20.max - 20.0); // the noise peaks of RBW 100 kHz at reference level -30 dBm reach -75 dBm (measured)
  EXPECT_LT(off_stats.max - off_stats.median, 15.0);
}

TEST_F(RsaHardware, ARsaReadsBackTheSettingsAndRecordsTheCoercions) {
  open();
  // each write must come back as applied or coerced with the read-back value, never rejected
  auto const check_one = [&](Id const &id, Value value) {
    auto const report = device_->write({{id, value}}, sink_);
    ASSERT_TRUE(report.has_value()) << id << ": " << report.error().message;
    auto const &r = report->results.at(0);
    ASSERT_NE(r.outcome, Outcome::rejected) << id << ": " << r.message;
    auto const read = device_->read(std::vector<Id>{id}, sink_);
    ASSERT_TRUE(read.has_value());
    auto const &back = read->at(0).second;
    if (std::holds_alternative<double>(back)) {
      EXPECT_DOUBLE_EQ(std::get<double>(back), std::get<double>(r.value)) << id;
    } else {
      EXPECT_EQ(back.index(), r.value.index()) << id;
    }
    if (r.outcome == Outcome::coerced) {
      if (auto const *d = std::get_if<double>(&r.value)) {
        std::printf("[coerced] %s: wrote %.9g, read back %.9g\n", id.c_str(), std::get<double>(value), *d);
      } else {
        std::printf("[coerced] %s\n", id.c_str());
      }
    }
  };
  check_one("sweep.center", Value{1.0e9});
  check_one("sweep.span", Value{1e9});
  for (std::int64_t points : {801, 4001, 64001}) {
    check_one("sweep.points", Value{points});
  }
  for (double rbw : {10.0, 3e3, 1e6, 10e6}) {
    check_one("rbw", Value{rbw});
  }
  for (char const *window : {"kaiser", "mil_6db", "blackman_harris", "rectangle", "flat_top", "hann"}) {
    check_one("window", Value{std::string{window}});
  }
  check_one("ref_level", Value{-20.0});
  check_one("attenuation.auto", Value{false});
  check_one("attenuation", Value{10.0});
  check_one("preamp", Value{true});
  check_one("preamp", Value{false});
  for (char const *detector : {"peak", "neg_peak", "rms", "sample"}) {
    check_one("detector", Value{std::string{detector}});
  }

  // which of span and edges the library adjusts, and whether the grid is inclusive
  for (auto const &[center, span, points] : {std::tuple{1.0e9, 1e9, std::int64_t{801}}, std::tuple{1.0e9, 123456789.0, std::int64_t{4001}},
                                             std::tuple{2.5e9, 1e6, std::int64_t{64001}}}) {
    // the RBW goes first: a span below the RBW is refused (1103)
    ASSERT_TRUE(write_ok({{Id{"rbw"}, Value{10e3}}, {Id{"sweep.center"}, Value{center}}, {Id{"sweep.span"}, Value{span}}, {Id{"sweep.points"}, Value{points}}}).has_value());
    v::Spectrum_Settings s{};
    ASSERT_EQ(api_.SPECTRUM_GetSettings(&s), v::noError);
    std::printf("[grid] center %.1f span %.1f points %lld: span %.3f start %.3f stop %.3f (center-span/2 %.3f, center+span/2 %.3f) step %.6f, "
                "step*(points-1) %.3f vs stop-start %.3f => %s\n",
                center, span, static_cast<long long>(points), s.span, s.actualStartFreq, s.actualStopFreq, center - span / 2, center + span / 2,
                s.actualFreqStepSize, s.actualFreqStepSize * static_cast<double>(points - 1), s.actualStopFreq - s.actualStartFreq,
                std::abs(s.actualFreqStepSize * static_cast<double>(points - 1) - (s.actualStopFreq - s.actualStartFreq)) < 1e-6 * span
                    ? "inclusive"
                    : "not inclusive");
    EXPECT_NEAR(s.actualStartFreq, center - span / 2, span * 0.05);
    EXPECT_NEAR(s.actualStopFreq, center + span / 2, span * 0.05);
  }

  // a frame's axis equals the read-back
  auto const report = write_ok({{Id{"sweep.center"}, Value{1.05e9}},
                                {Id{"sweep.span"}, Value{100e6}},
                                {Id{"sweep.points"}, Value{std::int64_t{801}}},
                                {Id{"rbw"}, Value{100e3}},
                                {Id{"ref_level"}, Value{-30.0}}});
  ASSERT_TRUE(report.has_value());
  auto const frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  auto const read = device_->read(std::vector<Id>{"sweep.start", "sweep.stop", "sweep.points"}, sink_);
  ASSERT_TRUE(read.has_value());
  auto const &grid = std::get<Grid>(frame->x.points);
  EXPECT_DOUBLE_EQ(grid.start, real_of(*read, "sweep.start"));
  EXPECT_DOUBLE_EQ(grid.stop, real_of(*read, "sweep.stop"));
  EXPECT_EQ(grid.count, static_cast<std::uint32_t>(std::get<std::int64_t>(*find(*read, "sweep.points"))));
}

TEST_F(RsaHardware, ARsaCloseDuringAnAcquisitionReturnsWithin200Ms) {
  open();
  ASSERT_TRUE(write_ok({{Id{"sweep.center"}, Value{1.5e9}}, {Id{"sweep.span"}, Value{3e9}}, {Id{"sweep.points"}, Value{std::int64_t{801}}}}).has_value());
  RunnerRecorder recorder;
  runner_ = std::make_unique<DeviceRunner>(nullptr, std::move(device_), std::make_unique<QuietHost>(), recorder, clock_);
  guard().note("-- watch");
  runner_->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.progress_ >= 1; }, 20s)) << "no report from the acquisition";
  auto const start = std::chrono::steady_clock::now();
  runner_->close();
  auto const elapsed = std::chrono::steady_clock::now() - start;
  std::printf("[close] returned after %lld ms\n", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
  EXPECT_LT(elapsed, 200ms);
  runner_.reset();
  ASSERT_TRUE(wait_until_released(30s));
  auto const log = guard().entries();
  auto const index = [&](std::string const &entry) {
    auto const watch = std::find(log.begin(), log.end(), std::string{"-- watch"});
    auto const found = std::find(watch, log.end(), entry);
    return found - log.begin();
  };
  // P5z (device model §4, rsa.md §2d): the close ends the session only — it stops the plugin's own running
  // acquisition and disconnects, and switches no output off.
  auto const stop = index("DEVICE_Stop");
  auto const disconnect = index("DEVICE_Disconnect");
  EXPECT_LT(stop, disconnect);
  EXPECT_LT(disconnect, static_cast<std::ptrdiff_t>(log.size()));
  for (auto it = log.begin() + stop; it != log.end(); ++it) {
    EXPECT_FALSE(it->starts_with("TRKGEN_")) << "the close switched the generator: " << *it;
  }
  open(); // the next open succeeds
}

TEST_F(RsaHardware, ARsaWriteDuringAnAcquisitionAbortsItAndTheNextFrameCarriesTheNewSettings) {
  open();
  ASSERT_TRUE(write_ok({{Id{"sweep.center"}, Value{1.5e9}}, {Id{"sweep.span"}, Value{3e9}}, {Id{"sweep.points"}, Value{std::int64_t{801}}}}).has_value());
  sink_.pause_after_reports(1);
  ASSERT_TRUE(device_->acquire(sink_).has_value());
  ASSERT_GE(sink_.reports(), 1u);
  auto const stops_before = guard().stop_ms.size();
  auto const start = std::chrono::steady_clock::now();
  auto const report = write_ok({{Id{"sweep.span"}, Value{1e9}}});
  auto const elapsed = std::chrono::steady_clock::now() - start;
  ASSERT_TRUE(report.has_value());
  std::printf("[write during acquisition] write %lld ms; DEVICE_Stop with the acquisition pending %.1f ms\n",
              static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()),
              guard().stop_ms.size() > stops_before ? guard().stop_ms.back() : -1.0);
  EXPECT_LT(elapsed, 2s);
  auto const frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->settings_sequence, report->settings_sequence);
  auto const &grid = std::get<Grid>(frame->x.points);
  EXPECT_NEAR(grid.stop - grid.start, 1e9, 1e7);
}

TEST_F(RsaHardware, ARsaReadDuringAnAcquisitionWaitsKeepsTheFrameAndTimesTheAcquisition) {
  open();
  struct Case {
    double rbw;
    std::int64_t points;
  };
  for (Case c : {Case{100e3, 801}, Case{10.0, 801}, Case{3e3, 801}, Case{1e6, 801}, Case{10e6, 801}, Case{100e3, 4001}, Case{100e3, 64001}}) {
    auto const report = write_ok({{Id{"sweep.center"}, Value{1.05e9}},
                                  {Id{"sweep.span"}, Value{1e9}},
                                  {Id{"rbw"}, Value{c.rbw}},
                                  {Id{"sweep.points"}, Value{c.points}},
                                  {Id{"ref_level"}, Value{-30.0}}});
    ASSERT_TRUE(report.has_value());
    auto const frames_before = sink_.frames().size();
    sink_.pause_after_reports(sink_.reports() + 1);
    auto const started = std::chrono::steady_clock::now();
    ASSERT_TRUE(device_->acquire(sink_).has_value());
    // does one Get block while the acquisition is pending?
    double center = 0;
    auto const get_start = std::chrono::steady_clock::now();
    ASSERT_EQ(api_.CONFIG_GetCenterFreq(&center), v::noError);
    auto const get_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - get_start).count();
    // a read waits for the acquisition and keeps the frame
    sink_.script({});
    auto const read_start = std::chrono::steady_clock::now();
    auto const read = device_->read(std::vector<Id>{"sweep.center"}, sink_);
    ASSERT_TRUE(read.has_value()) << read.error().message;
    auto const total = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    auto const read_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - read_start).count();
    sink_.pause_after_frames(frames_before + 1);
    ASSERT_TRUE(device_->acquire(sink_).has_value());
    auto const frames = sink_.frames();
    ASSERT_GT(frames.size(), frames_before);
    EXPECT_EQ(std::get<Grid>(frames[frames_before].x.points).count, static_cast<std::uint32_t>(c.points));
    EXPECT_EQ(frames[frames_before].channels[0].data.index(), 0u);
    EXPECT_EQ(std::get<std::vector<float>>(frames[frames_before].channels[0].data).size(), static_cast<std::size_t>(c.points));
    EXPECT_LT(total, 600.0);
    std::printf("[acquisition] span 1 GHz rbw %g points %lld: duration %.2f s (read waited %.2f s); a Get while pending took %.1f ms%s\n", c.rbw,
                static_cast<long long>(c.points), total, read_s, get_ms, get_ms > 500.0 ? " (blocks)" : "");
  }
}

TEST_F(RsaHardware, ARsaRunsInARunnerForSixtySeconds) {
  open();
  ASSERT_TRUE(write_ok({{Id{"sweep.center"}, Value{1e9}},
                        {Id{"sweep.span"}, Value{10e6}},
                        {Id{"sweep.points"}, Value{std::int64_t{801}}},
                        {Id{"rbw"}, Value{100e3}},
                        {Id{"ref_level"}, Value{-30.0}}})
                  .has_value());
  RunnerRecorder recorder;
  runner_ = std::make_unique<DeviceRunner>(nullptr, std::move(device_), std::make_unique<QuietHost>(), recorder, clock_);
  auto const frames_now = [&] {
    std::scoped_lock const lock{recorder.mutex_};
    return recorder.frames_;
  };
  runner_->watch();
  auto const phase_start = std::chrono::steady_clock::now();
  std::this_thread::sleep_for(10s);
  auto const frames_after_10s = frames_now();
  std::printf("[runner] %zu frames in the first 10 s\n", frames_after_10s);
  EXPECT_GE(frames_after_10s, 2u);

  EXPECT_TRUE(runner_write(*runner_, recorder, {{Id{"rbw"}, Value{30e3}}}).has_value()) << "the write of rbw during acquisition";

  // the generator on for 10 s, off again (also by the scope guard when an assertion fails)
  {
    struct Off {
      DeviceRunner &runner;
      RunnerRecorder &recorder;
      ~Off() { (void)runner_write(runner, recorder, {{Id{"generator.output"}, Value{false}}}); }
    } off{*runner_, recorder};
    auto const on = runner_write(*runner_, recorder, {{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}});
    ASSERT_TRUE(on.has_value());
    std::this_thread::sleep_for(10s);
  }

  // continuous false for 25 s: no frame; single_sweep gives one
  auto const stopped = runner_write(*runner_, recorder, {{Id{"continuous"}, Value{false}}});
  ASSERT_TRUE(stopped.has_value());
  std::this_thread::sleep_for(2s); // an acquisition that was running finishes and delivers
  auto const frames_at_stop = frames_now();
  std::this_thread::sleep_for(23s);
  EXPECT_EQ(frames_now(), frames_at_stop) << "no frame while continuous is off";
  std::atomic<bool> single_done{false};
  runner_->run("single_sweep", {}, [&](Result<Values>) { single_done = true; });
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.frames_ > frames_at_stop; }, 15s)) << "single_sweep gave no frame";
  std::this_thread::sleep_for(2s);
  EXPECT_EQ(frames_now(), frames_at_stop + 1) << "single_sweep gives exactly one frame";
  EXPECT_FALSE(recorder.unresponsive_.load()) << "no unresponsive event";
  {
    std::scoped_lock const lock{recorder.mutex_};
    EXPECT_FALSE(recorder.disconnected_) << recorder.close_error_;
  }
  std::printf("[runner] %.1f s run, %zu frames\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - phase_start).count(), frames_now());
  runner_->close();
}

// P5z (device model §4, rsa.md §2d): the close ends the session only — the generator stays on as the device holds it
// and the next open reads it as the device's; the fixture's teardown switches the output off through the plugin.
TEST_F(RsaHardware, ARsaTeardownLeavesTheDeviceClosedAndReadsTheStateBack) {
  open();
  ASSERT_TRUE(write_ok({{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}}).has_value());
  device_.reset(); // closed with the generator on: the close ends the session only (rsa.md §2d)
  ASSERT_TRUE(wait_until_released(30s));
  auto const log = guard().entries();
  for (auto const &entry : log) {
    EXPECT_NE(entry, "TRKGEN_SetEnable(false)") << "the close switched the generator off";
    EXPECT_NE(entry, "GNSS_SetAntennaPower(false)") << "the close switched the GNSS power off";
  }

  open(); // the next open reads the device's state and changes nothing (rsa.md §2d)
  auto const all = device_->read({}, sink_);
  ASSERT_TRUE(all.has_value());
  EXPECT_TRUE(std::get<bool>(*find(*all, "generator.output"))) << "the close left the generator on and the open read it as the device's";
  std::printf("[teardown] gnss.antenna_power %s\n", std::get<bool>(*find(*all, "gnss.antenna_power")) ? "true" : "false");
  double level = 0;
  auto const status = api_.TRKGEN_GetOutputLevel(&level);
  std::printf("[teardown] TRKGEN_GetOutputLevel with the output on: status %d, %.2f dBm\n", static_cast<int>(status), level);
  // device_ stays open: the fixture's teardown switches the generator off (hardware_bench.md rule 4) and checks the claim ends.
}

} // namespace
