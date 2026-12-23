// The hardware tests of the rsa plugin: the RSA507A on this bench, through the vendor library wrapped in a bench guard.
// They skip unless RFBENCH_HARDWARE=1, and a test whose RSA is not found skips with a message naming it. The advanced
// tests (label hardware_rf) — the noise floor, the tracking response and the two tests that switch the generator on —
// skip unless RFBENCH_RF_SETUP names the setup rsa_loopback_<dB>db (the tracking generator through that attenuation
// into the unit's own input, at least 20 dB). The generator stays at or below -20 dBm; the GNSS antenna power stays
// off; every output is off at the end of a test, also on failure.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstdlib>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <ranges>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/test_support/hw_tiers.hpp"
#include "rfbench/transport/usb_serial.hpp"

#include "rfbench/plugins/rsa/rsa_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::rsa;
using namespace std::chrono_literals;
using SteadyTime = std::chrono::steady_clock::time_point;
namespace v = vendor;

// ---- the bench guard ----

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

v::ReturnStatus guarded_enable(bool enabled) {
  guard().note(std::string{"TRKGEN_SetEnable("} + (enabled ? "true" : "false") + ")");
  return guard().real.TRKGEN_SetEnable(enabled);
}
v::ReturnStatus guarded_level(double dbm) {
  if(!(dbm <= -20.0)) {
    guard().refuse("TRKGEN_SetOutputLevel(" + std::to_string(dbm) + ")");
    return v::errorParameter;
  }
  guard().note("TRKGEN_SetOutputLevel(" + std::to_string(dbm) + ")");
  return guard().real.TRKGEN_SetOutputLevel(dbm);
}
v::ReturnStatus guarded_gnss(bool enabled) {
  if(enabled) {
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
  void report([[maybe_unused]] double fraction, [[maybe_unused]] std::string_view note) override {
    std::scoped_lock const lock{mutex};
    ++report_count;
  }
  void busy_until([[maybe_unused]] SteadyTime end, [[maybe_unused]] std::string_view note) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override {
    std::function<StopReason()> script;
    {
      std::scoped_lock const lock{mutex};
      script = stop_script;
    }
    return script ? script() : StopReason::none;
  }
  void frame(Frame frame) override {
    std::scoped_lock const lock{mutex};
    received_frames.push_back(std::move(frame));
  }
  void changed([[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t sequence) override {}
  void schema_changed() override {}

  void script(std::function<StopReason()> script) {
    std::scoped_lock const lock{mutex};
    stop_script = std::move(script);
  }
  void pause_after_frames(std::size_t count) {
    script([this, count] { return frames().size() >= count ? StopReason::pause : StopReason::none; });
  }
  void pause_after_reports(std::size_t count) {
    script([this, count] { return reports() >= count ? StopReason::pause : StopReason::none; });
  }
  [[nodiscard]] std::vector<Frame> frames() const {
    std::scoped_lock const lock{mutex};
    return received_frames;
  }
  [[nodiscard]] std::size_t reports() const {
    std::scoped_lock const lock{mutex};
    return report_count;
  }

private:
  mutable std::mutex mutex;
  std::function<StopReason()> stop_script;
  std::vector<Frame> received_frames;
  std::size_t report_count = 0;
};

class QuietHost final : public Host {
public:
  void log([[maybe_unused]] Level level, [[maybe_unused]] std::string message) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

double real_of(Values const &values, std::string_view id) {
  for(auto const &[value_id, value] : values) {
    if(value_id == id && std::holds_alternative<double>(value)) {
      return std::get<double>(value);
    }
  }
  return std::nan("");
}

Value const *find(Values const &values, std::string_view id) {
  for(auto const &[value_id, value] : values) {
    if(value_id == id) {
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
  Stats stats;
  stats.argmax = static_cast<std::size_t>(std::ranges::max_element(data) - data.begin());
  stats.finite = std::ranges::all_of(data, [](float value) { return std::isfinite(value); });
  std::ranges::sort(data);
  stats.min = static_cast<double>(data.front());
  stats.max = static_cast<double>(data.back());
  stats.median = static_cast<double>(data[data.size() / 2]);
  return stats;
}

class RsaHardware : public testing::Test {
protected:
  void SetUp() override {
    if(!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    auto real = load_vendor_library(library_candidates());
    ASSERT_TRUE(real.has_value()) << real.error().message;
    api = guarded(*real);
    for(auto const &usb : transport::list_usb_devices()) {
      if(usb.vendor_id == 0x0699 && usb.product.starts_with("RSA") && !usb.serial.empty()) {
        serial = usb.serial;
        break;
      }
    }
    if(serial.empty()) {
      GTEST_SKIP() << "no RSA (USB 0699, product RSA*) on the bus"; // the basic tier skips when the instrument is absent
    }
    ready = true;
  }

  // Every output off, the device closed and the disconnect finished, also when the test failed.
  void TearDown() override {
    if(!ready) {
      return;
    }
    if(device != nullptr) {
      BenchSink quiet;
      std::ignore = device->write({{Id{"generator.output"}, Value{false}}}, quiet);
      device.reset();
    }
    runner.reset();
    EXPECT_TRUE(wait_until_released(30s)) << "the disconnect did not end";
    EXPECT_FALSE(guard().refused()) << "the bench guard refused a call";
    EXPECT_FALSE(claimed_serial().has_value());
  }

  Result<std::unique_ptr<Device>> open_device() { return open_rsa(api, serial, host, sink, clock); }
  void open() {
    auto opened = open_device();
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device = std::move(*opened);
  }

  // A write that must not reject anything; the outcomes are printed when they are not "applied".
  std::optional<WriteReport> write_ok(Values const &changes, char const *what = "") {
    auto report = device->write(changes, sink);
    EXPECT_TRUE(report.has_value()) << what << ": " << (report.has_value() ? "" : report.error().message);
    if(!report.has_value()) {
      return std::nullopt;
    }
    for(auto const &result : report->results) {
      EXPECT_NE(result.outcome, Outcome::rejected) << what << ": " << result.id << ": " << result.message;
      if(result.outcome == Outcome::coerced) {
        std::println("[coerced] {} {}", what, result.id);
      }
    }
    return *report;
  }

  // The first frame whose settings sequence is at least min_sequence, within limit.
  std::optional<Frame> next_frame(std::uint64_t min_sequence, std::chrono::seconds limit = 80s) {
    auto const end = std::chrono::steady_clock::now() + limit;
    while(std::chrono::steady_clock::now() < end) {
      auto const have = sink.frames().size();
      sink.pause_after_frames(have + 1);
      auto const result = device->acquire(sink);
      EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
      if(!result.has_value()) {
        return std::nullopt;
      }
      auto const frames = sink.frames();
      if(frames.size() > have && frames.back().settings_sequence >= min_sequence) {
        return frames.back();
      }
    }
    ADD_FAILURE() << "no frame with settings sequence " << min_sequence << " in " << limit.count() << " s";
    return std::nullopt;
  }

  Api api{};
  std::string serial;
  bool ready = false;
  QuietHost host;
  BenchSink sink;
  SteadyClock clock;
  std::unique_ptr<Device> device;
  std::unique_ptr<DeviceRunner> runner;
};

// Switches the generator off when the scope ends, also when the test fails.
class GeneratorOff {
public:
  explicit GeneratorOff(Device &device) : device(device) {}
  ~GeneratorOff() {
    BenchSink quiet;
    std::ignore = device.write({{Id{"generator.output"}, Value{false}}}, quiet);
  }
  GeneratorOff(GeneratorOff const &) = delete;
  GeneratorOff &operator=(GeneratorOff const &) = delete;
  GeneratorOff(GeneratorOff &&) = delete;
  GeneratorOff &operator=(GeneratorOff &&) = delete;

private:
  Device &device;
};

class RunnerRecorder : public RunnerEvents {
public:
  void schema([[maybe_unused]] Schema schema, [[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {}
  void values([[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {}
  void frame(std::shared_ptr<Frame const> frame) override {
    {
      std::scoped_lock const lock{mutex};
      ++frame_count;
      last_frame = std::move(frame);
    }
    cv.notify_all();
  }
  void busy([[maybe_unused]] std::optional<SteadyTime> until, [[maybe_unused]] std::string note) override {}
  void unresponsive([[maybe_unused]] std::optional<SteadyTime> since) override { unresponsive_seen = true; }
  void progress([[maybe_unused]] OperationId operation, [[maybe_unused]] double fraction, [[maybe_unused]] std::string note) override {
    {
      std::scoped_lock const lock{mutex};
      ++progress_count;
    }
    cv.notify_all();
  }
  void closed(std::optional<Error> reason) override {
    {
      std::scoped_lock const lock{mutex};
      ++closed_count;
      if(reason.has_value()) {
        close_error = reason->message;
        disconnected = reason->code == Code::disconnected;
      }
    }
    cv.notify_all();
  }
  template <class Predicate> bool wait_for(Predicate &&predicate, std::chrono::milliseconds limit) {
    std::unique_lock lock{mutex};
    return cv.wait_for(lock, limit, std::forward<Predicate>(predicate));
  }
  std::mutex mutex;
  std::condition_variable cv;
  std::size_t frame_count = 0;
  std::size_t progress_count = 0;
  std::size_t closed_count = 0;
  std::atomic<bool> unresponsive_seen{false};
  bool disconnected = false;
  std::string close_error;
  std::shared_ptr<Frame const> last_frame;
};

// The result of a runner write, waited for.
std::optional<WriteReport> runner_write(DeviceRunner &runner, RunnerRecorder &recorder, Values changes, std::chrono::milliseconds limit = 30s) {
  std::optional<Result<WriteReport>> done;
  runner.write(std::move(changes), [&](Result<WriteReport> result) {
    {
      std::scoped_lock const lock{recorder.mutex};
      done = std::move(result);
    }
    recorder.cv.notify_all();
  });
  if(!recorder.wait_for([&] { return done.has_value(); }, limit) || !done->has_value()) {
    return std::nullopt;
  }
  return **done;
}

TEST_F(RsaHardware, ARsaIsDiscovered) {
  int loads = 0;
  RsaDriver driver{[&]() -> Result<Api> {
                     ++loads;
                     return api;
                   },
                   [] { return transport::list_usb_devices(); }};
  DiscoveryContext context;
  context.usb = transport::list_usb_devices();
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].address, "rsa:" + serial);
  EXPECT_EQ(found[0].serial, serial);
  EXPECT_TRUE(found[0].label.starts_with("Tektronix RSA")) << found[0].label;
  EXPECT_FALSE(found[0].in_use);
  EXPECT_EQ(loads, 0);
}

TEST_F(RsaHardware, ARsaOpens) {
  open();
  auto const all = device->read({}, sink);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  EXPECT_EQ(std::get<std::string>(*find(*all, "info.model")), "RSA507A");
  EXPECT_EQ(std::get<std::string>(*find(*all, "info.serial")), serial);
  // The open reads the device's state and changes nothing, so the generator and the GNSS power are what the device
  // holds; the test prints them instead of expecting them off.
  std::println("[open] generator.output {}, gnss.antenna_power {}", std::get<bool>(*find(*all, "generator.output")) ? "true" : "false",
               std::get<bool>(*find(*all, "gnss.antenna_power")) ? "true" : "false");
  auto const schema = device->schema();
  std::println("[open] {} fw={} fpga={} hw={} api={}", schema.device_label, std::get<std::string>(*find(*all, "info.firmware")),
               std::get<std::string>(*find(*all, "info.fpga")), std::get<std::string>(*find(*all, "info.hardware")),
               std::get<std::string>(*find(*all, "info.api_version")));
  for(auto const &parameter : schema.parameters) {
    if(parameter.id == "sweep.center") {
      EXPECT_DOUBLE_EQ(parameter.ranges.at(0).min, 9e3);
      EXPECT_DOUBLE_EQ(parameter.ranges.at(0).max, 7.5e9);
    }
    if(parameter.id == "sweep.points") {
      EXPECT_GE(parameter.ranges.at(0).min, 801.0);
      std::println("[open] points {}..{}", parameter.ranges.at(0).min, parameter.ranges.at(0).max);
    }
    if(parameter.id == "rbw" || parameter.id == "sweep.span") {
      std::println("[open] {} {}..{}", parameter.id, parameter.ranges.at(0).min, parameter.ranges.at(0).max);
    }
  }
  std::println("[open] sweep.center {:g}, span {:g}, rbw {:g}, points {}, reference {:g}", real_of(*all, "sweep.center"), real_of(*all, "sweep.span"),
               real_of(*all, "rbw"), std::get<std::int64_t>(*find(*all, "sweep.points")), real_of(*all, "ref_level"));
}

// The advanced tier: the floor bounds are an assertion on what the RF input sees, so the test runs only with the setup
// rsa_loopback_<dB>db (the tracking generator through that attenuation into the input; the generator stays off).
TEST_F(RsaHardware, ARsaSpectrumWithTheGeneratorOffShowsTheNoiseFloor) {
  if(!test_support::rf_setup_parameter("rsa_loopback_", "db").has_value()) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP does not name rsa_loopback_<dB>db (the tracking generator through that attenuation into the RF input)";
  }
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
  auto const stats = stats_of(*frame);
  std::println("[noise] min {:.2f} median {:.2f} max {:.2f} dBm, max-median {:.2f} dB, {} points, sequence {}", stats.min, stats.median, stats.max,
               stats.max - stats.median, std::get<std::vector<float>>(frame->channels[0].data).size(),
               static_cast<unsigned long long>(frame->settings_sequence));
  EXPECT_TRUE(stats.finite);
  EXPECT_GE(stats.min, -105.0);
  EXPECT_LE(stats.max, -65.0);
  EXPECT_LE(stats.median, -75.0);
  EXPECT_LT(stats.max - stats.median, 12.0);
}

// The advanced tier: the setup rsa_loopback_<dB>db names the tracking generator's attenuation into the RF input.
TEST_F(RsaHardware, ARsaSeesTheTrackingResponseAndItFollowsTheGeneratorLevel) {
  auto const loopback = test_support::rf_setup_parameter("rsa_loopback_", "db");
  if(!loopback.has_value()) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP does not name rsa_loopback_<dB>db (the tracking generator through that attenuation into the RF input)";
  }
  if(*loopback < 20.0) {
    FAIL() << "the rsa_loopback setup must name at least 20 dB of attenuation, got " << *loopback;
  }
  double const loopback_db = *loopback;
  open();
  GeneratorOff const off{*device};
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
  std::println("[tracking -20 dBm] max {:.2f} median {:.2f} peak(max-median) {:.2f} dB: {}; the maximum is at point {} of 801 (center is 400)",
               at20.max, at20.median, at20.max - at20.median, at20.max - at20.median > 10.0 ? "a peak" : "flat", at20.argmax);
  EXPECT_NEAR(at20.max, -20.0 - loopback_db, 6.0); // the peak at the generator level minus the attenuator

  report = write_ok({{Id{"generator.level"}, Value{-30.0}}}, "level -30");
  ASSERT_TRUE(report.has_value());
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  auto const at30 = stats_of(*frame);
  std::println("[tracking -30 dBm] max {:.2f} median {:.2f}; difference {:.2f} dB", at30.max, at30.median, at20.max - at30.max);
  EXPECT_NEAR(at20.max - at30.max, 10.0, 2.0);

  report = write_ok({{Id{"generator.output"}, Value{false}}}, "generator off");
  ASSERT_TRUE(report.has_value());
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  auto const off_stats = stats_of(*frame);
  std::println("[tracking off] max {:.2f} median {:.2f}", off_stats.max, off_stats.median);
  EXPECT_LE(off_stats.max, at20.max - 20.0); // the noise peaks of RBW 100 kHz at reference level -30 dBm reach -75 dBm (measured)
  EXPECT_LT(off_stats.max - off_stats.median, 15.0);
}

TEST_F(RsaHardware, ARsaReadsBackTheSettingsAndRecordsTheCoercions) {
  open();
  // each write must come back as applied or coerced with the read-back value, never rejected
  auto const check_one = [&](Id const &id, Value value) {
    auto const report = device->write({{id, value}}, sink);
    ASSERT_TRUE(report.has_value()) << id << ": " << report.error().message;
    auto const &result = report->results.at(0);
    ASSERT_NE(result.outcome, Outcome::rejected) << id << ": " << result.message;
    auto const read = device->read(std::vector<Id>{id}, sink);
    ASSERT_TRUE(read.has_value());
    auto const &back = read->at(0).second;
    if(std::holds_alternative<double>(back)) {
      EXPECT_DOUBLE_EQ(std::get<double>(back), std::get<double>(result.value)) << id;
    } else {
      EXPECT_EQ(back.index(), result.value.index()) << id;
    }
    if(result.outcome == Outcome::coerced) {
      if(auto const *level = std::get_if<double>(&result.value); level != nullptr) {
        std::println("[coerced] {}: wrote {:.9g}, read back {:.9g}", id, std::get<double>(value), *level);
      } else {
        std::println("[coerced] {}", id);
      }
    }
  };
  check_one("sweep.center", Value{1.0e9});
  check_one("sweep.span", Value{1e9});
  for(std::int64_t points : {801, 4001, 64001}) {
    check_one("sweep.points", Value{points});
  }
  for(double rbw : {10.0, 3e3, 1e6, 10e6}) {
    check_one("rbw", Value{rbw});
  }
  for(char const *window : {"kaiser", "mil_6db", "blackman_harris", "rectangle", "flat_top", "hann"}) {
    check_one("window", Value{std::string{window}});
  }
  check_one("ref_level", Value{-20.0});
  check_one("attenuation.auto", Value{false});
  check_one("attenuation", Value{10.0});
  check_one("preamp", Value{true});
  check_one("preamp", Value{false});
  for(char const *detector : {"peak", "neg_peak", "rms", "sample"}) {
    check_one("detector", Value{std::string{detector}});
  }

  // which of span and edges the library adjusts, and whether the grid is inclusive
  for(auto const &[center, span, points] :
      {std::tuple{1.0e9, 1e9, std::int64_t{801}}, std::tuple{1.0e9, 123456789.0, std::int64_t{4001}}, std::tuple{2.5e9, 1e6, std::int64_t{64001}}}) {
    // the RBW goes first: a span below the RBW is refused (1103)
    ASSERT_TRUE(
        write_ok(
            {{Id{"rbw"}, Value{10e3}}, {Id{"sweep.center"}, Value{center}}, {Id{"sweep.span"}, Value{span}}, {Id{"sweep.points"}, Value{points}}})
            .has_value());
    v::Spectrum_Settings device_settings{};
    ASSERT_EQ(api.SPECTRUM_GetSettings(&device_settings), v::noError);
    std::println("[grid] center {:.1f} span {:.1f} points {}: span {:.3f} start {:.3f} stop {:.3f} (center-span/2 {:.3f}, center+span/2 {:.3f}) step "
                 "{:.6f}, step*(points-1) {:.3f} vs stop-start {:.3f} => {}",
                 center, span, points, device_settings.span, device_settings.actualStartFreq, device_settings.actualStopFreq, center - (span / 2),
                 center + (span / 2), device_settings.actualFreqStepSize, device_settings.actualFreqStepSize * static_cast<double>(points - 1),
                 device_settings.actualStopFreq - device_settings.actualStartFreq,
                 std::abs((device_settings.actualFreqStepSize * static_cast<double>(points - 1)) -
                          (device_settings.actualStopFreq - device_settings.actualStartFreq)) < 1e-6 * span
                     ? "inclusive"
                     : "not inclusive");
    EXPECT_NEAR(device_settings.actualStartFreq, center - (span / 2), span * 0.05);
    EXPECT_NEAR(device_settings.actualStopFreq, center + (span / 2), span * 0.05);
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
  auto const read = device->read(std::vector<Id>{"sweep.start", "sweep.stop", "sweep.points"}, sink);
  ASSERT_TRUE(read.has_value());
  auto const &grid = std::get<Grid>(frame->x.points);
  EXPECT_DOUBLE_EQ(grid.start, real_of(*read, "sweep.start"));
  EXPECT_DOUBLE_EQ(grid.stop, real_of(*read, "sweep.stop"));
  EXPECT_EQ(grid.count, static_cast<std::uint32_t>(std::get<std::int64_t>(*find(*read, "sweep.points"))));
}

TEST_F(RsaHardware, ARsaCloseDuringAnAcquisitionReturnsWithin200Ms) {
  open();
  ASSERT_TRUE(
      write_ok({{Id{"sweep.center"}, Value{1.5e9}}, {Id{"sweep.span"}, Value{3e9}}, {Id{"sweep.points"}, Value{std::int64_t{801}}}}).has_value());
  RunnerRecorder recorder;
  runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  guard().note("-- watch");
  runner->watch();
  ASSERT_TRUE(recorder.wait_for([&] { return recorder.progress_count >= 1; }, 20s)) << "no report from the acquisition";
  auto const start = std::chrono::steady_clock::now();
  runner->close();
  auto const elapsed = std::chrono::steady_clock::now() - start;
  std::println("[close] returned after {} ms", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
  EXPECT_LT(elapsed, 200ms);
  runner.reset();
  ASSERT_TRUE(wait_until_released(30s));
  auto const log = guard().entries();
  auto const index = [&](std::string const &entry) {
    auto const watch = std::ranges::find(log, std::string{"-- watch"});
    auto const found = std::ranges::find(watch, log.end(), entry);
    return found - log.begin();
  };
  // The close ends the session only — it stops the plugin's own running acquisition and disconnects, and switches no
  // output off.
  auto const stop = index("DEVICE_Stop");
  auto const disconnect = index("DEVICE_Disconnect");
  EXPECT_LT(stop, disconnect);
  EXPECT_LT(disconnect, static_cast<std::ptrdiff_t>(log.size()));
  for(auto const &entry : log | std::views::drop(static_cast<std::size_t>(stop))) {
    EXPECT_FALSE(entry.starts_with("TRKGEN_")) << "the close switched the generator: " << entry;
  }
  open(); // the next open succeeds
}

TEST_F(RsaHardware, ARsaWriteDuringAnAcquisitionAbortsItAndTheNextFrameCarriesTheNewSettings) {
  open();
  ASSERT_TRUE(
      write_ok({{Id{"sweep.center"}, Value{1.5e9}}, {Id{"sweep.span"}, Value{3e9}}, {Id{"sweep.points"}, Value{std::int64_t{801}}}}).has_value());
  sink.pause_after_reports(1);
  ASSERT_TRUE(device->acquire(sink).has_value());
  ASSERT_GE(sink.reports(), 1U);
  auto const stops_before = guard().stop_ms.size();
  auto const start = std::chrono::steady_clock::now();
  auto const report = write_ok({{Id{"sweep.span"}, Value{1e9}}});
  auto const elapsed = std::chrono::steady_clock::now() - start;
  ASSERT_TRUE(report.has_value());
  std::println("[write during acquisition] write {} ms; DEVICE_Stop with the acquisition pending {:.1f} ms",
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
  for(Case const point_case :
      {Case{.rbw = 100e3, .points = 801}, Case{.rbw = 10.0, .points = 801}, Case{.rbw = 3e3, .points = 801}, Case{.rbw = 1e6, .points = 801},
       Case{.rbw = 10e6, .points = 801}, Case{.rbw = 100e3, .points = 4001}, Case{.rbw = 100e3, .points = 64001}}) {
    auto const report = write_ok({{Id{"sweep.center"}, Value{1.05e9}},
                                  {Id{"sweep.span"}, Value{1e9}},
                                  {Id{"rbw"}, Value{point_case.rbw}},
                                  {Id{"sweep.points"}, Value{point_case.points}},
                                  {Id{"ref_level"}, Value{-30.0}}});
    ASSERT_TRUE(report.has_value());
    auto const frames_before = sink.frames().size();
    sink.pause_after_reports(sink.reports() + 1);
    auto const started = std::chrono::steady_clock::now();
    ASSERT_TRUE(device->acquire(sink).has_value());
    // does one Get block while the acquisition is pending?
    double center = 0;
    auto const get_start = std::chrono::steady_clock::now();
    ASSERT_EQ(api.CONFIG_GetCenterFreq(&center), v::noError);
    auto const get_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - get_start).count();
    // a read waits for the acquisition and keeps the frame
    sink.script({});
    auto const read_start = std::chrono::steady_clock::now();
    auto const read = device->read(std::vector<Id>{"sweep.center"}, sink);
    ASSERT_TRUE(read.has_value()) << read.error().message;
    auto const total = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    auto const read_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - read_start).count();
    sink.pause_after_frames(frames_before + 1);
    ASSERT_TRUE(device->acquire(sink).has_value());
    auto const frames = sink.frames();
    ASSERT_GT(frames.size(), frames_before);
    EXPECT_EQ(std::get<Grid>(frames[frames_before].x.points).count, static_cast<std::uint32_t>(point_case.points));
    EXPECT_EQ(frames[frames_before].channels[0].data.index(), 0U);
    EXPECT_EQ(std::get<std::vector<float>>(frames[frames_before].channels[0].data).size(), static_cast<std::size_t>(point_case.points));
    EXPECT_LT(total, 600.0);
    std::println("[acquisition] span 1 GHz rbw {:g} points {}: duration {:.2f} s (read waited {:.2f} s); a Get while pending took {:.1f} ms{}",
                 point_case.rbw, point_case.points, total, read_s, get_ms, get_ms > 500.0 ? " (blocks)" : "");
  }
}

// Switches the runner's generator output off when the block ends, also when an assertion fails.
class RunnerOff {
public:
  RunnerOff(DeviceRunner &runner, RunnerRecorder &recorder) : runner(runner), recorder(recorder) {}
  ~RunnerOff() { std::ignore = runner_write(runner, recorder, {{Id{"generator.output"}, Value{false}}}); }
  RunnerOff(RunnerOff const &) = delete;
  RunnerOff &operator=(RunnerOff const &) = delete;
  RunnerOff(RunnerOff &&) = delete;
  RunnerOff &operator=(RunnerOff &&) = delete;

private:
  DeviceRunner &runner;
  RunnerRecorder &recorder;
};

// The advanced tier: the test switches the generator on, which needs the setup rsa_loopback_<dB>db (the attenuator
// cabling into the unit's own input) even though it measures nothing from it.
TEST_F(RsaHardware, ARsaRunsInARunnerForSixtySeconds) {
  if(!test_support::rf_setup_parameter("rsa_loopback_", "db").has_value()) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP does not name rsa_loopback_<dB>db: the test switches the generator on, which needs the attenuator cabling";
  }
  open();
  ASSERT_TRUE(write_ok({{Id{"sweep.center"}, Value{1e9}},
                        {Id{"sweep.span"}, Value{10e6}},
                        {Id{"sweep.points"}, Value{std::int64_t{801}}},
                        {Id{"rbw"}, Value{100e3}},
                        {Id{"ref_level"}, Value{-30.0}}})
                  .has_value());
  RunnerRecorder recorder;
  runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  auto const frames_now = [&] {
    std::scoped_lock const lock{recorder.mutex};
    return recorder.frame_count;
  };
  runner->watch();
  auto const phase_start = std::chrono::steady_clock::now();
  std::this_thread::sleep_for(10s);
  auto const frames_after_10s = frames_now();
  std::println("[runner] {} frames in the first 10 s", frames_after_10s);
  EXPECT_GE(frames_after_10s, 2U);

  EXPECT_TRUE(runner_write(*runner, recorder, {{Id{"rbw"}, Value{30e3}}}).has_value()) << "the write of rbw during acquisition";

  // the generator on for 10 s, off again (also by the scope guard when an assertion fails)
  {
    RunnerOff const off{*runner, recorder};
    auto const on_write = runner_write(*runner, recorder, {{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}});
    ASSERT_TRUE(on_write.has_value());
    std::this_thread::sleep_for(10s);
  }

  // continuous false for 25 s: no frame; single_sweep gives one
  auto const stopped = runner_write(*runner, recorder, {{Id{"continuous"}, Value{false}}});
  ASSERT_TRUE(stopped.has_value());
  std::this_thread::sleep_for(2s); // an acquisition that was running finishes and delivers
  auto const frames_at_stop = frames_now();
  std::this_thread::sleep_for(23s);
  EXPECT_EQ(frames_now(), frames_at_stop) << "no frame while continuous is off";
  std::atomic<bool> single_done{false};
  runner->run("single_sweep", {}, [&](Result<Values>) { single_done = true; });
  EXPECT_TRUE(recorder.wait_for([&] { return recorder.frame_count > frames_at_stop; }, 15s)) << "single_sweep gave no frame";
  std::this_thread::sleep_for(2s);
  EXPECT_EQ(frames_now(), frames_at_stop + 1) << "single_sweep gives exactly one frame";
  EXPECT_FALSE(recorder.unresponsive_seen.load()) << "no unresponsive event";
  {
    std::scoped_lock const lock{recorder.mutex};
    EXPECT_FALSE(recorder.disconnected) << recorder.close_error;
  }
  std::println("[runner] {:.1f} s run, {} frames", std::chrono::duration<double>(std::chrono::steady_clock::now() - phase_start).count(),
               frames_now());
  runner->close();
}

// The close ends the session only and sends no switch-off; the next open reads the generator as the device reports it;
// the fixture's teardown switches the output off through the plugin. The advanced tier: the test switches the generator
// on, which needs the setup rsa_loopback_<dB>db.
TEST_F(RsaHardware, ARsaTeardownLeavesTheDeviceClosedAndReadsTheStateBack) {
  if(!test_support::rf_setup_parameter("rsa_loopback_", "db").has_value()) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP does not name rsa_loopback_<dB>db: the test switches the generator on, which needs the attenuator cabling";
  }
  open();
  ASSERT_TRUE(write_ok({{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}}).has_value());
  device.reset(); // closed with the generator on: the close ends the session only
  ASSERT_TRUE(wait_until_released(30s));
  auto const log = guard().entries();
  for(auto const &entry : log) {
    EXPECT_NE(entry, "TRKGEN_SetEnable(false)") << "the close switched the generator off";
    EXPECT_NE(entry, "GNSS_SetAntennaPower(false)") << "the close switched the GNSS power off";
  }

  open(); // the next open reads the device's state and changes nothing
  auto const all = device->read({}, sink);
  ASSERT_TRUE(all.has_value());
  // A Disconnect and a new Connect leave the tracking generator off (bench 2026-12-14): the open reads what the device
  // reports.
  bool device_enable = true;
  ASSERT_EQ(api.TRKGEN_GetEnable(&device_enable), v::noError);
  EXPECT_EQ(std::get<bool>(*find(*all, "generator.output")), device_enable) << "the open reads the generator as the device reports it";
  std::println("[teardown] generator.output after close and open {}", device_enable ? "true" : "false");
  std::println("[teardown] gnss.antenna_power {}", std::get<bool>(*find(*all, "gnss.antenna_power")) ? "true" : "false");
  double level = 0;
  auto const status = api.TRKGEN_GetOutputLevel(&level);
  std::println("[teardown] TRKGEN_GetOutputLevel after the reopen: status {}, {:.2f} dBm", static_cast<int>(status), level);
  // Device stays open: the fixture's teardown switches the generator off and checks the claim ends.
}

// On the bench: a video (IF power) trigger in normal mode holds the swept acquisition while the input stays below its
// level and releases it once the generator lifts the input above it. The level sits 5 dB above the generator's input
// level: the IF power of the whole acquisition band reads higher than the tone (bench 2026-12-14: noise alone fires up
// to −50 dBm, the −50 dBm tone up to −45 dBm). Needs rsa_loopback_<dB>db.
TEST_F(RsaHardware, ARsaVideoTriggerHoldsTheSweepUntilTheLevelIsReached) {
  auto const loopback = test_support::rf_setup_parameter("rsa_loopback_", "db");
  if(!loopback.has_value()) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP does not name rsa_loopback_<dB>db: the test switches the generator on";
  }
  double const trigger_dbm = -20.0 - *loopback + 5.0;
  open();
  ASSERT_TRUE(write_ok({{Id{"sweep.center"}, Value{1e9}},
                        {Id{"sweep.span"}, Value{10e6}},
                        {Id{"sweep.points"}, Value{std::int64_t{801}}},
                        {Id{"rbw"}, Value{100e3}},
                        {Id{"ref_level"}, Value{-30.0}},
                        {Id{"generator.output"}, Value{false}},
                        {Id{"trigger.source"}, Value{"video"}},
                        {Id{"trigger.slope"}, Value{"rising"}},
                        {Id{"trigger.level"}, Value{trigger_dbm}},
                        {Id{"trigger.mode"}, Value{"normal"}}},
                       "normal trigger")
                  .has_value());
  RunnerRecorder recorder;
  // A local runner ends before the recorder it reports to, also after a failed assertion.
  auto const local_runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  DeviceRunner &trigger_runner = *local_runner;
  RunnerOff const off{trigger_runner, recorder};
  auto const frames_now = [&] {
    std::scoped_lock const lock{recorder.mutex};
    return recorder.frame_count;
  };
  trigger_runner.watch();
  std::this_thread::sleep_for(1s);
  auto const before = frames_now();
  std::this_thread::sleep_for(3s);
  auto const held = frames_now() - before;
  ASSERT_TRUE(runner_write(trigger_runner, recorder, {{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}}).has_value());
  std::this_thread::sleep_for(1s);
  auto const with_generator = frames_now();
  std::this_thread::sleep_for(3s);
  auto const fired = frames_now() - with_generator;
  std::println("[trigger] level {:.0f} dBm: {} frames in 3 s with the generator off, {} with it on", trigger_dbm, held, fired);
  EXPECT_LE(held, 10U) << "the trigger did not hold the sweep (noise spikes give a few frames)";
  EXPECT_GE(fired, 100U) << "the trigger did not fire with the generator on";
  EXPECT_TRUE(runner_write(trigger_runner, recorder, {{Id{"trigger.mode"}, Value{"auto"}}}).has_value());
}
// Writes a set of values when the scope ends, also when the test fails: the test's own start state comes back.
class RestoreOnExit {
public:
  RestoreOnExit(Device &device, Values values) : device(device), values(std::move(values)) {}
  ~RestoreOnExit() {
    BenchSink quiet;
    std::ignore = device.write(values, quiet);
  }
  RestoreOnExit(RestoreOnExit const &) = delete;
  RestoreOnExit &operator=(RestoreOnExit const &) = delete;
  RestoreOnExit(RestoreOnExit &&) = delete;
  RestoreOnExit &operator=(RestoreOnExit &&) = delete;

private:
  Device &device;
  Values values;
};

// The maximum of a frame's channel.
double channel_max(Frame const &frame, std::size_t channel) {
  auto const &data = std::get<std::vector<float>>(frame.channels.at(channel).data);
  return static_cast<double>(std::ranges::max(data));
}

// On the bench: the device's own V and dBmV traces of the generator tone match the plugin's conversion of its dBm trace
// (50 ohm), the reference level reads back in the unit, trace 2 joins the frame and the VBW reads back. Needs
// rsa_loopback_<dB>db.
TEST_F(RsaHardware, ARsaUnitsTracesAndVbwMatchTheDevice) {
  if(!test_support::rf_setup_parameter("rsa_loopback_", "db").has_value()) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP does not name rsa_loopback_<dB>db: the test switches the generator on";
  }
  open();
  RestoreOnExit const restore{*device,
                              {{Id{"generator.output"}, Value{false}},
                               {Id{"unit.power"}, Value{"dBm"}},
                               {Id{"trace[2].enabled"}, Value{false}},
                               {Id{"vbw.enabled"}, Value{false}}}};
  ASSERT_TRUE(write_ok({{Id{"unit.power"}, Value{"dBm"}},
                        {Id{"trace[2].enabled"}, Value{false}},
                        {Id{"vbw.enabled"}, Value{false}},
                        {Id{"sweep.center"}, Value{1e9}},
                        {Id{"sweep.span"}, Value{10e6}},
                        {Id{"sweep.points"}, Value{std::int64_t{801}}},
                        {Id{"rbw"}, Value{100e3}},
                        {Id{"ref_level"}, Value{-30.0}},
                        {Id{"generator.level"}, Value{-20.0}},
                        {Id{"generator.output"}, Value{true}}},
                       "start state")
                  .has_value());
  auto report = write_ok({{Id{"detector"}, Value{"peak"}}}, "dBm");
  ASSERT_TRUE(report.has_value());
  auto frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  double const tone_dbm = channel_max(*frame, 0);

  report = write_ok({{Id{"unit.power"}, Value{"V"}}}, "V");
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->channels.at(0).unit, "V");
  double const tone_v = channel_max(*frame, 0);
  double const expected_v = std::sqrt(std::pow(10.0, (tone_dbm - 30.0) / 10.0) * 50.0);
  auto const reference = device->write({{Id{"ref_level"}, Value{std::sqrt(std::pow(10.0, (-30.0 - 30.0) / 10.0) * 50.0)}}}, sink);
  ASSERT_TRUE(reference.has_value());
  auto const *const reference_v = std::get_if<double>(&reference->results.at(0).value);
  std::println("[unit V] tone {:.2f} dBm -> {:.4g} V expected, the device shows {:.4g} V ({:+.2f} dB); ref_level reads {:.4g} V ({})", tone_dbm,
               expected_v, tone_v, 20.0 * std::log10(tone_v / expected_v), reference_v != nullptr ? *reference_v : 0.0,
               static_cast<int>(reference->results.at(0).outcome));
  EXPECT_NEAR(20.0 * std::log10(tone_v / expected_v), 0.0, 1.0);
  ASSERT_NE(reference_v, nullptr);
  EXPECT_NEAR(*reference_v, 7.071e-3, 7.071e-5);

  report = write_ok({{Id{"unit.power"}, Value{"dBmV"}}}, "dBmV");
  ASSERT_TRUE(report.has_value());
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  double const tone_dbmv = channel_max(*frame, 0);
  std::println("[unit dBmV] the device shows {:.2f} dBmV, dBm + 46.99 is {:.2f}", tone_dbmv, tone_dbm + 46.99);
  EXPECT_NEAR(tone_dbmv, tone_dbm + 46.99, 1.0);

  report = write_ok({{Id{"unit.power"}, Value{"dBm"}},
                     {Id{"trace[2].enabled"}, Value{true}},
                     {Id{"trace[2].detector"}, Value{"rms"}},
                     {Id{"vbw.enabled"}, Value{true}},
                     {Id{"vbw"}, Value{1e3}}},
                    "trace 2 and VBW");
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  for(auto const &result : report->results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id;
  }
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  ASSERT_EQ(frame->channels.size(), 2U);
  EXPECT_EQ(frame->channels.at(1).id, "trace[2]");
  double const peak = channel_max(*frame, 0);
  double const rms = channel_max(*frame, 1);
  std::println("[trace 2] peak {:.2f} dBm, rms {:.2f} dBm (tone at dBm {:.2f})", peak, rms, tone_dbm);
  EXPECT_NEAR(peak, tone_dbm, 2.0);
  EXPECT_NEAR(rms, peak, 3.0); // a CW tone: the rms and peak detectors agree within the RBW shape
}

// The values of ids as the device reports them now, for a RestoreOnExit.
Values current_values(Device &device, std::vector<Id> const &ids) {
  BenchSink quiet;
  auto const read = device.read(ids, quiet);
  return read.has_value() ? *read : Values{};
}

// The align action runs the internal alignment and clears status.alignment_needed (bench 2026-12-14: 1.88 s).
TEST_F(RsaHardware, ARsaRunsTheAlignmentAndClearsAlignmentNeeded) {
  open();
  auto const start = std::chrono::steady_clock::now();
  auto const result = device->run("align", {}, sink);
  auto const seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  ASSERT_TRUE(result.has_value()) << result.error().message;
  std::println("[align] ALIGN_RunAlignment took {:.2f} s", seconds);
  EXPECT_LE(seconds, 10.0);
  auto const after = current_values(*device, {"status.alignment_needed"});
  auto const *const needed = find(after, "status.alignment_needed");
  ASSERT_NE(needed, nullptr);
  EXPECT_FALSE(std::get<bool>(*needed)) << "the alignment did not clear alignment_needed";
}

// `clock.source` gnss is accepted and reads back, internal restores; an external write finds no reference at the bench
// input, so the report is not applied and the source reads internal. The source and the receiver switch (the library
// may start the receiver for the GNSS source) come back as the test found them, also on failure.
TEST_F(RsaHardware, ARsaReferenceSourceRoundTrips) {
  open();
  auto const gnss_installed = find(current_values(*device, {"gps.receiver"}), "gps.receiver") != nullptr;
  Values start = current_values(*device, {"clock.source"});
  ASSERT_NE(find(start, "clock.source"), nullptr);
  if(gnss_installed) {
    start.push_back(current_values(*device, {"gps.receiver"}).front());
  }
  RestoreOnExit const restore{*device, start};
  auto const source_after = [&] { return std::get<std::string>(*find(current_values(*device, {"clock.source"}), "clock.source")); };
  std::println("[reference] the source at open: {}", std::get<std::string>(*find(start, "clock.source")));

  auto report = write_ok({{Id{"clock.source"}, Value{"gnss"}}}, "gnss");
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(source_after(), "gnss");
  report = write_ok({{Id{"clock.source"}, Value{"internal"}}}, "internal");
  ASSERT_TRUE(report.has_value());
  EXPECT_EQ(source_after(), "internal");

  auto const external = device->write({{Id{"clock.source"}, Value{"external"}}}, sink);
  ASSERT_TRUE(external.has_value()) << external.error().message;
  std::println("[reference] external with nothing at the input: {}", external->results.at(0).message);
  EXPECT_NE(external->results.at(0).outcome, Outcome::applied) << "the bench has no reference at the input";
  EXPECT_EQ(source_after(), "internal");
}

// The frame-rate rows: the settings of each row are written, the acquisition time of the frames of up to 8 s is
// averaged (arm to trace read, `time - time_start`) and printed with the frames per second; spans up to 40 MHz must
// keep 50 frames per second. The generator runs at -20 dBm through the loopback.
struct RateRow {
  std::string label;
  Values settings;
  double min_fps = 0; // a row the plugin must keep fast: spans up to 40 MHz
};

TEST_F(RsaHardware, ARsaMeasuresTheFrameRate) {
  if(!test_support::rf_setup_parameter("rsa_loopback_", "db").has_value()) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP does not name rsa_loopback_<dB>db: the test switches the generator on";
  }
  // The sweep entries come first: SPECTRUM_SetSettings is sent at the position of the first entry that shares it, and a
  // span wider than twice the old center would fail with 1104 before the center write.
  std::vector<RateRow> rows;
  Values const clean{{Id{"trigger.mode"}, Value{"auto"}},
                     {Id{"preamp"}, Value{false}},
                     {Id{"trace[2].enabled"}, Value{false}},
                     {Id{"trace[3].enabled"}, Value{false}},
                     {Id{"sweep.points"}, Value{std::int64_t{801}}},
                     {Id{"ref_level"}, Value{-30.0}}};
  for(auto const &[span, center, rbws] : std::vector<std::tuple<double, double, std::vector<double>>>{
          {1e6, 1e9, {1e3, 10e3}}, {40e6, 1e9, {10e3, 100e3, 1e6}}, {1e9, 1.5e9, {100e3, 1e6}}, {1.5e9, 1.5e9, {100e3, 1e6}}, {6e9, 3.2e9, {1e6}}}) {
    for(double const rbw : rbws) {
      Values settings{{Id{"sweep.center"}, Value{center}}, {Id{"sweep.span"}, Value{span}}, {Id{"rbw"}, Value{rbw}}};
      settings.insert(settings.end(), clean.begin(), clean.end());
      rows.push_back({std::format("span {:g} Hz rbw {:g} Hz", span, rbw), std::move(settings), span <= 40e6 ? 50.0 : 0.0});
    }
  }
  open();
  GeneratorOff const off{*device};
  ASSERT_TRUE(write_ok({{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}}, "generator").has_value());
  std::println("[rate] {:<42} {:>6} {:>12} {:>9} {:>14}", "row", "frames", "acquisition", "frames/s", "first acq");
  for(auto const &row : rows) {
    auto const report = write_ok(row.settings, row.label.c_str());
    if(!report.has_value()) {
      continue;
    }
    auto const first = next_frame(report->settings_sequence, 40s);
    if(!first.has_value()) {
      continue;
    }
    auto const have = sink.frames().size();
    auto const began = std::chrono::steady_clock::now();
    sink.script(
        [&] { return (sink.frames().size() >= have + 20 || std::chrono::steady_clock::now() - began > 8s) ? StopReason::pause : StopReason::none; });
    EXPECT_TRUE(device->acquire(sink).has_value());
    auto const elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    auto const count = std::max<std::size_t>(1, sink.frames().size() - have);
    auto const frames = sink.frames();
    double acquisition_ms = 0;
    for(auto const index : std::views::iota(have, frames.size())) {
      acquisition_ms += std::chrono::duration<double, std::milli>(frames[index].time - frames[index].time_start).count();
    }
    acquisition_ms /= static_cast<double>(count);
    double const rate = 1000.0 * static_cast<double>(count) / elapsed;
    if(row.min_fps > 0) {
      EXPECT_GE(rate, row.min_fps) << row.label;
    }
    std::println("[rate] {:<42} {:>6} {:>10.1f}ms {:>9.2f} {:>12.0f}ms", row.label, sink.frames().size() - have, acquisition_ms, rate,
                 std::chrono::duration<double, std::milli>(first->time - first->time_start).count());
  }
}

// On the bench: the reported maximum follows the attenuation and the center the
// library holds, by the data sheet's rule, and the writes report the new value in `changed`.
TEST_F(RsaHardware, ARsaMaximumInputLevelFollowsTheAttenuationAndTheCenter) {
  open();
  // Everything the test writes comes back as the test found it: `attenuation` is rejected while `attenuation.auto` is
  // true, so the restore switches auto off and writes the attenuation, then puts auto back with the window. The guards
  // run in reverse order, the attenuation's first; two guards keep one entry per id in each write.
  Values const start = current_values(*device, {"attenuation", "attenuation.auto", "sweep.center", "sweep.span", "rbw"});
  ASSERT_NE(find(start, "attenuation"), nullptr);
  ASSERT_NE(find(start, "attenuation.auto"), nullptr);
  ASSERT_NE(find(start, "sweep.center"), nullptr);
  ASSERT_NE(find(start, "sweep.span"), nullptr);
  ASSERT_NE(find(start, "rbw"), nullptr);
  RestoreOnExit const restore_window{*device,
                                     {{Id{"attenuation.auto"}, *find(start, "attenuation.auto")},
                                      {Id{"sweep.center"}, *find(start, "sweep.center")},
                                      {Id{"sweep.span"}, *find(start, "sweep.span")},
                                      {Id{"rbw"}, *find(start, "rbw")}}};
  RestoreOnExit const restore_attenuation{*device, {{Id{"attenuation.auto"}, Value{false}}, {Id{"attenuation"}, *find(start, "attenuation")}}};
  auto const maximum = [&] {
    BenchSink quiet;
    auto const read = device->read(std::vector<Id>{"max_input_level"}, quiet);
    EXPECT_TRUE(read.has_value()) << (read.has_value() ? "" : read.error().message);
    return read.has_value() ? real_of(*read, "max_input_level") : std::nan("");
  };
  // the window the rule reads is set first: center 1 GHz, span and RBW fixed so the writes below are deterministic
  auto report = write_ok({{Id{"attenuation.auto"}, Value{false}},
                          {Id{"attenuation"}, Value{0.0}},
                          {Id{"sweep.center"}, Value{1e9}},
                          {Id{"sweep.span"}, Value{1e6}},
                          {Id{"rbw"}, Value{10e3}}},
                         "the window");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 20.0) << "0 dB attenuation and a 1 GHz center: the data sheet's +20 dBm";
  report = write_ok({{Id{"attenuation"}, Value{30.0}}}, "attenuation 30 dB");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 33.0) << "20 dB or more of attenuation and a center of 10 MHz or more: +33 dBm";
  ASSERT_NE(find(report->changed, "max_input_level"), nullptr) << "the write reports the new value";
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report->changed, "max_input_level")), 33.0);
  report = write_ok({{Id{"attenuation"}, Value{20.0}}}, "attenuation at the 20 dB boundary");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 33.0) << "20 dB or more: the boundary itself reads 33";
  report = write_ok({{Id{"sweep.center"}, Value{10e6}}}, "center at the 10 MHz boundary");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 33.0) << "a center of 10 MHz or more: the boundary itself reads 33";
  report = write_ok({{Id{"sweep.center"}, Value{5e6}}}, "center 5 MHz");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 13.0) << "below 10 MHz the lowest rating applies, whatever the attenuation";
  ASSERT_NE(find(report->changed, "max_input_level"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report->changed, "max_input_level")), 13.0);
  report = write_ok({{Id{"attenuation"}, Value{0.0}}}, "attenuation 0 dB below 10 MHz");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 13.0) << "the lowest rating that applies, whatever the attenuation";
  report = write_ok({{Id{"sweep.center"}, Value{1e9}}}, "center 1 GHz again");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(maximum(), 20.0);
  ASSERT_NE(find(report->changed, "max_input_level"), nullptr);
  EXPECT_DOUBLE_EQ(std::get<double>(*find(report->changed, "max_input_level")), 20.0);
}

// Overload on the bench: the tone at -50 dBm (generator -20 dBm through 30 dB, within the -10 dBm rule) overranges the
// ADC with the preamp on, the attenuator at 0 dB and the reference level at or below -65 dBm. The frame's overload
// flag, the acquisition status bit and the event follow it; the event clears on a read and is set again only by an
// overloaded acquisition.
TEST_F(RsaHardware, ARsaOverrangeShowsInTheStatus) {
  auto const loopback = test_support::rf_setup_parameter("rsa_loopback_", "db");
  if(!loopback.has_value()) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP does not name rsa_loopback_<dB>db: the test switches the generator on";
  }
  open();
  GeneratorOff const off{*device};
  RestoreOnExit const restore{*device, {{Id{"preamp"}, Value{false}}, {Id{"attenuation.auto"}, Value{true}}, {Id{"ref_level"}, Value{-30.0}}}};
  auto const settings = [&](bool preamp, double ref_level_dbm) {
    return Values{{Id{"sweep.center"}, Value{1e9}},
                  {Id{"sweep.span"}, Value{10e6}},
                  {Id{"rbw"}, Value{100e3}},
                  {Id{"sweep.points"}, Value{std::int64_t{801}}},
                  {Id{"attenuation.auto"}, Value{false}},
                  {Id{"attenuation"}, Value{0.0}},
                  {Id{"preamp"}, Value{preamp}},
                  {Id{"ref_level"}, Value{ref_level_dbm}}};
  };
  ASSERT_TRUE(write_ok({{Id{"generator.level"}, Value{-20.0}}, {Id{"generator.output"}, Value{true}}}, "generator").has_value());
  auto const flags = [&] {
    auto const values = current_values(*device, {"status.adc_overrange", "status.event_overrange"});
    return std::pair{std::get<bool>(*find(values, "status.adc_overrange")), std::get<bool>(*find(values, "status.event_overrange"))};
  };
  auto const acq_status = [](Frame const &frame) {
    for(auto const &[id, value] : frame.info) {
      if(id == "acq_status") {
        return std::get<std::int64_t>(value);
      }
    }
    return std::int64_t{-1};
  };

  auto report = write_ok(settings(true, -30.0), "reference level -30 dBm");
  ASSERT_TRUE(report.has_value());
  auto frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  EXPECT_FALSE(frame->overload);
  EXPECT_EQ(acq_status(*frame) % 2, 0);
  EXPECT_EQ(flags(), (std::pair{false, false}));

  report = write_ok(settings(true, -70.0), "reference level -70 dBm");
  ASSERT_TRUE(report.has_value());
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  std::println("[overload] overload:  {}, acq_status {}, status.adc_overrange / event_overrange {} / {}", frame->overload, acq_status(*frame),
               flags().first, flags().second);
  EXPECT_TRUE(frame->overload);
  EXPECT_EQ(acq_status(*frame) % 2, 1);
  EXPECT_EQ(flags(), (std::pair{true, true}));
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  EXPECT_TRUE(frame->overload) << "every frame of an overloaded input carries the flag";

  report = write_ok(settings(true, -30.0), "reference level -30 dBm again");
  ASSERT_TRUE(report.has_value());
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  EXPECT_FALSE(frame->overload) << "the flag follows the frame, it is not sticky";
  EXPECT_FALSE(flags().first);
  std::println("[overload] first clean frame after the overload: event_overrange {}", flags().second); // the event may still carry the switch itself
  frame = next_frame(report->settings_sequence);
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(flags(), (std::pair{false, false}));

  // The raw event: a read returns it once and clears it; it is set again by the next overloaded acquisition.
  report = write_ok(settings(true, -70.0), "reference level -70 dBm for the raw event");
  ASSERT_TRUE(report.has_value());
  auto &real = guard().real;
  ASSERT_EQ(real.SPECTRUM_SetEnable(true), v::noError);
  ASSERT_EQ(real.DEVICE_Run(), v::noError);
  auto const acquire_raw = [&](int count) {
    for(int index = 0; index < count; ++index) {
      ASSERT_EQ(real.SPECTRUM_AcquireTrace(), v::noError);
      bool ready = false;
      auto const began = std::chrono::steady_clock::now();
      auto const deadline = began + 5s; // the generator stays on until TearDown if this fails
      while(!ready) {
        ASSERT_EQ(real.SPECTRUM_WaitForTraceReady(100, &ready), v::noError);
        ASSERT_TRUE(ready || std::chrono::steady_clock::now() < deadline) << "no trace within 5 s";
      }
      std::println("[overload] acquisition {}: trace ready after {:.1f} ms of the 5 s deadline", index + 1,
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
      std::vector<float> data(801);
      int out = 0;
      ASSERT_EQ(real.SPECTRUM_GetTrace(v::SpectrumTrace1, 801, data.data(), &out), v::noError);
    }
  };
  auto const event = [&] {
    bool occurred = false;
    std::uint64_t stamp = 0;
    EXPECT_EQ(real.DEVICE_GetEventStatus(v::DEVEVENT_OVERRANGE, &occurred, &stamp), v::noError);
    return occurred;
  };
  auto const status_of_last = [&] {
    v::Spectrum_TraceInfo info{};
    EXPECT_EQ(real.SPECTRUM_GetTraceInfo(&info), v::noError);
    return static_cast<unsigned>(info.acqDataStatus);
  };
  acquire_raw(3); // three overloaded acquisitions with no read in between
  EXPECT_EQ(status_of_last() & 1U, 1U);
  EXPECT_TRUE(event());
  EXPECT_FALSE(event()) << "a read clears the event";
  acquire_raw(1);
  EXPECT_TRUE(event()) << "the next overloaded acquisition sets it again";
  acquire_raw(3);
  ASSERT_EQ(real.TRKGEN_SetEnable(false), v::noError); // the tone goes away while the settings stay as they are
  acquire_raw(2);
  EXPECT_EQ(status_of_last() & 1U, 0U) << "the acquisition status is per acquisition";
  bool const sticky = event();
  std::println("[overload] event after two clean acquisitions that follow overloaded ones: {}", sticky);
  EXPECT_FALSE(sticky) << "an acquisition without overload does not report the event of the ones before it";
  acquire_raw(2);
  EXPECT_FALSE(event());
  ASSERT_EQ(real.DEVICE_Stop(), v::noError);
}

// The IF power trigger on the bench: in `normal` mode it gates the swept SPECTRUM_AcquireTrace by its level, the
// position reads back, and DEVEVENT_TRIGGER is set by an acquisition in either mode. The tone is -50 dBm at the input.
TEST_F(RsaHardware, ARsaIfPowerTriggerGatesTheSweepByItsLevelAndSetsTheTriggerEvent) {
  if(!test_support::rf_setup_parameter("rsa_loopback_", "db").has_value()) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP does not name rsa_loopback_<dB>db: the test switches the generator on";
  }
  open();
  GeneratorOff const off{*device};
  RestoreOnExit const restore{*device, {{Id{"trigger.mode"}, Value{"auto"}}}};
  ASSERT_TRUE(write_ok({{Id{"sweep.center"}, Value{1e9}},
                        {Id{"sweep.span"}, Value{10e6}},
                        {Id{"rbw"}, Value{100e3}},
                        {Id{"sweep.points"}, Value{std::int64_t{801}}},
                        {Id{"ref_level"}, Value{-30.0}},
                        {Id{"generator.level"}, Value{-20.0}},
                        {Id{"generator.output"}, Value{true}},
                        {Id{"trigger.source"}, Value{"video"}},
                        {Id{"trigger.slope"}, Value{"rising"}},
                        {Id{"trigger.position"}, Value{25.0}}},
                       "setup")
                  .has_value());
  EXPECT_DOUBLE_EQ(real_of(current_values(*device, {"trigger.position"}), "trigger.position"), 25.0);
  auto const frames_in_window = [&](double level_dbm) {
    EXPECT_TRUE(write_ok({{Id{"trigger.level"}, Value{level_dbm}}, {Id{"trigger.mode"}, Value{"normal"}}}, "level").has_value());
    auto const have = sink.frames().size();
    auto const began = std::chrono::steady_clock::now();
    sink.script([&] { return std::chrono::steady_clock::now() - began > 1500ms ? StopReason::pause : StopReason::none; });
    EXPECT_TRUE(device->acquire(sink).has_value());
    return sink.frames().size() - have;
  };
  auto const below = frames_in_window(-70.0);
  auto const above = frames_in_window(-30.0);
  std::println("[trigger] tone -50 dBm, normal, rising: {} frames in 1.5 s at level -70 dBm, {} at -30 dBm", below, above);
  EXPECT_GE(below, 100U) << "a level below the signal lets the sweeps through";
  EXPECT_EQ(above, 0U) << "a level above the signal holds the sweep";

  // The event: set by a triggered acquisition and by a free-run one.
  auto &real = guard().real;
  auto const raw_event = [&](bool triggered) {
    EXPECT_TRUE(write_ok({{Id{"trigger.level"}, Value{-70.0}}, {Id{"trigger.mode"}, Value{triggered ? "normal" : "auto"}}}, "event").has_value());
    EXPECT_EQ(real.SPECTRUM_SetEnable(true), v::noError);
    EXPECT_EQ(real.DEVICE_Run(), v::noError);
    bool occurred = false;
    for(int index = 0; index < 3; ++index) {
      EXPECT_EQ(real.SPECTRUM_AcquireTrace(), v::noError);
      bool ready = false;
      auto const began = std::chrono::steady_clock::now();
      auto const deadline = began + 5s; // the generator stays on until TearDown if this fails
      while(!ready) {
        EXPECT_EQ(real.SPECTRUM_WaitForTraceReady(100, &ready), v::noError);
        if(!ready && std::chrono::steady_clock::now() >= deadline) {
          ADD_FAILURE() << "no trace within 5 s";
          real.DEVICE_Stop();
          return false;
        }
      }
      std::println("[trigger] acquisition {}: trace ready after {:.1f} ms of the 5 s deadline", index + 1,
                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
      std::vector<float> data(801);
      int out = 0;
      EXPECT_EQ(real.SPECTRUM_GetTrace(v::SpectrumTrace1, 801, data.data(), &out), v::noError);
      std::uint64_t stamp = 0;
      EXPECT_EQ(real.DEVICE_GetEventStatus(v::DEVEVENT_TRIGGER, &occurred, &stamp), v::noError);
    }
    EXPECT_EQ(real.DEVICE_Stop(), v::noError);
    return occurred;
  };
  bool const free_run = raw_event(false);
  bool const triggered = raw_event(true);
  std::println("[trigger] DEVEVENT_TRIGGER after three acquisitions: free run {}, triggered {}", free_run, triggered);
  EXPECT_TRUE(triggered);
  EXPECT_TRUE(free_run) << "a free-run acquisition reports the trigger event as well: it does not tell the two modes apart";
}

// Zero span from the IQ block on the bench: the tracking generator's tone at the center reads as a flat line in time at
// its level, the sweep time sets the window, and the level follows the generator.
TEST_F(RsaHardware, ARsaZeroSpanOfTheTrackingToneIsAFlatLineAtItsLevel) {
  if(!test_support::rf_setup_parameter("rsa_loopback_", "db").has_value()) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP does not name rsa_loopback_<dB>db: the test switches the generator on";
  }
  open();
  GeneratorOff const off{*device};
  RestoreOnExit const restore{*device, {{Id{"sweep.span"}, Value{40e6}}}};
  auto report = write_ok({{Id{"sweep.center"}, Value{1e9}},
                          {Id{"sweep.span"}, Value{10e6}},
                          {Id{"rbw"}, Value{100e3}},
                          {Id{"sweep.points"}, Value{std::int64_t{801}}},
                          {Id{"ref_level"}, Value{-30.0}},
                          {Id{"preamp"}, Value{false}},
                          {Id{"trace[2].enabled"}, Value{false}},
                          {Id{"trigger.mode"}, Value{"auto"}},
                          {Id{"generator.level"}, Value{-20.0}},
                          {Id{"generator.output"}, Value{true}}},
                         "spectrum");
  ASSERT_TRUE(report.has_value());
  auto const spectrum = next_frame(report->settings_sequence);
  ASSERT_TRUE(spectrum.has_value());
  double const spectrum_peak = channel_max(*spectrum, 0);

  report = write_ok({{Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.05}}}, "zero span");
  ASSERT_TRUE(report.has_value());
  EXPECT_DOUBLE_EQ(real_of(current_values(*device, {"sweep.span"}), "sweep.span"), 0.0);
  auto const zero = next_frame(report->settings_sequence);
  ASSERT_TRUE(zero.has_value());
  EXPECT_EQ(zero->x.unit, "s");
  auto const &grid = std::get<Grid>(zero->x.points);
  EXPECT_DOUBLE_EQ(grid.start, 0.0);
  EXPECT_NEAR(grid.stop, 0.05, 1e-3) << "the sweep time sets the window (to the sample)";
  EXPECT_EQ(grid.count, 801U);
  auto const &line = std::get<std::vector<float>>(zero->channels.at(0).data);
  double const high = *std::ranges::max_element(line);
  double const low = *std::ranges::min_element(line);
  double const mean = std::ranges::fold_left(line, 0.0, std::plus<>{}) / static_cast<double>(line.size());
  std::println("[zero span] spectrum peak {:.2f} dBm; line min {:.2f} mean {:.2f} max {:.2f} dBm, x 0..{:.4f} s, {} points, overload {}",
               spectrum_peak, low, mean, high, grid.stop, grid.count, zero->overload);
  EXPECT_NEAR(mean, spectrum_peak, 1.0) << "the IQ level agrees with the spectrum peak of the same tone (bench: +0.2 to +0.3 dB)";
  EXPECT_LT(high - low, 1.0) << "a steady tone is a flat line (bench: 0.5 dB)";
  EXPECT_FALSE(zero->overload);

  // The level follows the generator (the spectrum step of the same tone is 9.7 dB), then the sweep time sets the
  // window.
  report = write_ok({{Id{"generator.level"}, Value{-30.0}}}, "level");
  ASSERT_TRUE(report.has_value());
  auto const lower = next_frame(report->settings_sequence);
  ASSERT_TRUE(lower.has_value());
  auto const &lower_line = std::get<std::vector<float>>(lower->channels.at(0).data);
  double const lower_mean = std::ranges::fold_left(lower_line, 0.0, std::plus<>{}) / static_cast<double>(lower_line.size());
  std::println("[zero span] generator -30 dBm: mean {:.2f} dBm ({:.2f} dB lower)", lower_mean, mean - lower_mean);
  EXPECT_NEAR(mean - lower_mean, 10.0, 1.5);
  report = write_ok({{Id{"sweep_time"}, Value{0.2}}}, "sweep time");
  ASSERT_TRUE(report.has_value());
  auto const longer = next_frame(report->settings_sequence);
  ASSERT_TRUE(longer.has_value());
  EXPECT_NEAR(std::get<Grid>(longer->x.points).stop, 0.2, 1e-3);

  // The generator off leaves the noise, far below the tone.
  report = write_ok({{Id{"generator.output"}, Value{false}}}, "generator off");
  ASSERT_TRUE(report.has_value());
  auto const noise = next_frame(report->settings_sequence);
  ASSERT_TRUE(noise.has_value());
  auto const &noise_line = std::get<std::vector<float>>(noise->channels.at(0).data);
  double const noise_mean = std::ranges::fold_left(noise_line, 0.0, std::plus<>{}) / static_cast<double>(noise_line.size());
  std::println("[zero span] generator off: mean {:.2f} dBm", noise_mean);
  EXPECT_LT(noise_mean, mean - 20.0);
}

// ---- the IQ stream ----

// Counts the blocks an acquire delivers: the samples, the flagged blocks and where x ended; ends the acquire after a time.
class CountSink final : public Sink {
public:
  explicit CountSink(std::chrono::milliseconds duration) : end(std::chrono::steady_clock::now() + duration) {}
  void report([[maybe_unused]] double fraction, [[maybe_unused]] std::string_view note) override {}
  void busy_until([[maybe_unused]] SteadyTime until, [[maybe_unused]] std::string_view note) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override { return std::chrono::steady_clock::now() >= end ? StopReason::pause : StopReason::none; }
  void frame(Frame frame) override { add(frame); }
  void changed([[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t sequence) override {}
  void schema_changed() override {}

  void add(Frame const &frame) {
    auto const &grid = std::get<Grid>(frame.x.points);
    if(blocks == 0) {
      first_start = grid.start;
      first_time = std::chrono::steady_clock::now();
    }
    ++blocks;
    samples += grid.count;
    gaps += frame.gap ? 1 : 0;
    overloads += frame.overload ? 1 : 0;
    last_stop = grid.stop;
    last_time = std::chrono::steady_clock::now();
    first_block_gap = blocks == 1 ? frame.gap : first_block_gap;
  }
  // The samples a second between the first and the last block, as the consumer got them.
  [[nodiscard]] double rate() const {
    double const seconds = std::chrono::duration<double>(last_time - first_time).count();
    return seconds > 0 ? static_cast<double>(samples - first_samples()) / seconds : 0.0;
  }

  std::uint64_t blocks = 0;
  std::uint64_t samples = 0;
  std::uint64_t gaps = 0;
  std::uint64_t overloads = 0;
  bool first_block_gap = false;
  double first_start = 0;
  double last_stop = 0;

private:
  [[nodiscard]] std::uint64_t first_samples() const { return blocks > 0 ? samples / blocks : 0; } // the first block's, all alike
  std::chrono::steady_clock::time_point end;
  std::chrono::steady_clock::time_point first_time;
  std::chrono::steady_clock::time_point last_time;
};

// The runner's events for the IQ stream: blocks, samples, flagged blocks.
class IqRecorder final : public RunnerRecorder {
public:
  void frame(std::shared_ptr<Frame const> frame) override {
    {
      std::scoped_lock const lock{mutex};
      counts.add(*frame);
    }
    RunnerRecorder::frame(std::move(frame));
  }
  CountSink snapshot() {
    std::scoped_lock const lock{mutex};
    return counts;
  }
  CountSink counts{0ms};
};

TEST_F(RsaHardware, ARsaIqStreamOfTheTrackingToneIsItsLevelAtDc) {
  if(!test_support::rf_setup_parameter("rsa_loopback_", "db").has_value()) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP does not name rsa_loopback_<dB>db: the test switches the generator on";
  }
  open();
  GeneratorOff const off{*device};
  auto report = write_ok({{Id{"mode"}, Value{std::string{"iq"}}},
                          {Id{"iq.center"}, Value{1e9}},
                          {Id{"iq.sample_rate"}, Value{56e6 / 512}},
                          {Id{"ref_level"}, Value{-30.0}},
                          {Id{"preamp"}, Value{false}},
                          {Id{"trigger.mode"}, Value{"auto"}},
                          {Id{"generator.level"}, Value{-20.0}},
                          {Id{"generator.output"}, Value{true}}},
                         "iq mode");
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  EXPECT_DOUBLE_EQ(real_of(current_values(*device, {"iq.sample_rate"}), "iq.sample_rate"), 56e6 / 512);
  auto const mean_dbm = [](Frame const &frame) {
    auto const &samples = std::get<std::vector<std::complex<float>>>(frame.channels.at(0).data);
    double watts = 0;
    for(auto const &sample : samples) {
      watts += std::norm(sample) / 100.0;
    }
    return (10.0 * std::log10(watts / static_cast<double>(samples.size()))) + 30.0;
  };
  auto const tone = next_frame(report->settings_sequence);
  ASSERT_TRUE(tone.has_value());
  EXPECT_EQ(tone->stream, "rx");
  EXPECT_EQ(tone->x.unit, "s");
  EXPECT_DOUBLE_EQ(std::get<Grid>(tone->x.points).start, 0.0);
  auto const &samples = std::get<std::vector<std::complex<float>>>(tone->channels.at(0).data);
  ASSERT_EQ(samples.size(), std::get<Grid>(tone->x.points).count);
  std::complex<double> sum = 0;
  for(auto const &sample : samples) {
    sum += std::complex<double>{sample};
  }
  double const dc_dbm = (10.0 * std::log10(std::norm(sum / static_cast<double>(samples.size())) / 100.0)) + 30.0;
  double const level = mean_dbm(*tone);
  std::println("[iq] tone: block {} samples, mean power {:.2f} dBm, DC component {:.2f} dBm, overload {}", samples.size(), level, dc_dbm,
               tone->overload);
  EXPECT_NEAR(level, -50.0, 1.5) << "-20 dBm through the loopback's 30 dB (bench: -50.7)";
  EXPECT_NEAR(dc_dbm, level, 0.5) << "the tone is at the center: all of the power is DC";
  EXPECT_FALSE(tone->overload);

  report = write_ok({{Id{"generator.output"}, Value{false}}}, "generator off");
  ASSERT_TRUE(report.has_value());
  auto const noise = next_frame(report->settings_sequence);
  ASSERT_TRUE(noise.has_value());
  double const noise_dbm = mean_dbm(*noise);
  std::println("[iq] generator off: mean power {:.2f} dBm", noise_dbm);
  EXPECT_LT(noise_dbm, level - 15.0);
}

TEST_F(RsaHardware, ARsaModeSwitchesBetweenTheSpectrumAndTheIqStream) {
  open();
  auto report = write_ok({{Id{"sweep.center"}, Value{1e9}}, {Id{"sweep.span"}, Value{10e6}}}, "analyzer");
  ASSERT_TRUE(report.has_value());
  auto const spectrum = next_frame(report->settings_sequence);
  ASSERT_TRUE(spectrum.has_value());
  EXPECT_EQ(spectrum->stream, "spectrum");
  report = write_ok({{Id{"mode"}, Value{std::string{"iq"}}}}, "iq");
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  auto const first_rx = next_frame(report->settings_sequence);
  ASSERT_TRUE(first_rx.has_value());
  EXPECT_EQ(first_rx->stream, "rx");
  report = write_ok({{Id{"mode"}, Value{std::string{"analyzer"}}}}, "back");
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  auto const again = next_frame(report->settings_sequence);
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(again->stream, "spectrum");
  EXPECT_DOUBLE_EQ(real_of(current_values(*device, {"sweep.span"}), "sweep.span"), 10e6);
}

// The next frame of each of the DPX mode's three streams with the given settings.
std::vector<Frame> dpx_set(Device &device, BenchSink &sink, std::uint64_t min_sequence) {
  auto const have = sink.frames().size();
  auto const end = std::chrono::steady_clock::now() + 30s;
  std::vector<Frame> set;
  sink.script([&] {
    set.clear();
    for(auto const *stream : {"spectrum", "persistence", "spectrogram"}) {
      auto frames = sink.frames();
      for(auto &frame : frames | std::views::drop(have) | std::views::reverse) {
        if(frame.stream == stream && frame.settings_sequence >= min_sequence) {
          set.push_back(std::move(frame));
          break;
        }
      }
    }
    return set.size() == 3 || std::chrono::steady_clock::now() > end ? StopReason::pause : StopReason::none;
  });
  auto const result = device.acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  sink.script({});
  return set;
}

// The basic tier asserts shapes only: what is on the input is not named by any setup.
TEST_F(RsaHardware, ARsaDpxDeliversTheThreeStreamsAtEveryBitmapSize) {
  open();
  auto report =
      write_ok({{Id{"mode"}, Value{std::string{"dpx"}}}, {Id{"sweep.center"}, Value{1e9}}, {Id{"dpx.spectrogram"}, Value{true}}}, "dpx mode");
  ASSERT_TRUE(report.has_value());
  EXPECT_TRUE(report->schema_changed);
  for(std::int64_t const width : {201, 401, 801, 1001, 3001, 5001}) {
    for(std::int64_t const per_pixel : {1, 3, 5}) {
      report = write_ok({{Id{"sweep.points"}, Value{width}}, {Id{"dpx.points_per_pixel"}, Value{per_pixel}}}, "size");
      ASSERT_TRUE(report.has_value());
      auto const set = dpx_set(*device, sink, report->settings_sequence);
      ASSERT_EQ(set.size(), 3U) << width << " x " << per_pixel;
      auto const points = static_cast<std::size_t>(width * per_pixel);
      EXPECT_EQ(std::get<std::vector<float>>(set[0].channels.at(0).data).size(), points) << width << " x " << per_pixel;
      EXPECT_EQ(std::get<std::vector<float>>(set[1].channels.at(0).data).size(), static_cast<std::size_t>(width) * 201);
      auto const &times = std::get<std::vector<double>>(set[2].y.value().points);
      auto const columns = std::get<Grid>(set[2].x.points).count;
      EXPECT_EQ(std::get<std::vector<float>>(set[2].channels.at(0).data).size(), times.size() * columns);
      std::println("[dpx] width {} x {}: spectrogram {} columns, {} lines, newest to oldest {:.3f} s, gap {} overload {}", width, per_pixel, columns,
                   times.size(), times.empty() ? 0.0 : times.back(), set[0].gap, set[0].overload);
    }
  }
  report = write_ok({{Id{"mode"}, Value{std::string{"analyzer"}}}}, "back");
  ASSERT_TRUE(report.has_value());
  auto const spectrum = next_frame(report->settings_sequence);
  ASSERT_TRUE(spectrum.has_value());
  EXPECT_EQ(spectrum->stream, "spectrum");
}

TEST_F(RsaHardware, ARsaDpxOfTheTrackingToneIsAtItsLevelAtTheCenter) {
  auto const loopback = test_support::rf_setup_parameter("rsa_loopback_", "db");
  if(!loopback.has_value() || *loopback < 20.0) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP does not name rsa_loopback_<dB>db with at least 20 dB: the test switches the generator on";
  }
  open();
  GeneratorOff const off{*device};
  auto const report = write_ok({{Id{"mode"}, Value{std::string{"dpx"}}},
                                {Id{"sweep.center"}, Value{1e9}},
                                {Id{"sweep.span"}, Value{10e6}},
                                {Id{"rbw"}, Value{100e3}},
                                {Id{"sweep.points"}, Value{std::int64_t{801}}},
                                {Id{"ref_level"}, Value{-30.0}},
                                {Id{"dpx.level_top"}, Value{0.0}},
                                {Id{"dpx.level_bottom"}, Value{-100.0}},
                                {Id{"dpx.spectrogram"}, Value{true}},
                                {Id{"generator.level"}, Value{-20.0}},
                                {Id{"generator.output"}, Value{true}}},
                               "dpx tone");
  ASSERT_TRUE(report.has_value());
  std::this_thread::sleep_for(1s);
  auto const set = dpx_set(*device, sink, report->settings_sequence);
  ASSERT_EQ(set.size(), 3U);
  double const level = -20.0 - *loopback;
  auto const trace = stats_of(set[0]); // trace 1 is max hold
  std::println("[dpx] tone: max {:.2f} dBm at point {} of 801, median {:.2f}", trace.max, trace.argmax, trace.median);
  EXPECT_NEAR(trace.max, level, 6.0);
  EXPECT_NEAR(static_cast<double>(trace.argmax), 400.0, 4.0);

  // the bitmap's hits in the tone's column lie in the row of its level (row 0 is 0 dBm, 0.5 dB a row)
  auto const &bitmap = std::get<std::vector<float>>(set[1].channels.at(0).data);
  ASSERT_EQ(bitmap.size(), 801U * 201U);
  std::size_t best = 0;
  for(std::size_t row = 0; row < 201; ++row) {
    if(bitmap[(row * 801) + trace.argmax] > bitmap[(best * 801) + trace.argmax]) {
      best = row;
    }
  }
  std::println("[dpx] bitmap: the most hit row of the tone's column is {} = {:.1f} dBm", best, -0.5 * static_cast<double>(best));
  EXPECT_NEAR(-0.5 * static_cast<double>(best), level, 6.0);

  auto const lines = stats_of(set[2]);
  auto const columns = std::get<Grid>(set[2].x.points).count;
  std::println("[dpx] spectrogram: max {:.2f} dBm at column {} of {}", lines.max, lines.argmax % columns, columns);
  EXPECT_NEAR(lines.max, level, 6.0);
  EXPECT_NEAR(static_cast<double>(lines.argmax % columns), static_cast<double>(columns) / 2, 4.0);
}

TEST_F(RsaHardware, ARsaIqStreamSustainsEveryRateWithoutADroppedBlock) {
  open();
  EXPECT_TRUE(write_ok({{Id{"mode"}, Value{std::string{"iq"}}}, {Id{"iq.center"}, Value{1e9}}, {Id{"trigger.mode"}, Value{"auto"}}}).has_value());
  struct Row {
    double rate;
    CountSink own;
    CountSink through;
  };
  std::vector<Row> rows;
  for(int step = 0; step < 13; ++step) {
    double const rate = 56e6 / static_cast<double>(1U << static_cast<unsigned>(step));
    auto const report = write_ok({{Id{"iq.sample_rate"}, Value{rate}}}, "rate");
    ASSERT_TRUE(report.has_value());
    EXPECT_DOUBLE_EQ(real_of(current_values(*device, {"iq.sample_rate"}), "iq.sample_rate"), rate);
    // the plugin's own consumer: acquire into a sink that only counts
    CountSink own{3s};
    ASSERT_TRUE(device->acquire(own).has_value());
    rows.push_back(Row{.rate = rate, .own = own, .through = CountSink{0ms}});
  }
  // through a DeviceRunner, which owns the device and delivers every frame to its events
  IqRecorder recorder;
  runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  runner->watch();
  for(auto &row : rows) {
    ASSERT_TRUE(runner_write(*runner, recorder, {{Id{"iq.sample_rate"}, Value{row.rate}}}).has_value());
    auto const before = recorder.snapshot();
    std::this_thread::sleep_for(3s);
    auto const after = recorder.snapshot();
    row.through = after;
    row.through.samples -= before.samples;
    row.through.blocks -= before.blocks;
    row.through.gaps -= before.gaps;
    row.through.overloads -= before.overloads;
  }
  std::println("[iq rate] rate(S/s) | own: blocks samples/s gaps first-gap | runner: blocks samples/s gaps");
  for(auto const &row : rows) {
    double const through_rate = static_cast<double>(row.through.samples) / 3.0;
    std::println("[iq rate] {:.0f} | {} {:.0f} ({:.4f}) {} {} | {} {:.0f} ({:.4f}) {}", row.rate, row.own.blocks, row.own.rate(),
                 row.own.rate() / row.rate, row.own.gaps, row.own.first_block_gap, row.through.blocks, through_rate, through_rate / row.rate,
                 row.through.gaps);
    EXPECT_GT(row.own.rate(), 0.99 * row.rate) << row.rate;
    EXPECT_LE(row.own.gaps, 1U) << row.rate << ": only the first block of a run may carry a gap";
    EXPECT_GT(through_rate, 0.95 * row.rate) << row.rate;
    EXPECT_LE(row.through.gaps, 1U) << row.rate;
    EXPECT_NEAR(row.own.last_stop - row.own.first_start, static_cast<double>(row.own.samples) / row.rate,
                0.01 * static_cast<double>(row.own.samples) / row.rate)
        << row.rate << ": x follows the samples";
  }
  runner->close();
}

} // namespace
