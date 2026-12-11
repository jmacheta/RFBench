// The hardware tests of doc/plugins/soapy.md §5 and §6e and doc/development/hardware_bench.md: the LimeSDR-USB and the
// LibreSDR (plutosdr) on this bench, receive only. They skip unless RFBENCH_HARDWARE=1, and a test whose instrument is not
// found skips with a message naming it. Nothing transmits: the plugin never sets up TX (§2b). Every test has a time limit
// and closes its stream on every path, also on failure (the device destructor deactivates and closes it).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"

#include "soapy_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::soapy;
using namespace std::chrono_literals;
using steady_time = std::chrono::steady_clock::time_point;

bool hardware_requested() {
  char const *value = std::getenv("RFBENCH_HARDWARE"); // NOLINT(concurrency-mt-unsafe)
  return value != nullptr && std::string_view{value} == "1";
}

// A Progress that does nothing but allow the open to run.
class NullProgress final : public Progress {
public:
  void report(double, std::string_view) override {}
  void busy_until(steady_time, std::string_view) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override { return StopReason::none; }
};

class QuietHost final : public Host {
public:
  void log(Level, std::string) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

// Counts the frames of a timed acquisition without keeping them (an iq stream at tens of MS/s is large); stops at a deadline
// or after the first trace frame.
class CountingSink final : public Sink {
public:
  void report(double, std::string_view) override {}
  void busy_until(steady_time, std::string_view) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override {
    if (std::chrono::steady_clock::now() >= deadline_) {
      return StopReason::idle;
    }
    if (stop_after_trace_ && trace_frames_ >= 1) {
      return StopReason::idle;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    if (std::chrono::steady_clock::now() - start_ < skip_) {
      return; // the blocks the driver buffered before the rate write are not part of the measured rate
    }
    if (frame.stream == "iq") {
      ++iq_frames_;
      if (frame.gap) {
        ++gaps_;
      }
      // the iq x axis must be consecutive: each block starts where the previous one ended
      if (auto const *grid = std::get_if<Grid>(&frame.x.points); grid != nullptr) {
        if (have_last_stop_ && std::abs(grid->start - last_stop_) > 1e-9) {
          ++discontinuities_;
        }
        last_stop_ = grid->stop;
        have_last_stop_ = true;
      }
      if (auto const *samples = std::get_if<std::vector<std::complex<float>>>(&frame.channels[0].data); samples != nullptr) {
        iq_samples_ += samples->size();
      }
    } else if (frame.stream == "trace") {
      ++trace_frames_;
      if (keep_first_trace_ && !first_trace_.has_value()) {
        first_trace_ = std::move(frame);
      }
    }
  }
  void changed(Values, std::uint64_t) override {}
  void schema_changed() override {}

  void deadline(steady_time deadline) { deadline_ = deadline; }
  void stop_after_trace() { stop_after_trace_ = true; keep_first_trace_ = true; }
  // Skips the first `ms` of the run when the rate is measured: the driver's buffers hold older blocks then.
  void skip_first(steady_time start, std::chrono::milliseconds ms) {
    start_ = start;
    skip_ = ms;
  }
  [[nodiscard]] std::size_t iq_frames() const { return iq_frames_; }
  [[nodiscard]] std::size_t trace_frames() const { return trace_frames_; }
  [[nodiscard]] std::size_t gaps() const { return gaps_; }
  [[nodiscard]] std::size_t iq_samples() const { return iq_samples_; }
  [[nodiscard]] std::size_t discontinuities() const { return discontinuities_; }
  [[nodiscard]] std::optional<Frame> const &first_trace() const { return first_trace_; }

private:
  steady_time start_ = std::chrono::steady_clock::now(); // when the run starts, so a sink without skip_first counts every frame
  std::chrono::milliseconds skip_ = 0ms;
  steady_time deadline_ = steady_time::max();
  bool stop_after_trace_ = false;
  bool keep_first_trace_ = false;
  bool have_last_stop_ = false;
  double last_stop_ = 0;
  std::size_t iq_frames_ = 0;
  std::size_t trace_frames_ = 0;
  std::size_t gaps_ = 0;
  std::size_t iq_samples_ = 0;
  std::size_t discontinuities_ = 0;
  std::optional<Frame> first_trace_;
};

class RunnerRecorder final : public RunnerEvents {
public:
  void schema(Schema, Values, std::uint64_t) override {}
  void values(Values, std::uint64_t) override {}
  void frame(std::shared_ptr<Frame const>) override {}
  void busy(std::optional<steady_time>, std::string) override {}
  void unresponsive(std::optional<steady_time>) override {}
  void progress(OperationId, double, std::string) override {}
  void closed(std::optional<Error>) override {}
};

Value const *find(Values const &values, std::string_view id) {
  for (auto const &[value_id, value] : values) {
    if (value_id == id) {
      return &value;
    }
  }
  return nullptr;
}

double real(Values const &values, std::string_view id) {
  auto const *value = find(values, id);
  return value != nullptr && std::holds_alternative<double>(*value) ? std::get<double>(*value) : std::nan("");
}

Parameter const *find_param(Schema const &schema, std::string_view id) {
  auto const it = std::ranges::find_if(schema.parameters, [&](Parameter const &p) { return p.id == id; });
  return it == schema.parameters.end() ? nullptr : &*it;
}

// The overall bounds of a parameter's ranges, {0, 0} when it has none.
struct Span {
  double min = 0;
  double max = 0;
};
Span span_of(Schema const &schema, std::string_view id) {
  auto const *p = find_param(schema, id);
  Span span;
  if (p != nullptr && !p->ranges.empty()) {
    span.min = p->ranges.front().min;
    span.max = p->ranges.front().max;
    for (Range const &r : p->ranges) {
      span.min = std::min(span.min, r.min);
      span.max = std::max(span.max, r.max);
    }
  }
  return span;
}

// A value inside the parameter's range, near the wanted one.
double fit(double wanted, Span const &span) {
  if (span.min >= span.max) {
    return wanted;
  }
  return std::clamp(wanted, span.min, span.max);
}

// The first choice id of a parameter, or an empty string.
std::string first_choice(Schema const &schema, std::string_view id) {
  auto const *p = find_param(schema, id);
  return (p != nullptr && !p->choices.empty()) ? p->choices.front().id : std::string{};
}

class SoapyHardware : public testing::Test {
protected:
  void SetUp() override {
    if (!hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    auto const devices = enumerate_soapy("lime");
    if (devices.empty()) {
      GTEST_SKIP() << "no LimeSDR (SoapySDR driver=lime) on the bus"; // level 1 skips when the instrument is absent
    }
    auto const serial_it = devices.front().find("serial");
    serial_ = serial_it != devices.front().end() ? serial_it->second : std::string{};
    ready_ = true;
  }
  // The device destructor deactivates and closes the stream; nothing transmits, so there is no output to switch off.
  void TearDown() override {
    device_.reset();
    runner_.reset();
  }

  void open() {
    auto sdr = make_soapy_sdr("lime", serial_.empty() ? std::nullopt : std::optional<std::string>{serial_});
    ASSERT_TRUE(sdr.has_value()) << sdr.error().message;
    auto opened = open_soapy(std::move(*sdr), host_, progress_, clock_);
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device_ = std::move(*opened);
  }
  Device &dev() { return *device_; }
  WriteReport written(Values changes) {
    auto report = dev().write(changes, progress_);
    EXPECT_TRUE(report.has_value()) << (report ? "" : report.error().message);
    return report ? *report : WriteReport{};
  }

  std::string serial_;
  bool ready_ = false;
  QuietHost host_;
  NullProgress progress_;
  SteadyClock clock_;
  std::unique_ptr<Device> device_;
  std::unique_ptr<DeviceRunner> runner_;
};

TEST_F(SoapyHardware, ALimeSdrIsDiscovered) {
  SoapyDriver driver;
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  ASSERT_FALSE(found.empty()) << "the LimeSDR was not discovered";
  EXPECT_EQ(found[0].serial, serial_);
  EXPECT_TRUE(found[0].address.starts_with("soapy:driver=lime"));
  EXPECT_TRUE(found[0].label.starts_with("LimeSDR")) << "the label names the unit: " << found[0].label;
  EXPECT_FALSE(found[0].in_use);
  std::printf("[discovery] %s — %s\n", found[0].address.c_str(), found[0].label.c_str());
}

TEST_F(SoapyHardware, ALimeSdrOpens) {
  open();
  auto const all = dev().read({}, progress_);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  EXPECT_TRUE(std::get<std::string>(*find(*all, "info.hardware")).starts_with("LimeSDR")) << "info.hardware";
  // the LimeSDR does not report its serial through getHardwareInfo; the discovery finds it by enumeration instead
  std::printf("[open] info.serial '%s' (discovery serial '%s')\n", std::get<std::string>(*find(*all, "info.serial")).c_str(), serial_.c_str());
  auto const schema = dev().schema();
  std::printf("[open] %s\n", schema.device_label.c_str());
  for (Parameter const &p : schema.parameters) {
    if (!p.ranges.empty()) {
      std::printf("[open] %s %g..%g\n", p.id.c_str(), p.ranges.front().min, p.ranges.back().max);
    }
    if (p.id == "antenna") {
      for (Choice const &choice : p.choices) {
        std::printf("[open] antenna %s\n", choice.id.c_str());
      }
    }
  }
}

TEST_F(SoapyHardware, ALimeSdrReadsBackEverySetting) {
  open();
  Schema const schema = dev().schema();
  auto const check_one = [&](Id const &id, Value value) {
    auto const report = written({{id, value}});
    ASSERT_EQ(report.results.size(), 1u);
    auto const &result = report.results[0];
    EXPECT_NE(result.outcome, Outcome::rejected) << id << ": " << result.message;
    auto const back = dev().read(std::vector<Id>{id}, progress_);
    ASSERT_TRUE(back.has_value());
    if (result.outcome == Outcome::coerced) {
      std::printf("[coerced] %s\n", id.c_str());
    }
  };
  // a sample rate and a bandwidth that fit the device (bandwidth at most the sample rate, both inside their ranges)
  double const rate = fit(10e6, span_of(schema, "rf.sample_rate"));
  double const bandwidth = fit(std::min(rate, span_of(schema, "rf.bandwidth").max), span_of(schema, "rf.bandwidth"));
  check_one("rf.frequency", Value{fit(433e6, span_of(schema, "rf.frequency"))});
  check_one("rf.sample_rate", Value{rate});
  check_one("rf.bandwidth", Value{bandwidth});
  check_one("gain", Value{fit(20.0, span_of(schema, "gain"))});
  for (Parameter const &p : schema.parameters) {
    if (p.id.starts_with("gain.") && !p.ranges.empty()) {
      check_one(p.id, Value{fit((p.ranges.front().min + p.ranges.front().max) / 2, span_of(schema, p.id))});
    }
  }
  std::string const antenna = first_choice(schema, "antenna");
  if (!antenna.empty()) {
    check_one("antenna", Value{antenna});
  }
  check_one("channel", Value{std::int64_t{0}});
  check_one("trace.fft_size", Value{std::int64_t{4096}});
  check_one("trace.window", Value{std::string{"hann"}});
}

TEST_F(SoapyHardware, ALimeSdrStreamsTenSecondsOfIqAtTenMSpsWithNoGap) {
  open();
  written({{Id{"rf.sample_rate"}, Value{10e6}}});
  CountingSink sink;
  auto const start = std::chrono::steady_clock::now();
  sink.deadline(start + 10s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  double const elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  double const rate_msps = static_cast<double>(sink.iq_samples()) / elapsed_s / 1e6;
  std::printf("[iq 10 MS/s] %zu iq frames, %zu samples in %.2f s, %zu gaps, %zu x-discontinuities, mean %.2f MS/s\n", sink.iq_frames(),
              sink.iq_samples(), elapsed_s, sink.gaps(), sink.discontinuities(), rate_msps);
  EXPECT_GT(sink.iq_frames(), 0u);
  EXPECT_EQ(sink.gaps(), 0u) << "the iq stream overflowed within 10 s at 10 MS/s";
  EXPECT_EQ(sink.discontinuities(), 0u) << "the iq x axis is not consecutive";
}

TEST_F(SoapyHardware, ALimeSdrFindsTheHighestSustainableSampleRate) {
  open();
  // the steps of doc/plugins/soapy.md §5; the run stops at the first rate the device does not sustain
  double const steps[] = {10e6, 15e6, 20e6, 25e6, 30e6, 40e6, 50e6, 61.44e6};
  double highest_sustained = 0;
  for (double rate : steps) {
    auto const report = written({{Id{"rf.sample_rate"}, Value{rate}}});
    ASSERT_EQ(report.results.size(), 1u);
    EXPECT_EQ(report.results[0].outcome, Outcome::applied) << "the rate write was not applied: " << report.results[0].message;
    auto const back = dev().read(std::vector<Id>{"rf.sample_rate"}, progress_);
    ASSERT_TRUE(back.has_value());
    double const read_back = real(*back, "rf.sample_rate"); // the chip's rate, which is not always the requested one
    CountingSink sink;
    auto const start = std::chrono::steady_clock::now();
    sink.skip_first(start, 100ms);
    sink.deadline(start + 10s);
    (void)dev().acquire(sink);
    double const elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start - 100ms).count();
    double const measured_msps = static_cast<double>(sink.iq_samples()) / elapsed_s / 1e6;
    // sustained: no gap and the host keeps up with what the device reads out (§5)
    bool const sustained = sink.gaps() == 0 && measured_msps >= 0.98 * read_back / 1e6;
    std::printf("[rate] asked %6.2f MS/s, device reads %6.2f MS/s: measured %6.2f MS/s (%5.1f MB/s CF32), %zu gaps -> %s\n", rate / 1e6,
                read_back / 1e6, measured_msps, measured_msps * 8, sink.gaps(), sustained ? "sustained" : "NOT sustained");
    if (!sustained) {
      break;
    }
    highest_sustained = read_back;
  }
  std::printf("[rate] highest sustained %6.2f MS/s = %5.1f MB/s of CF32\n", highest_sustained / 1e6, highest_sustained * 8 / 1e6);
  EXPECT_GT(highest_sustained, 0.0);
}

TEST_F(SoapyHardware, ALimeSdrTraceFrameAtOneHundredMHz) {
  open();
  written({{Id{"rf.frequency"}, Value{100e6}}, {Id{"rf.sample_rate"}, Value{2e6}}});
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  EXPECT_EQ(frame.stream, "trace");
  ASSERT_EQ(frame.channels.size(), 1u);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBFS");
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_GT(magnitude->size(), 0u);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float x) { return std::isfinite(x) && x >= -300.0F; })) << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_EQ(grid->count, magnitude->size());
  // the axis is centred on the read-back frequency and spans about the sample rate
  auto const back = dev().read(std::vector<Id>{"rf.frequency", "rf.sample_rate"}, progress_);
  ASSERT_TRUE(back.has_value());
  double const freq = real(*back, "rf.frequency");
  double const rate = real(*back, "rf.sample_rate");
  EXPECT_NEAR((grid->start + grid->stop) / 2, freq, rate);
  EXPECT_NEAR(grid->stop - grid->start + rate / static_cast<double>(grid->count), rate, rate * 0.01);
  std::printf("[trace] %zu bins, axis %g..%g Hz around %g, max %.1f dBFS\n", grid->count, grid->start, grid->stop, freq,
              *std::max_element(magnitude->begin(), magnitude->end()));
}

TEST_F(SoapyHardware, ALimeSdrCloseDuringAReadStreamReturnsWithin200Ms) {
  open();
  written({{Id{"rf.sample_rate"}, Value{2e6}}});
  RunnerRecorder recorder;
  runner_ = std::make_unique<DeviceRunner>(nullptr, std::move(device_), std::make_unique<QuietHost>(), recorder, clock_);
  runner_->watch();
  std::this_thread::sleep_for(200ms); // let the acquisition start
  auto const start = std::chrono::steady_clock::now();
  runner_->close();
  auto const elapsed = std::chrono::steady_clock::now() - start;
  std::printf("[close] returned after %lld ms\n", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
  EXPECT_LT(elapsed, 200ms);
  runner_.reset();
  device_.reset();
}

// ---- the LibreSDR (plutosdr) on this bench, receive only (doc/plugins/soapy.md §6e) ----
// Parameterized by transport: "usb" and "ip". A variant skips when its transport is not found, and also when the open of
// its address fails — the module caches enumeration results process-wide (§6a), so a listed device may be gone.

class PlutoHardware : public testing::TestWithParam<std::string> {
protected:
  void SetUp() override {
    if (!hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    std::string const prefix = GetParam() + ":";
    // The first plutosdr enumeration in the process scans USB and the network and costs about 1.6 s; the module caches its
    // results, so the later rounds of this run return them at once (doc/plugins/soapy.md §6a).
    auto const scan_start = std::chrono::steady_clock::now();
    auto const devices = enumerate_soapy("plutosdr");
    auto const scan_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - scan_start).count();
    std::printf("[discovery] plutosdr enumeration (%s variant) took %lld ms\n", GetParam().c_str(), static_cast<long long>(scan_ms));
    for (auto const &info : devices) {
      auto const uri_it = info.find("uri");
      if (uri_it != info.end() && uri_it->second.starts_with(prefix)) {
        uri_ = uri_it->second;
        break;
      }
    }
    if (uri_.empty()) {
      GTEST_SKIP() << "no LibreSDR on the " << GetParam() << " transport (SoapySDR driver=plutosdr)";
    }
    // The product open, through the driver's address and wire format; a failure here is the clean skip of §6e.
    SoapyDriver driver;
    auto opened = driver.open("soapy:driver=plutosdr,uri=" + uri_, host_, progress_);
    if (!opened.has_value()) {
      GTEST_SKIP() << "cannot open the LibreSDR at " << uri_ << ": " << opened.error().message;
    }
    device_ = std::move(*opened);
  }
  // The device destructor deactivates and closes the stream; nothing transmits, so there is no output to switch off.
  void TearDown() override {
    device_.reset();
    runner_.reset();
  }

  // Opens the device on one wire format for the rate test, which measures CF32 and CS16 itself (§6d). It returns false and
  // fills open_error_ on failure so the caller asserts in the test body — an ASSERT here would only leave device_ null.
  [[nodiscard]] bool open_on_format(std::string const &format) {
    auto sdr = make_soapy_sdr("plutosdr", std::nullopt, std::optional<std::string>{uri_});
    if (!sdr.has_value()) {
      open_error_ = sdr.error().message;
      return false;
    }
    auto opened = open_soapy(std::move(*sdr), host_, progress_, clock_, format);
    if (!opened.has_value()) {
      open_error_ = opened.error().message;
      return false;
    }
    device_ = std::move(*opened);
    return true;
  }

  Device &dev() { return *device_; }
  WriteReport written(Values changes) {
    auto report = dev().write(changes, progress_);
    EXPECT_TRUE(report.has_value()) << (report ? "" : report.error().message);
    return report ? *report : WriteReport{};
  }

  std::string uri_;
  std::string open_error_;
  QuietHost host_;
  NullProgress progress_;
  SteadyClock clock_;
  std::unique_ptr<Device> device_;
  std::unique_ptr<DeviceRunner> runner_;
};

INSTANTIATE_TEST_SUITE_P(Pluto, PlutoHardware, testing::Values("usb", "ip"));

TEST_P(PlutoHardware, APlutoSdrIsDiscovered) {
  SoapyDriver driver;
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  std::string const want = "soapy:driver=plutosdr,uri=" + uri_;
  auto const it = std::ranges::find_if(found, [&](Found const &f) { return f.address == want; });
  ASSERT_NE(it, found.end()) << "the LibreSDR was not discovered on the " << GetParam() << " transport";
  EXPECT_TRUE(it->label.starts_with("PlutoSDR")) << "the label names the unit and shows the transport: " << it->label;
  EXPECT_TRUE(it->serial.empty()) << "the enumeration carries no serial (§6a)";
  EXPECT_FALSE(it->in_use);
  std::printf("[discovery] %s — %s\n", it->address.c_str(), it->label.c_str());
}

TEST_P(PlutoHardware, APlutoSdrOpens) {
  auto const all = dev().read({}, progress_);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  EXPECT_EQ(std::get<std::string>(*find(*all, "info.hardware")), "ADALM-PLUTO") << "info.hardware";
  EXPECT_TRUE(std::get<std::string>(*find(*all, "info.serial")).empty()) << "the module reports no serial key (§6a)";
  auto const schema = dev().schema();
  std::printf("[open] %s at %s\n", schema.device_label.c_str(), uri_.c_str());
  for (Parameter const &p : schema.parameters) {
    if (!p.ranges.empty()) {
      std::printf("[open] %s %g..%g\n", p.id.c_str(), p.ranges.front().min, p.ranges.back().max);
    }
    if (p.id == "antenna") {
      for (Choice const &choice : p.choices) {
        std::printf("[open] antenna %s\n", choice.id.c_str());
      }
    }
  }
}

TEST_P(PlutoHardware, APlutoSdrReadsBackEverySetting) {
  Schema const schema = dev().schema();
  auto const check_one = [&](Id const &id, Value value) {
    auto const report = written({{id, value}});
    ASSERT_EQ(report.results.size(), 1u);
    auto const &result = report.results[0];
    EXPECT_NE(result.outcome, Outcome::rejected) << id << ": " << result.message;
    auto const back = dev().read(std::vector<Id>{id}, progress_);
    ASSERT_TRUE(back.has_value());
    if (result.outcome == Outcome::coerced) {
      std::printf("[coerced] %s\n", id.c_str());
    }
  };
  double const rate = fit(4e6, span_of(schema, "rf.sample_rate"));
  double const bandwidth = fit(std::min(rate, span_of(schema, "rf.bandwidth").max), span_of(schema, "rf.bandwidth"));
  check_one("rf.frequency", Value{fit(433e6, span_of(schema, "rf.frequency"))});
  check_one("rf.sample_rate", Value{rate});
  check_one("rf.bandwidth", Value{bandwidth});
  check_one("gain", Value{fit(20.0, span_of(schema, "gain"))});
  for (Parameter const &p : schema.parameters) {
    if (p.id.starts_with("gain.") && !p.ranges.empty()) {
      check_one(p.id, Value{fit((p.ranges.front().min + p.ranges.front().max) / 2, span_of(schema, p.id))});
    }
  }
  std::string const antenna = first_choice(schema, "antenna");
  if (!antenna.empty()) {
    check_one("antenna", Value{antenna});
  }
  check_one("channel", Value{std::int64_t{0}});
  check_one("trace.fft_size", Value{std::int64_t{4096}});
  check_one("trace.window", Value{std::string{"hann"}});
}

TEST_P(PlutoHardware, APlutoSdrStreamsTenSecondsOfIqAtTwoMSpsWithNoGap) {
  written({{Id{"rf.sample_rate"}, Value{2e6}}});
  CountingSink sink;
  auto const start = std::chrono::steady_clock::now();
  sink.deadline(start + 10s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  double const elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  double const rate_msps = static_cast<double>(sink.iq_samples()) / elapsed_s / 1e6;
  std::printf("[iq 2 MS/s %s] %zu iq frames, %zu samples in %.2f s, %zu gaps, %zu x-discontinuities, mean %.2f MS/s\n", GetParam().c_str(),
              sink.iq_frames(), sink.iq_samples(), elapsed_s, sink.gaps(), sink.discontinuities(), rate_msps);
  EXPECT_GT(sink.iq_frames(), 0u);
  EXPECT_EQ(sink.gaps(), 0u) << "the iq stream reported a gap within 10 s at 2 MS/s";
  EXPECT_EQ(sink.discontinuities(), 0u) << "the iq x axis is not consecutive";
}

TEST_P(PlutoHardware, APlutoSdrFindsTheHighestSustainableSampleRate) {
  device_.reset(); // the rate test opens each wire format itself; the busy guard counts sessions (§6a)
  double const steps[] = {1e6, 2e6, 2.5e6, 3e6, 4e6, 5e6, 6e6, 8e6, 10e6, 12e6, 15e6, 20e6, 25e6, 30e6};
  for (char const *format : {"CF32", "CS16"}) {
    ASSERT_TRUE(open_on_format(format)) << open_error_;
    double highest_sustained = 0;
    for (double rate : steps) {
      auto const report = written({{Id{"rf.sample_rate"}, Value{rate}}});
      ASSERT_EQ(report.results.size(), 1u);
      EXPECT_EQ(report.results[0].outcome, Outcome::applied) << "the rate write was not applied: " << report.results[0].message;
      auto const back = dev().read(std::vector<Id>{"rf.sample_rate"}, progress_);
      ASSERT_TRUE(back.has_value());
      double const read_back = real(*back, "rf.sample_rate");
      CountingSink sink;
      auto const start = std::chrono::steady_clock::now();
      sink.skip_first(start, 100ms);
      sink.deadline(start + 10s);
      (void)dev().acquire(sink);
      double const elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start - 100ms).count();
      double const measured_msps = static_cast<double>(sink.iq_samples()) / elapsed_s / 1e6;
      // sustained: no gap and the host keeps up with what the device reads out (§6e); this module never reports a gap (§6d)
      bool const sustained = sink.gaps() == 0 && measured_msps >= 0.98 * read_back / 1e6;
      std::printf("[rate %s %s] asked %6.2f MS/s, device reads %6.2f MS/s: measured %6.2f MS/s (%5.1f MB/s), %zu gaps -> %s\n", GetParam().c_str(),
                  format, rate / 1e6, read_back / 1e6, measured_msps, measured_msps * 8, sink.gaps(), sustained ? "sustained" : "NOT sustained");
      if (!sustained) {
        break;
      }
      highest_sustained = read_back;
    }
    std::printf("[rate %s %s] highest sustained %6.2f MS/s = %5.1f MB/s\n", GetParam().c_str(), format, highest_sustained / 1e6,
                highest_sustained * 8 / 1e6);
    EXPECT_GT(highest_sustained, 0.0);
    device_.reset(); // close before the next format
  }
}

TEST_P(PlutoHardware, APlutoSdrTraceFrameAtOneHundredMHz) {
  written({{Id{"rf.frequency"}, Value{100e6}}, {Id{"rf.sample_rate"}, Value{2e6}}});
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  EXPECT_EQ(frame.stream, "trace");
  ASSERT_EQ(frame.channels.size(), 1u);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBFS");
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_GT(magnitude->size(), 0u);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float x) { return std::isfinite(x) && x >= -300.0F; })) << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_EQ(grid->count, magnitude->size());
  auto const back = dev().read(std::vector<Id>{"rf.frequency", "rf.sample_rate"}, progress_);
  ASSERT_TRUE(back.has_value());
  double const freq = real(*back, "rf.frequency");
  double const rate = real(*back, "rf.sample_rate");
  EXPECT_NEAR((grid->start + grid->stop) / 2, freq, rate);
  EXPECT_NEAR(grid->stop - grid->start + rate / static_cast<double>(grid->count), rate, rate * 0.01);
  std::printf("[trace %s] %zu bins, axis %g..%g Hz around %g, max %.1f dBFS\n", GetParam().c_str(),
              static_cast<std::size_t>(grid->count), grid->start, grid->stop, freq, *std::max_element(magnitude->begin(), magnitude->end()));
}

TEST_P(PlutoHardware, APlutoSdrCloseDuringAReadStreamReturnsWithin200Ms) {
  RunnerRecorder recorder;
  runner_ = std::make_unique<DeviceRunner>(nullptr, std::move(device_), std::make_unique<QuietHost>(), recorder, clock_);
  runner_->watch();
  std::this_thread::sleep_for(200ms); // let the acquisition start
  auto const start = std::chrono::steady_clock::now();
  runner_->close();
  auto const elapsed = std::chrono::steady_clock::now() - start;
  std::printf("[close %s] returned after %lld ms\n", GetParam().c_str(),
              static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
  EXPECT_LT(elapsed, 200ms);
  runner_.reset();
  device_.reset();
}

TEST_P(PlutoHardware, APlutoSdrSecondOpenIsBusy) {
  // SetUp holds this transport's device open; a second plutosdr open must be refused while it is (§6a).
  SoapyDriver driver;
  std::string const other_uri = GetParam() == "usb" ? std::string("ip:libre.local") : std::string("usb:3.45.5");
  auto const result = driver.open("soapy:driver=plutosdr,uri=" + other_uri, host_, progress_);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::busy) << "the second plutosdr open was not busy: " << result.error().message;
  std::printf("[busy %s] %s refused while %s is open: %s\n", GetParam().c_str(), other_uri.c_str(), uri_.c_str(), result.error().message.c_str());
}

} // namespace