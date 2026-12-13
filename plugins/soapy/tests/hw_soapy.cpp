// The hardware tests of doc/plugins/soapy.md §5 and §6e and doc/development/hardware_bench.md: the LimeSDR-USB and the
// LibreSDR (plutosdr) on this bench, receive only. They skip unless RFBENCH_HARDWARE=1, and a test whose instrument is not
// found skips with a message naming it. Nothing transmits: the plugin never sets up TX (§2b). Every test has a time limit
// and closes its stream on every path, also on failure (the device destructor deactivates and closes it).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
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
    if (stop_after_trace_frames_ != 0 && trace_frames_ >= stop_after_trace_frames_) {
      return StopReason::idle;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    auto const now = std::chrono::steady_clock::now();
    if (!first_frame_.has_value()) {
      first_frame_ = now; // the stream is set up by the first acquire (§2c): the rate counts from its first frame
    }
    if (now - first_frame_.value() < skip_) {
      return; // the blocks the driver buffered before the rate write are not part of the measured rate
    }
    if (!counted_from_.has_value()) {
      counted_from_ = now;
    }
    counted_until_ = now;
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
        first_trace_ = frame; // a copy: the frame may still be kept as the last one
      }
      if (keep_last_trace_) {
        last_trace_ = std::move(frame);
      }
    }
  }
  void changed(Values, std::uint64_t) override {}
  void schema_changed() override {}

  void deadline(steady_time deadline) { deadline_ = deadline; }
  void stop_after_trace() { stop_after_trace_ = true; keep_first_trace_ = true; }
  // Stops once n trace frames have arrived; with keep_last_trace() the last one is kept.
  void stop_after_trace_frames(std::size_t n) {
    stop_after_trace_frames_ = n;
    keep_last_trace_ = true;
  }
  // Keeps the first and the last trace frame of the run.
  void keep_first_and_last() {
    keep_first_trace_ = true;
    keep_last_trace_ = true;
  }
  // Skips the first `ms` after the first frame when the rate is measured: the driver's buffers hold older blocks then.
  void skip_first(std::chrono::milliseconds ms) { skip_ = ms; }
  // The time between the first and the last counted frame, in seconds.
  [[nodiscard]] double counted_seconds() const {
    if (!counted_from_.has_value()) {
      return 0;
    }
    return std::chrono::duration<double>(counted_until_ - counted_from_.value()).count();
  }
  [[nodiscard]] std::size_t iq_frames() const { return iq_frames_; }
  [[nodiscard]] std::size_t trace_frames() const { return trace_frames_; }
  [[nodiscard]] std::size_t gaps() const { return gaps_; }
  [[nodiscard]] std::size_t iq_samples() const { return iq_samples_; }
  [[nodiscard]] std::size_t discontinuities() const { return discontinuities_; }
  [[nodiscard]] std::optional<Frame> const &first_trace() const { return first_trace_; }
  [[nodiscard]] std::optional<Frame> const &last_trace() const { return last_trace_; }

private:
  std::optional<steady_time> first_frame_;
  std::optional<steady_time> counted_from_;
  steady_time counted_until_;
  std::chrono::milliseconds skip_ = 0ms;
  steady_time deadline_ = steady_time::max();
  bool stop_after_trace_ = false;
  bool keep_first_trace_ = false;
  bool have_last_stop_ = false;
  std::size_t stop_after_trace_frames_ = 0;
  bool keep_last_trace_ = false;
  double last_stop_ = 0;
  std::size_t iq_frames_ = 0;
  std::size_t trace_frames_ = 0;
  std::size_t gaps_ = 0;
  std::size_t iq_samples_ = 0;
  std::size_t discontinuities_ = 0;
  std::optional<Frame> first_trace_;
  std::optional<Frame> last_trace_;
};

class RunnerRecorder final : public RunnerEvents {
public:
  void schema(Schema, Values, std::uint64_t) override {}
  void values(Values, std::uint64_t) override {}
  void frame(std::shared_ptr<Frame const>) override {
    {
      std::scoped_lock const lock{mutex};
      ++frames;
    }
    condition.notify_all();
  }
  void busy(std::optional<steady_time>, std::string) override {}
  void unresponsive(std::optional<steady_time>) override {}
  void progress(OperationId, double, std::string) override {}
  void closed(std::optional<Error>) override {}

  // Waits until n frames arrived, up to the timeout; true when they did.
  [[nodiscard]] bool wait_for_frames(std::size_t wanted, std::chrono::milliseconds timeout) {
    std::unique_lock lock{mutex};
    return condition.wait_for(lock, timeout, [this, wanted] { return frames >= wanted; });
  }

  std::mutex mutex;
  std::condition_variable condition;
  std::size_t frames = 0;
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

// The LO guard of doc/plugins/soapy.md §3b at the default RBW 10 kHz and the rectangle window: 150 kHz + 8 bins = 230 kHz.
double const lo_guard_hz = 150e3 + 8 * 10e3;

// The span whose derivation gives the wanted sample rate: span + guard = 0.8 · rate / 2 (§3b steps 2 and 4).
double span_for_rate(double rate) {
  return rate * 0.8 / 2 - lo_guard_hz;
}

// The first choice id of a parameter, or an empty string.
std::string first_choice(Schema const &schema, std::string_view id) {
  auto const *p = find_param(schema, id);
  return (p != nullptr && !p->choices.empty()) ? p->choices.front().id : std::string{};
}

// The noise floor at each seam of a stepped frame (§3b step 8) is within `tolerance_db` of the noise floor across it: a
// stitching artifact — a biased near-LO floor, a leaked DC spike, a filter cutoff at a sub-window edge — is a step at the
// boundary between two sub-windows. The check compares the 25th-percentile level of the band just below the seam (the
// previous sub-window's last bins) with that of the band just above it (the next sub-window's first bins). The boundary
// placement lets a slow frequency feature — an antenna null or a station that straddles the seam — move both sides
// together without reading as a seam jump, and the low percentile tracks the clean noise floor while the bench's
// intermittent stations — which raise some bins above it — are ignored (P5s2-r1: the bench's 489–530 MHz null and its
// stations read as seam jumps against offset-band medians of a single frame).
void expect_seams_continuous(std::vector<float> const &magnitude, std::size_t n_steps, double tolerance_db) {
  std::size_t const count = magnitude.size();
  auto const percentile = [](std::vector<float> values, double p) {
    std::ranges::sort(values);
    if (values.empty()) {
      return std::numeric_limits<double>::quiet_NaN();
    }
    std::size_t const idx = static_cast<std::size_t>(p * static_cast<double>(values.size() - 1));
    return static_cast<double>(values[idx]);
  };
  auto const slice = [&](std::size_t from, std::size_t to) {
    std::vector<float> part;
    for (std::size_t i = std::min(from, count); i < std::min(to, count); ++i) {
      part.push_back(magnitude[i]);
    }
    return part;
  };
  std::size_t const band = std::max<std::size_t>(10, count / 300);
  for (std::size_t step = 1; step < n_steps; ++step) {
    std::size_t const seam = step * (count - 1) / n_steps;
    std::vector<float> const below = slice(seam > band ? seam - band : 0, seam);
    std::vector<float> const above = slice(seam, std::min(count, seam + band + 1));
    double const lo = percentile(below, 0.25);
    double const hi = percentile(above, 0.25);
    if (std::isnan(lo) || std::isnan(hi)) {
      continue;
    }
    EXPECT_NEAR(lo, hi, tolerance_db) << "the noise floor jumps at the seam of step " << step;
  }
}

/**
 * Writes one setting and checks that the read-back carries the value the write reported; shared by the read-back
 * tests of both fixtures.
 *
 * @param device the open device
 * @param progress the write's and the read's progress sink
 * @param id the parameter
 * @param value the value to write
 */
void check_setting(Device &device, NullProgress &progress, Id const &id, Value value) {
  auto report = device.write({{id, value}}, progress);
  ASSERT_TRUE(report.has_value()) << (report ? "" : report.error().message);
  if (!report) {
    return;
  }
  ASSERT_EQ(report->results.size(), 1u);
  auto const &result = report->results[0];
  EXPECT_NE(result.outcome, Outcome::rejected) << id << ": " << result.message;
  auto const back = device.read(std::vector<Id>{id}, progress);
  ASSERT_TRUE(back.has_value());
  auto const *got = find(*back, id);
  ASSERT_NE(got, nullptr) << id << ": the read-back has no entry";
  ASSERT_EQ(got->index(), result.value.index()) << id << ": " << result.message;
  if (auto const *want = std::get_if<double>(&result.value)) {
    auto const *back_number = std::get_if<double>(got);
    ASSERT_TRUE(back_number != nullptr) << id;
    EXPECT_NEAR(*back_number, *want, 1e-6 + 1e-9 * std::abs(*want)) << id; // within the device's float precision
  } else if (auto const *want = std::get_if<std::int64_t>(&result.value)) {
    EXPECT_EQ(std::get<std::int64_t>(*got), *want) << id;
  } else if (auto const *want = std::get_if<std::string>(&result.value)) {
    EXPECT_EQ(std::get<std::string>(*got), *want) << id;
  } else if (auto const *want = std::get_if<bool>(&result.value)) {
    EXPECT_EQ(std::get<bool>(*got), *want) << id;
  }
  if (result.outcome == Outcome::coerced) {
    std::printf("[coerced] %s\n", id.c_str());
  }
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
  auto const check_one = [&](Id const &id, Value value) { check_setting(dev(), progress_, id, std::move(value)); };
  // The writable settings of the P5s1 schema: the window, the RBW, the gain, the antenna, the channel, the FFT window and
  // the display values; rf.* and trace.fft_size are read-only results (§3b) and are not written.
  check_one("sweep.center", Value{fit(433e6, span_of(schema, "sweep.center"))});
  check_one("sweep.span", Value{2e6});
  check_one("rbw", Value{20e3});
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
  check_one("ref_level", Value{-20.0});
  check_one("display.range", Value{80.0});
  check_one("trace.window", Value{std::string{"hann"}});
}

TEST_F(SoapyHardware, ALimeSdrStreamsTenSecondsOfIqAtTenMSpsWithNoGap) {
  open();
  // the window that derives 10 MS/s (§3b): span + guard = 0.8 · rate / 2
  auto const report = written({{Id{"sweep.span"}, Value{span_for_rate(10e6)}}});
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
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
  // the steps of doc/plugins/soapy.md §5, as windows that derive the rate (§3b); the run stops at the first rate the
  // device does not sustain
  double const steps[] = {10e6, 15e6, 20e6, 25e6, 30e6, 40e6, 50e6, 61.44e6};
  double highest_sustained = 0;
  for (double rate : steps) {
    auto const report = written({{Id{"sweep.span"}, Value{span_for_rate(rate)}}});
    ASSERT_EQ(report.results.size(), 1u);
    EXPECT_EQ(report.results[0].outcome, Outcome::applied) << "the window write was not applied: " << report.results[0].message;
    auto const back = dev().read(std::vector<Id>{"rf.sample_rate"}, progress_);
    ASSERT_TRUE(back.has_value());
    double const read_back = real(*back, "rf.sample_rate"); // the chip's rate, which is not always the requested one
    CountingSink sink;
    auto const start = std::chrono::steady_clock::now();
    sink.skip_first(100ms);
    sink.deadline(start + 10s);
    (void)dev().acquire(sink);
    double const elapsed_s = sink.counted_seconds();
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
  // the 99–101 MHz window (§3b): the frame's axis is exactly the window and the LO sits outside it
  written({{Id{"sweep.center"}, Value{100e6}}});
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
  EXPECT_DOUBLE_EQ(grid->start, 99e6);
  EXPECT_DOUBLE_EQ(grid->stop, 101e6);
  // the LO is outside the window: below the start, at least the guard away
  auto const back = dev().read(std::vector<Id>{"rf.frequency"}, progress_);
  ASSERT_TRUE(back.has_value());
  double const lo = real(*back, "rf.frequency");
  EXPECT_LT(lo, 99e6) << "the LO is not below the window";
  std::printf("[trace] %zu bins, axis %g..%g Hz, LO %g Hz, max %.1f dBFS\n", grid->count, grid->start, grid->stop, lo,
              *std::max_element(magnitude->begin(), magnitude->end()));
}

TEST_F(SoapyHardware, ALimeSdrTraceFrameAcrossTheFmBand) {
  open();
  // The FM antenna is on LNAW (doc/development/hardware_bench.md); the window 96–104 MHz at RBW 10 kHz (§3b)
  auto const schema = dev().schema();
  std::string fm_antenna;
  for (Parameter const &p : schema.parameters) {
    if (p.id == "antenna") {
      for (Choice const &choice : p.choices) {
        if (choice.id == "lnaw" || choice.label == "LNAW") {
          fm_antenna = choice.id;
        }
      }
    }
  }
  if (fm_antenna.empty()) {
    GTEST_SKIP() << "the LimeSDR reports no LNAW antenna";
  }
  written({{Id{"antenna"}, Value{fm_antenna}}, {Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}},
           {Id{"rbw"}, Value{10e3}}});
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  // the axis is exactly the written window; the bin at the LO — where the DC spike sits — is outside it
  EXPECT_DOUBLE_EQ(grid->start, 96e6);
  EXPECT_DOUBLE_EQ(grid->stop, 104e6);
  auto const back = dev().read(std::vector<Id>{"rf.frequency"}, progress_);
  ASSERT_TRUE(back.has_value());
  double const lo = real(*back, "rf.frequency");
  EXPECT_LT(lo, 96e6) << "the LO is not outside the window";
  // The LO sits at least the guard (§3b step 2) below the window, so the DC spike's skirt — measured to reach about
  // 100 kHz from the LO on this unit — stays outside the frame.
  EXPECT_GE(96e6 - lo, lo_guard_hz - 1e-6) << "the LO is closer to the window than the guard";
  // the maximum is an FM station on the antenna, well above the noise floor
  auto const peak = std::max_element(magnitude->begin(), magnitude->end());
  std::size_t const index = static_cast<std::size_t>(peak - magnitude->begin());
  double const peak_hz = grid->start + (grid->stop - grid->start) * static_cast<double>(index) / static_cast<double>(grid->count - 1);
  std::printf("[fm] %zu bins, axis %g..%g Hz, max %.1f dBFS at %g Hz\n", grid->count, grid->start, grid->stop, *peak, peak_hz);
  EXPECT_GT(*peak, -80.0F) << "no FM station on the antenna (the bench has one on LNAW)";
  // The level axis at the edges, as diagnostics: the bench carries its own signals there (an FM station at the window's
  // lower edge, 2026-12-12), so the edges are printed and not asserted against the median.
  std::vector<double> sorted(magnitude->begin(), magnitude->end());
  std::ranges::sort(sorted);
  double const median_dbfs = sorted[sorted.size() / 2];
  std::size_t const edge = std::max<std::size_t>(1, magnitude->size() / 100);
  double const first_max = *std::max_element(magnitude->begin(), magnitude->begin() + static_cast<std::ptrdiff_t>(edge));
  double const last_max = *std::max_element(magnitude->end() - static_cast<std::ptrdiff_t>(edge), magnitude->end());
  std::printf("[fm] median %.1f dBFS, first %zu max %.1f, last %zu max %.1f\n", median_dbfs, edge, first_max, edge, last_max);
}

TEST_F(SoapyHardware, ALimeSdrMaxHoldIsAtLeastClearWrite) {
  open();
  // The FM antenna is on LNAW (doc/development/hardware_bench.md); the window 88–108 MHz at RBW 10 kHz (§3b)
  auto const schema = dev().schema();
  std::string fm_antenna;
  for (Parameter const &p : schema.parameters) {
    if (p.id == "antenna") {
      for (Choice const &choice : p.choices) {
        if (choice.id == "lnaw" || choice.label == "LNAW") {
          fm_antenna = choice.id;
        }
      }
    }
  }
  if (fm_antenna.empty()) {
    GTEST_SKIP() << "the LimeSDR reports no LNAW antenna";
  }
  written({{Id{"antenna"}, Value{fm_antenna}}, {Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw"}, Value{10e3}}});
  // one clear-write frame as a baseline: printed, not asserted (see the doc's §5 row)
  CountingSink clear;
  clear.stop_after_trace();
  clear.deadline(std::chrono::steady_clock::now() + 30s);
  auto const clear_result = dev().acquire(clear);
  EXPECT_TRUE(clear_result.has_value()) << (clear_result ? "" : clear_result.error().message);
  ASSERT_TRUE(clear.first_trace().has_value()) << "no clear-write trace frame arrived";
  auto const *clear_levels = std::get_if<std::vector<float>>(&clear.first_trace()->channels[0].data);
  ASSERT_NE(clear_levels, nullptr);
  // the hold runs for 2 s; the mode write restarts it, so its first frame is a clear-write frame
  written({{Id{"trace[1].mode"}, Value{"max_hold"}}});
  CountingSink hold;
  hold.keep_first_and_last();
  hold.deadline(std::chrono::steady_clock::now() + 2s);
  auto const hold_result = dev().acquire(hold);
  EXPECT_TRUE(hold_result.has_value()) << (hold_result ? "" : hold_result.error().message);
  ASSERT_TRUE(hold.first_trace().has_value()) << "no held trace frame arrived";
  ASSERT_TRUE(hold.last_trace().has_value()) << "no last held trace frame arrived";
  auto const *first_levels = std::get_if<std::vector<float>>(&hold.first_trace()->channels[0].data);
  auto const *last_levels = std::get_if<std::vector<float>>(&hold.last_trace()->channels[0].data);
  ASSERT_NE(first_levels, nullptr);
  ASSERT_NE(last_levels, nullptr);
  ASSERT_EQ(first_levels->size(), last_levels->size());
  // the held frame is ≥ the clear-write frame that started the hold at every point
  std::size_t lost = 0;
  for (std::size_t i = 0; i < last_levels->size(); ++i) {
    if ((*last_levels)[i] < (*first_levels)[i]) {
      ++lost;
    }
  }
  EXPECT_EQ(lost, 0u) << "the max hold lost " << lost << " points of its own first frame";
  std::size_t below_clear = 0;
  for (std::size_t i = 0; i < last_levels->size() && i < clear_levels->size(); ++i) {
    if ((*last_levels)[i] < (*clear_levels)[i]) {
      ++below_clear;
    }
  }
  std::printf("[max hold] %zu points held over 2 s, %zu below the earlier clear-write frame (about one point in sixty of the floor)\n",
              last_levels->size(), below_clear);
}

TEST_F(SoapyHardware, ALimeSdrAverageLowersTheFloorSpread) {
  open();
  // The FM antenna is on LNAW (doc/development/hardware_bench.md); the window 88–108 MHz at RBW 10 kHz (§3b)
  auto const schema = dev().schema();
  std::string fm_antenna;
  for (Parameter const &p : schema.parameters) {
    if (p.id == "antenna") {
      for (Choice const &choice : p.choices) {
        if (choice.id == "lnaw" || choice.label == "LNAW") {
          fm_antenna = choice.id;
        }
      }
    }
  }
  if (fm_antenna.empty()) {
    GTEST_SKIP() << "the LimeSDR reports no LNAW antenna";
  }
  written({{Id{"antenna"}, Value{fm_antenna}}, {Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw"}, Value{10e3}}});
  // one clear-write frame as the spread's reference
  CountingSink clear;
  clear.stop_after_trace();
  clear.deadline(std::chrono::steady_clock::now() + 30s);
  auto const clear_result = dev().acquire(clear);
  EXPECT_TRUE(clear_result.has_value()) << (clear_result ? "" : clear_result.error().message);
  ASSERT_TRUE(clear.first_trace().has_value()) << "no clear-write trace frame arrived";
  auto const *clear_levels = std::get_if<std::vector<float>>(&clear.first_trace()->channels[0].data);
  ASSERT_NE(clear_levels, nullptr);
  // the average of 20 frames: the run stops once 26 trace frames arrived, so the last one averages a full window
  written({{Id{"trace[1].mode"}, Value{"average"}}, {Id{"trace[1].average_count"}, Value{std::int64_t{20}}}});
  CountingSink avg;
  avg.stop_after_trace_frames(26);
  avg.deadline(std::chrono::steady_clock::now() + 60s);
  auto const avg_result = dev().acquire(avg);
  EXPECT_TRUE(avg_result.has_value()) << (avg_result ? "" : avg_result.error().message);
  ASSERT_TRUE(avg.last_trace().has_value()) << "no averaged trace frame arrived";
  auto const *avg_levels = std::get_if<std::vector<float>>(&avg.last_trace()->channels[0].data);
  ASSERT_NE(avg_levels, nullptr);
  ASSERT_EQ(clear_levels->size(), avg_levels->size());
  // the floor: the points at or below the clear-write frame's median, for both frames; the spread: the standard
  // deviation of the differences of adjacent floor points (slow antenna features cancel in the differences)
  auto const spread = [](std::vector<float> const &levels, double median) {
    std::vector<double> diffs;
    for (std::size_t i = 0; i + 1 < levels.size(); ++i) {
      if (levels[i] <= median && levels[i + 1] <= median) {
        diffs.push_back(std::abs(static_cast<double>(levels[i + 1]) - static_cast<double>(levels[i])));
      }
    }
    if (diffs.size() < 10) {
      return std::numeric_limits<double>::quiet_NaN();
    }
    double const mean = std::accumulate(diffs.begin(), diffs.end(), 0.0) / static_cast<double>(diffs.size());
    double const var = std::accumulate(diffs.begin(), diffs.end(), 0.0,
                                       [&](double acc, double x) { return acc + (x - mean) * (x - mean); }) /
                       static_cast<double>(diffs.size());
    return std::sqrt(var);
  };
  std::vector<double> sorted(clear_levels->begin(), clear_levels->end());
  std::ranges::sort(sorted);
  double const floor_median = sorted[sorted.size() / 2];
  double const clear_spread = spread(*clear_levels, floor_median);
  double const avg_spread = spread(*avg_levels, floor_median);
  std::printf("[average] floor spread %.2f dB clear-write, %.2f dB averaged over 20 frames (%.1f×)\n", clear_spread, avg_spread,
              clear_spread / avg_spread);
  EXPECT_LE(avg_spread, clear_spread / 2.0) << "the average did not lower the floor spread by 2×";
}

TEST_F(SoapyHardware, ALimeSdrTracesAWindowWiderThanOneCapture) {
  open();
  // The window 70–1000 MHz at RBW 100 kHz (§3b step 8): wider than one capture at the device's highest rate, so the
  // sweep runs 40 LO steps and stitches them into one trace frame. The FM antenna is on LNAW (hardware_bench.md).
  auto const schema = dev().schema();
  std::string fm_antenna;
  for (Parameter const &p : schema.parameters) {
    if (p.id == "antenna") {
      for (Choice const &choice : p.choices) {
        if (choice.id == "lnaw" || choice.label == "LNAW") {
          fm_antenna = choice.id;
        }
      }
    }
  }
  if (fm_antenna.empty()) {
    GTEST_SKIP() << "the LimeSDR reports no LNAW antenna";
  }
  auto const report = written({{Id{"antenna"}, Value{fm_antenna}}, {Id{"sweep.start"}, Value{70e6}}, {Id{"sweep.stop"}, Value{1000e6}},
                               {Id{"rbw"}, Value{100e3}}, {Id{"sweep.points"}, Value{std::int64_t{32768}}}});
  // sweep.points at its maximum is coerced to the bin count: one bin per point, so the checks see the stitched bins.
  for (WriteResult const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  // The bench carries intermittent strong signals — the strongest peak moved 971 → 817 MHz between two single-frame
  // runs — and one frame's noise floor swings by up to ~18 dB around a seam's neighbourhood because of them. Averaging
  // several sweeps' power lets the intermittent interference average out while a consistent stitching artifact (present
  // in every sweep) remains, so the seam check's tolerance can sit well below the artifact it is meant to catch
  // (P5s2-r1). The probe that found the artifact averaged 20 frames the same way.
  std::size_t const n_sweeps = 16;
  std::vector<double> power;
  double grid_start = 0;
  double grid_stop = 0;
  std::uint32_t grid_count = 0;
  double sweep_s = 0;
  for (std::size_t f = 0; f < n_sweeps; ++f) {
    CountingSink sink;
    sink.stop_after_trace();
    sink.deadline(std::chrono::steady_clock::now() + 120s);
    auto const t0 = std::chrono::steady_clock::now();
    auto const result = dev().acquire(sink);
    sweep_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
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
    if (f == 0) {
      grid_start = grid->start;
      grid_stop = grid->stop;
      grid_count = grid->count;
      power.assign(magnitude->size(), 0.0);
    }
    for (std::size_t i = 0; i < magnitude->size(); ++i) {
      power[i] += std::pow(10.0, static_cast<double>((*magnitude)[i]) / 10.0);
    }
  }
  // the axis is exactly the written window, not a clamp to one capture
  EXPECT_DOUBLE_EQ(grid_start, 70e6);
  EXPECT_DOUBLE_EQ(grid_stop, 1000e6);
  // The averaged power back to dBFS: the level every check below runs on.
  std::vector<float> avg(power.size());
  for (std::size_t i = 0; i < power.size(); ++i) {
    avg[i] = static_cast<float>(10.0 * std::log10(power[i] / static_cast<double>(n_sweeps)));
  }
  // The derivation's step count (§3b step 8): the window is wider than one capture at 61.44 MS/s, and the LO sits at
  // least the 6 MHz near-LO strip below each sub-window, so a step is 0.8 · rate / 2 − 6 MHz = 18.576 MHz wide and the
  // window sweeps in ceil(930/18.576) = 51 equal steps.
  double const guard = 150e3 + 8 * 100e3; // the rectangle window (the default), ENBW 1
  double const lo_dist = std::max(guard, 6e6); // the near-LO strip fits the step rate (§3b step 8)
  double const sub_width = 0.8 * 61.44e6 / 2 - lo_dist;
  std::size_t const n_steps = static_cast<std::size_t>(std::ceil(930e6 / sub_width));
  // The FM band holds the maximum or a station above the floor.
  // 6 dB: the wide sweep's median sits above the floor near 100 MHz, and the bench measured the band 7.5 dB over it.
  constexpr double fm_margin_db = 6.0;
  double const bin_hz = (grid_stop - grid_start) / static_cast<double>(grid_count - 1);
  auto const peak = std::max_element(avg.begin(), avg.end());
  std::size_t const index = static_cast<std::size_t>(peak - avg.begin());
  double const peak_hz = grid_start + bin_hz * static_cast<double>(index);
  std::vector<double> sorted(avg.begin(), avg.end());
  std::ranges::sort(sorted);
  double const median_dbfs = sorted[sorted.size() / 2];
  std::size_t const fm_lo = static_cast<std::size_t>((88e6 - grid_start) / bin_hz);
  std::size_t const fm_hi = static_cast<std::size_t>((108e6 - grid_start) / bin_hz);
  double const fm_max = *std::max_element(avg.begin() + static_cast<std::ptrdiff_t>(fm_lo),
                                          avg.begin() + static_cast<std::ptrdiff_t>(fm_hi));
  EXPECT_TRUE((peak_hz >= 88e6 && peak_hz <= 108e6) || fm_max > median_dbfs + fm_margin_db)
      << "the FM band (88–108 MHz) holds neither the maximum nor a station above the floor";
  // The noise floor at each seam is within 8 dB across it. The boundary comparison above is specific to a stitching step
  // — a biased near-LO floor or a leaked spike prints one at a sub-window boundary — while the bench's slow features (the
  // 489–530 MHz antenna null) and its stations straddling a seam move both sides together; averaging the sweeps above
  // keeps the intermittent interference down. 8 dB sits above the few dB the bench's stations move a seam's neighbourhood
  // (5–7 dB measured) and well below the 10–15 dB seam steps the screenshot printed before the fix (P5s2-r1;
  // doc/plugins/soapy.md §3b step 8), so a regression of the artifact would trip it.
  expect_seams_continuous(avg, n_steps, 8.0);
  std::printf("[wide sweep] %zu steps, %zu points, %zu sweeps in %.2f s, axis %g..%g Hz, median %.1f dBFS, peak %.1f dBFS at %g Hz, FM max %.1f dBFS\n",
              n_steps, static_cast<std::size_t>(grid_count), n_sweeps, sweep_s, grid_start, grid_stop, median_dbfs, *peak, peak_hz, fm_max);
}

TEST_F(SoapyHardware, ALimeSdrCloseDuringAReadStreamReturnsWithin200Ms) {
  open(); // the open reads the device's state and writes nothing (§2c)
  RunnerRecorder recorder;
  runner_ = std::make_unique<DeviceRunner>(nullptr, std::move(device_), std::make_unique<QuietHost>(), recorder, clock_);
  runner_->watch();
  // The first acquire sets up the stream (§2c: the open writes nothing), so the test waits for the first frame and
  // closes during the readStream — the case its name names.
  ASSERT_TRUE(recorder.wait_for_frames(1, 30s)) << "no frame from the acquisition";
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
  auto const check_one = [&](Id const &id, Value value) { check_setting(dev(), progress_, id, std::move(value)); };
  // The writable settings of the P5s1 schema; rf.* and trace.fft_size are read-only results (§3b) and are not written.
  check_one("sweep.center", Value{fit(433e6, span_of(schema, "sweep.center"))});
  check_one("sweep.span", Value{2e6});
  check_one("rbw", Value{20e3});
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
  check_one("ref_level", Value{-20.0});
  check_one("display.range", Value{80.0});
  check_one("trace.window", Value{std::string{"hann"}});
}

TEST_P(PlutoHardware, APlutoSdrStreamsTenSecondsOfIqAtTwoMSpsWithNoGap) {
  // the window that derives 2 MS/s (§3b): span + guard = 0.8 · rate / 2
  auto const report = written({{Id{"sweep.span"}, Value{span_for_rate(2e6)}}});
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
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
      // the window that derives the step's rate (§3b)
      auto const report = written({{Id{"sweep.span"}, Value{span_for_rate(rate)}}});
      ASSERT_EQ(report.results.size(), 1u);
      EXPECT_EQ(report.results[0].outcome, Outcome::applied) << "the window write was not applied: " << report.results[0].message;
      auto const back = dev().read(std::vector<Id>{"rf.sample_rate"}, progress_);
      ASSERT_TRUE(back.has_value());
      double const read_back = real(*back, "rf.sample_rate");
      CountingSink sink;
      auto const start = std::chrono::steady_clock::now();
      sink.skip_first(100ms);
      sink.deadline(start + 10s);
      (void)dev().acquire(sink);
      double const elapsed_s = sink.counted_seconds();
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
  // the 99–101 MHz window (§3b): the frame's axis is exactly the window and the LO sits outside it
  written({{Id{"sweep.center"}, Value{100e6}}});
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
  EXPECT_DOUBLE_EQ(grid->start, 99e6);
  EXPECT_DOUBLE_EQ(grid->stop, 101e6);
  auto const back = dev().read(std::vector<Id>{"rf.frequency"}, progress_);
  ASSERT_TRUE(back.has_value());
  double const lo = real(*back, "rf.frequency");
  EXPECT_LT(lo, 99e6) << "the LO is not below the window";
  std::printf("[trace %s] %zu bins, axis %g..%g Hz, LO %g Hz, max %.1f dBFS\n", GetParam().c_str(),
              static_cast<std::size_t>(grid->count), grid->start, grid->stop, lo, *std::max_element(magnitude->begin(), magnitude->end()));
}

TEST_P(PlutoHardware, APlutoSdrTraceFrameWithATwoMegahertzWindow) {
  // RX1A goes to the LibreVNA and carries no antenna (doc/development/hardware_bench.md): the test checks the axis and
  // that no DC spike sits in the window — the bin at the LO is outside it (§3b) — and expects no signal.
  written({{Id{"sweep.start"}, Value{99e6}}, {Id{"sweep.stop"}, Value{101e6}}});
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_GT(magnitude->size(), 0u);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float x) { return std::isfinite(x) && x >= -300.0F; })) << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_EQ(grid->count, magnitude->size());
  // the axis is exactly the 2 MHz window, well inside what the sustained 8 MS/s holds (0.8 · 8 MHz / 2 − guard)
  EXPECT_DOUBLE_EQ(grid->start, 99e6);
  EXPECT_DOUBLE_EQ(grid->stop, 101e6);
  auto const back = dev().read(std::vector<Id>{"rf.frequency", "rf.sample_rate"}, progress_);
  ASSERT_TRUE(back.has_value());
  double const lo = real(*back, "rf.frequency");
  EXPECT_LT(lo, 99e6) << "the LO — where the DC spike sits — is not outside the window";
  EXPECT_GT(real(*back, "rf.sample_rate"), 4e6) << "the derived rate does not hold the window in the usable band";
  std::printf("[2 MHz window %s] %zu bins, axis %g..%g Hz, LO %g Hz at %g MS/s, max %.1f dBFS\n", GetParam().c_str(),
              static_cast<std::size_t>(grid->count), grid->start, grid->stop, lo, real(*back, "rf.sample_rate") / 1e6,
              *std::max_element(magnitude->begin(), magnitude->end()));
}

TEST_P(PlutoHardware, APlutoSdrTracesAWindowWiderThanOneCapture) {
  // The window 400–500 MHz at RBW 100 kHz (§3b step 8): wider than one capture at the step rate (8 MS/s), so the sweep
  // runs 45 LO steps stitched into one trace frame. RX1A goes to the LibreVNA (output off, no antenna), so no signal is
  // expected: the axis and the seams are all the test checks.
  auto const report = written({{Id{"sweep.start"}, Value{400e6}}, {Id{"sweep.stop"}, Value{500e6}}, {Id{"rbw"}, Value{100e3}},
                               {Id{"sweep.points"}, Value{std::int64_t{32768}}}}); // one bin per point (coerced to the bin count)
  for (WriteResult const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 60s);
  auto const start = std::chrono::steady_clock::now();
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  double const sweep_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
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
  // the axis is exactly the written window, not a clamp to one capture
  EXPECT_DOUBLE_EQ(grid->start, 400e6);
  EXPECT_DOUBLE_EQ(grid->stop, 500e6);
  // The derivation's step count (§3b step 8): the window steps at 8 MS/s (the plutosdr cap), so each sub-window holds
  // 0.8 · 8 MHz / 2 − guard = 2.25 MHz and the sweep runs 45 steps.
  double const guard = 150e3 + 8 * 100e3; // the rectangle window (the default), ENBW 1
  double const sub_width = 0.8 * 8e6 / 2 - guard;
  std::size_t const n_steps = static_cast<std::size_t>(std::ceil(100e6 / sub_width));
  // The noise floor at each seam is within 20 dB of its neighbouring bins.
  expect_seams_continuous(*magnitude, n_steps, 20.0);
  std::vector<double> sorted(magnitude->begin(), magnitude->end());
  std::ranges::sort(sorted);
  double const median_dbfs = sorted[sorted.size() / 2];
  double const peak = *std::max_element(magnitude->begin(), magnitude->end());
  std::printf("[wide sweep %s] %zu steps, %zu points, %.2f s, axis %g..%g Hz, median %.1f dBFS, max %.1f dBFS\n", GetParam().c_str(),
              n_steps, static_cast<std::size_t>(grid->count), sweep_s, grid->start, grid->stop, median_dbfs, peak);
}

TEST_P(PlutoHardware, APlutoSdrCloseDuringAReadStreamReturnsWithin200Ms) {
  RunnerRecorder recorder;
  runner_ = std::make_unique<DeviceRunner>(nullptr, std::move(device_), std::make_unique<QuietHost>(), recorder, clock_);
  runner_->watch();
  // The first acquire sets up the stream (§2c: the open writes nothing), so the test waits for the first frame and
  // closes during the readStream — the case its name names.
  ASSERT_TRUE(recorder.wait_for_frames(1, 30s)) << "no frame from the acquisition";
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