// The hardware tests of the LimeSDR-USB and the LibreSDR (plutosdr) on this bench, receive only. They skip unless
// RFBENCH_HARDWARE=1, and a test whose instrument is not found skips with a message naming it. Nothing transmits: the
// plugin never sets up TX. Every test has a time limit and closes its stream on every path, also on failure (the device
// destructor deactivates and closes it). The advanced tests (label hardware_rf) skip unless RFBENCH_RF_SETUP names the
// setup they need: the FM band measurements lime_fm_antenna (an FM antenna on LNAW) and the LibreSDR's seam check
// libresdr_antenna (an antenna on RX1A).

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <ranges>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/test_support/hw_tiers.hpp"

#include "rfbench/plugins/soapy/soapy_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::soapy;
using namespace std::chrono_literals;
using SteadyTime = std::chrono::steady_clock::time_point;
using std::views::iota;

// A Progress that does nothing but allow the open to run.
class NullProgress final : public Progress {
public:
  void report([[maybe_unused]] double fraction, [[maybe_unused]] std::string_view text) override {}
  void busy_until([[maybe_unused]] SteadyTime deadline, [[maybe_unused]] std::string_view reason) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override { return StopReason::none; }
};

class QuietHost final : public Host {
public:
  void log([[maybe_unused]] Level level, [[maybe_unused]] std::string text) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

// Counts the frames of a timed acquisition without keeping them (an iq stream at tens of MS/s is large); stops at a deadline
// or after the first trace frame.
class CountingSink final : public Sink {
public:
  void report([[maybe_unused]] double fraction, [[maybe_unused]] std::string_view text) override {}
  void busy_until([[maybe_unused]] SteadyTime deadline, [[maybe_unused]] std::string_view reason) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override {
    if (std::chrono::steady_clock::now() >= stop_at) {
      return StopReason::idle;
    }
    if (stop_after_first_trace && trace_frame_count >= 1) {
      return StopReason::idle;
    }
    if (trace_frame_limit != 0 && trace_frame_count >= trace_frame_limit) {
      return StopReason::idle;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    auto const now = std::chrono::steady_clock::now();
    if (!first_frame.has_value()) {
      first_frame = now; // the stream is set up by the first acquire: the rate counts from its first frame
    }
    if (now - first_frame.value() < skip) {
      return; // the blocks the driver buffered before the rate write are not part of the measured rate
    }
    if (!counted_from.has_value()) {
      counted_from = now;
    }
    counted_until = now;
    if (frame.stream == "iq") {
      ++iq_frame_count;
      if (frame.gap) {
        ++gap_count;
      }
      if (iq_channels != 0 && frame.channels.size() != iq_channels) {
        ++iq_channel_violation_count;
      }
      // the iq x axis must be consecutive: each block starts where the previous one ended
      if (auto const *grid = std::get_if<Grid>(&frame.x.points); grid != nullptr) {
        if (have_last_stop && std::abs(grid->start - last_stop) > 1e-9) {
          ++discontinuity_count;
        }
        last_stop = grid->stop;
        have_last_stop = true;
      }
      if (auto const *samples = std::get_if<std::vector<std::complex<float>>>(&frame.channels[0].data); samples != nullptr) {
        iq_sample_count += samples->size();
        for (std::complex<float> const &sample : *samples) {
          iq_sum += std::complex<double>(static_cast<double>(sample.real()), static_cast<double>(sample.imag()));
        }
      }
    } else if (frame.stream == "trace") {
      ++trace_frame_count;
      if (hold_first_trace && !kept_first_trace.has_value()) {
        kept_first_trace = frame; // a copy: the frame may still be kept as the last one
      }
      if (hold_last_trace) {
        kept_last_trace = std::move(frame);
      }
    }
  }
  void changed([[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t sequence) override {}
  void schema_changed() override {}

  void deadline(SteadyTime deadline) { stop_at = deadline; }
  void stop_after_trace() { stop_after_first_trace = true; hold_first_trace = true; }
  // Stops once `wanted` trace frames have arrived; with keep_last_trace() the last one is kept.
  void stop_after_trace_frames(std::size_t wanted) {
    trace_frame_limit = wanted;
    hold_last_trace = true;
  }
  // Keeps the first and the last trace frame of the run.
  void keep_first_and_last() {
    hold_first_trace = true;
    hold_last_trace = true;
  }
  // The channel count every iq frame must carry; a frame that differs counts as a violation (0: no check).
  void expect_iq_channels(std::size_t wanted) {
    iq_channels = wanted;
  }
  [[nodiscard]] std::size_t iq_channel_violations() const {
    return iq_channel_violation_count;
  }
  // Skips the first `delay` after the first frame when the rate is measured: the driver's buffers hold older blocks then.
  void skip_first(std::chrono::milliseconds delay) { skip = delay; }
  // The time between the first and the last counted frame, in seconds.
  [[nodiscard]] double counted_seconds() const {
    if (!counted_from.has_value()) {
      return 0;
    }
    return std::chrono::duration<double>(counted_until - counted_from.value()).count();
  }
  [[nodiscard]] std::size_t iq_frames() const { return iq_frame_count; }
  [[nodiscard]] std::size_t trace_frames() const { return trace_frame_count; }
  [[nodiscard]] std::size_t gaps() const { return gap_count; }
  [[nodiscard]] std::size_t iq_samples() const { return iq_sample_count; }
  // The mean of the counted iq samples — the DC component of the stream: the centre bin of the LO.
  [[nodiscard]] std::complex<double> iq_mean() const {
    return iq_sample_count > 0 ? iq_sum / static_cast<double>(iq_sample_count) : std::complex<double>{};
  }
  [[nodiscard]] std::size_t discontinuities() const { return discontinuity_count; }
  [[nodiscard]] std::optional<Frame> const &first_trace() const { return kept_first_trace; }
  [[nodiscard]] std::optional<Frame> const &last_trace() const { return kept_last_trace; }

private:
  std::optional<SteadyTime> first_frame;
  std::optional<SteadyTime> counted_from;
  SteadyTime counted_until;
  std::chrono::milliseconds skip = 0ms;
  SteadyTime stop_at = SteadyTime::max();
  bool stop_after_first_trace = false;
  bool hold_first_trace = false;
  bool have_last_stop = false;
  std::size_t trace_frame_limit = 0;
  bool hold_last_trace = false;
  double last_stop = 0;
  std::size_t iq_frame_count = 0;
  std::size_t trace_frame_count = 0;
  std::size_t gap_count = 0;
  std::size_t iq_channels = 0;             // the channel count every iq frame must carry; 0: no check
  std::size_t iq_channel_violation_count = 0; // iq frames that did not carry it
  std::size_t iq_sample_count = 0;
  std::complex<double> iq_sum;
  std::size_t discontinuity_count = 0;
  std::optional<Frame> kept_first_trace;
  std::optional<Frame> kept_last_trace;
};

class RunnerRecorder final : public RunnerEvents {
public:
  void schema([[maybe_unused]] Schema schema, [[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t sequence) override {}
  void values([[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t sequence) override {}
  void frame([[maybe_unused]] std::shared_ptr<Frame const> received) override {
    {
      std::scoped_lock const lock{mutex};
      ++frames;
    }
    condition.notify_all();
  }
  void busy([[maybe_unused]] std::optional<SteadyTime> deadline, [[maybe_unused]] std::string text) override {}
  void unresponsive([[maybe_unused]] std::optional<SteadyTime> deadline) override {}
  void progress([[maybe_unused]] OperationId operation, [[maybe_unused]] double fraction, [[maybe_unused]] std::string text) override {}
  void closed([[maybe_unused]] std::optional<Error> error) override {}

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
  auto const it = std::ranges::find_if(schema.parameters, [&](Parameter const &param) { return param.id == id; });
  return it == schema.parameters.end() ? nullptr : &*it;
}

// The overall bounds of a parameter's ranges, {0, 0} when it has none.
struct Span {
  double min = 0;
  double max = 0;
};
Span span_of(Schema const &schema, std::string_view id) {
  auto const *param = find_param(schema, id);
  Span span;
  if (param != nullptr && !param->ranges.empty()) {
    span.min = param->ranges.front().min;
    span.max = param->ranges.front().max;
    for (Range const &range : param->ranges) {
      span.min = std::min(span.min, range.min);
      span.max = std::max(span.max, range.max);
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

// The LO guard at the default RBW 10 kHz and the rectangle window: 150 kHz + 8 bins = 230 kHz.
double const lo_guard_hz = 150e3 + (8 * 10e3);

// The span whose derivation gives the wanted sample rate: span + guard = 0.8 · rate / 2.
double span_for_rate(double rate) {
  return (rate * 0.8 / 2) - lo_guard_hz;
}

// The first choice id of a parameter, or an empty string.
std::string first_choice(Schema const &schema, std::string_view id) {
  auto const *param = find_param(schema, id);
  return (param != nullptr && !param->choices.empty()) ? param->choices.front().id : std::string{};
}

// The noise floor at each seam of a stepped frame is within `tolerance_db` of the noise floor across it: a stitching
// artifact — a biased near-LO floor, a leaked DC spike, a filter cutoff at a sub-window edge — is a step at the
// boundary between two sub-windows. The check compares the 25th-percentile level of the band just below the seam (the
// previous sub-window's last bins) with that of the band just above it (the next sub-window's first bins). The boundary
// placement lets a slow frequency feature — an antenna null or a station that straddles the seam — move both sides
// together without reading as a seam jump, and the low percentile tracks the clean noise floor while the bench's
// intermittent stations — which raise some bins above it — are ignored (the bench's 489–530 MHz null and its stations
// read as seam jumps against offset-band medians of a single frame).
void expect_seams_continuous(std::vector<float> const &magnitude, std::size_t n_steps, double tolerance_db) {
  std::size_t const count = magnitude.size();
  auto const percentile = [](std::vector<float> values, double fraction) {
    std::ranges::sort(values);
    if (values.empty()) {
      return std::numeric_limits<double>::quiet_NaN();
    }
    auto const index = static_cast<std::size_t>(fraction * static_cast<double>(values.size() - 1));
    return static_cast<double>(values[index]);
  };
  auto const slice = [&](std::size_t first, std::size_t last) {
    std::vector<float> part;
    for (auto const element : iota(std::min(first, count), std::min(last, count))) {
      part.push_back(magnitude[element]);
    }
    return part;
  };
  std::size_t const band = std::max<std::size_t>(10, count / 300);
  for (auto const step : iota(std::size_t{1}, n_steps)) {
    std::size_t const seam = (step * (count - 1)) / n_steps;
    std::vector<float> const below = slice(seam > band ? seam - band : 0, seam);
    std::vector<float> const above = slice(seam, std::min(count, seam + band + 1));
    double const lo_db = percentile(below, 0.25);
    double const hi_db = percentile(above, 0.25);
    if (std::isnan(lo_db) || std::isnan(hi_db)) {
      continue;
    }
    EXPECT_NEAR(lo_db, hi_db, tolerance_db) << "the noise floor jumps at the seam of step " << step;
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
  ASSERT_TRUE(report.has_value()) << (report.has_value() ? "" : report.error().message);
  if (!report.has_value()) {
    return;
  }
  ASSERT_EQ(report->results.size(), 1U);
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
    EXPECT_NEAR(*back_number, *want, 1e-6 + (1e-9 * std::abs(*want))) << id; // within the device's float precision
  } else if (auto const *want = std::get_if<std::int64_t>(&result.value)) {
    EXPECT_EQ(std::get<std::int64_t>(*got), *want) << id;
  } else if (auto const *want = std::get_if<std::string>(&result.value)) {
    EXPECT_EQ(std::get<std::string>(*got), *want) << id;
  } else if (auto const *want = std::get_if<bool>(&result.value)) {
    EXPECT_EQ(std::get<bool>(*got), *want) << id;
  }
  if (result.outcome == Outcome::coerced) {
    std::println("[coerced] {}", id);
  }
}

// The start state of the settings a receive-control test writes, restored when the test leaves — also on a failed
// assertion (the bench rules: the tests set their own start state and restore it). The ids are written back in the
// order given: the rate and bandwidth writes turn their autos off, the auto writes turn them back on, so the end state
// has the autos as the test found them.
class StartState {
public:
  StartState(Device &device, NullProgress &progress, std::vector<Id> const &ids) : device_(&device), progress_(&progress) {
    // Each id is read on its own: a batched read fails whole on the first unknown id, so a device that does not carry
    // some of the rows (the LibreSDR's rf.dc_offset_mode, rf.iq_tracking) would save nothing and restore nothing.
    for (Id const &id : ids) {
      std::vector<Id> const one{id};
      auto const back = device.read(one, *progress_);
      if (back.has_value()) {
        saved_.insert(saved_.end(), back->begin(), back->end());
      }
    }
  }
  ~StartState() {
    if (device_ != nullptr && !saved_.empty()) {
      (void)device_->write(saved_, *progress_); // NOLINT(bugprone-unused-return-value): the restore is best effort; the test's own assertions already ran
    }
  }
  StartState(StartState const &) = delete;
  StartState &operator=(StartState const &) = delete;
  StartState(StartState &&) = delete;
  StartState &operator=(StartState &&) = delete;

private:
  Device *device_;
  NullProgress *progress_;
  Values saved_;
};

// One trace frame after a change: its x axis is exactly the window the device holds and its levels finite dBFS.
void expect_trace_frame(Device &device, NullProgress &progress) {
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 10s);
  auto const result = device.acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  if (!sink.first_trace().has_value()) {
    ADD_FAILURE() << "no trace frame arrived";
    return;
  }
  Frame const &frame = *sink.first_trace();
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; }))
      << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  auto const back = device.read(std::vector<Id>{"sweep.start", "sweep.stop"}, progress);
  ASSERT_TRUE(back.has_value());
  EXPECT_DOUBLE_EQ(grid->start, real(*back, "sweep.start"));
  EXPECT_DOUBLE_EQ(grid->stop, real(*back, "sweep.stop"));
}

class SoapyHardware : public testing::Test {
protected:
  void SetUp() override {
    if (!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    auto const devices = enumerate_soapy("lime");
    if (devices.empty()) {
      GTEST_SKIP() << "no LimeSDR (SoapySDR driver=lime) on the bus"; // the basic tier skips when the instrument is absent
    }
    auto const serial_it = devices.front().find("serial");
    serial = serial_it != devices.front().end() ? serial_it->second : std::string{};
  }
  // The device destructor deactivates and closes the stream; nothing transmits, so there is no output to switch off.
  void TearDown() override {
    device.reset();
    runner.reset();
  }

  void open() {
    auto sdr = make_soapy_sdr("lime", serial.empty() ? std::nullopt : std::optional<std::string>{serial});
    ASSERT_TRUE(sdr.has_value()) << sdr.error().message;
    // The driver name the production path passes: it selects the maximum safe input level and the rf.mimo offer.
    auto opened = open_soapy(std::move(*sdr), host, progress, clock, "CF32", "lime");
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device = std::move(*opened);
  }
  Device &dev() { return *device; }
  WriteReport written(Values const &changes) {
    auto report = dev().write(changes, progress);
    EXPECT_TRUE(report.has_value()) << (report.has_value() ? "" : report.error().message);
    if (!report.has_value()) {
      return WriteReport{};
    }
    return report.value();
  }

  std::string serial;
  QuietHost host;
  NullProgress progress;
  SteadyClock clock;
  std::unique_ptr<Device> device;
  std::unique_ptr<DeviceRunner> runner;
};

TEST_F(SoapyHardware, ALimeSdrIsDiscovered) {
  SoapyDriver driver;
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  ASSERT_FALSE(found.empty()) << "the LimeSDR was not discovered";
  EXPECT_EQ(found[0].serial, serial);
  EXPECT_TRUE(found[0].address.starts_with("soapy:driver=lime"));
  EXPECT_TRUE(found[0].label.starts_with("LimeSDR")) << "the label names the unit: " << found[0].label;
  EXPECT_FALSE(found[0].in_use);
  std::println("[discovery] {} — {}", found[0].address, found[0].label);
}

TEST_F(SoapyHardware, ALimeSdrOpens) {
  open();
  auto const all = dev().read({}, progress);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  EXPECT_TRUE(std::get<std::string>(*find(*all, "info.hardware")).starts_with("LimeSDR")) << "info.hardware";
  // the LimeSDR does not report its serial through getHardwareInfo; the discovery finds it by enumeration instead
  std::println("[open] info.serial '{}' (discovery serial '{}')", std::get<std::string>(*find(*all, "info.serial")), serial);
  auto const schema = dev().schema();
  std::println("[open] {}", schema.device_label);
  for (Parameter const &param : schema.parameters) {
    if (!param.ranges.empty()) {
      std::println("[open] {} {}..{}", param.id, param.ranges.front().min, param.ranges.back().max);
    }
    if (param.id == "antenna") {
      for (Choice const &choice : param.choices) {
        std::println("[open] antenna {}", choice.id);
      }
    }
  }
}

TEST_F(SoapyHardware, ALimeSdrReadsBackEverySetting) {
  open();
  Schema const schema = dev().schema();
  auto const check_one = [&](Id const &id, Value value) { check_setting(dev(), progress, id, std::move(value)); };
  // The writable settings of the schema: the window, the RBW, the gain, the antenna, the channel, the FFT window and
  // the display values; rf.* and trace.fft_size are read-only results and are not written.
  check_one("sweep.center", Value{fit(433e6, span_of(schema, "sweep.center"))});
  check_one("sweep.span", Value{2e6});
  check_one("rbw", Value{20e3});
  check_one("gain", Value{fit(20.0, span_of(schema, "gain"))});
  for (Parameter const &param : schema.parameters) {
    if (param.id.starts_with("gain.") && !param.ranges.empty()) {
      check_one(param.id, Value{fit((param.ranges.front().min + param.ranges.front().max) / 2, span_of(schema, param.id))});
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

// Basic tier: every writable receive control of the LimeSDR, written and read back, never rejected; the start state is
// restored at the end and on failure, and one trace frame with the right shape arrives after each change.
TEST_F(SoapyHardware, ALimeSdrReadsBackEveryReceiveControl) {
  open();
  Schema const schema = dev().schema();
  StartState const guard{dev(), progress,
                         {Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"rf.sample_rate"}, Id{"rf.bandwidth"},
                          Id{"rf.sample_rate.auto"}, Id{"rf.bandwidth.auto"}, Id{"rf.oversampling"}, Id{"rf.gfir"},
                          Id{"rf.dc_offset_mode"}, Id{"rf.dc_offset.re"}, Id{"rf.dc_offset.im"}, Id{"rf.iq_balance.re"},
                          Id{"rf.iq_balance.im"}, Id{"clock.source"}, Id{"clock.reference_rate"}}};
  auto const check_one = [&](Id const &id, Value value) {
    check_setting(dev(), progress, id, std::move(value));
    expect_trace_frame(dev(), progress);
  };
  // The fixed rate and the span coercion: a window wider than the fixed rate holds reads back coerced.
  check_one("rf.sample_rate.auto", Value{false});
  double const fixed_rate = fit(10e6, span_of(schema, "rf.sample_rate"));
  check_one("rf.sample_rate", Value{fixed_rate});
  double const guard_at_10k = 150e3 + (8 * 10e3);
  double const widest = (0.4 * fixed_rate) - guard_at_10k;
  auto const wide = dev().write({{Id{"sweep.span"}, Value{widest * 2}}}, progress);
  ASSERT_TRUE(wide.has_value()) << wide.error().message;
  ASSERT_EQ(wide->results.size(), 1U);
  EXPECT_EQ(wide->results[0].outcome, Outcome::coerced) << "the too-wide window was not coerced: " << wide->results[0].message;
  auto const span_back = dev().read(std::vector<Id>{"sweep.span"}, progress);
  ASSERT_TRUE(span_back.has_value());
  EXPECT_NEAR(real(*span_back, "sweep.span"), widest, 1.0);
  expect_trace_frame(dev(), progress);
  // The fixed bandwidth: written and read back; the device's rounding reads back as a coercion.
  check_one("rf.bandwidth.auto", Value{false});
  check_one("rf.bandwidth", Value{fit(2e6, span_of(schema, "rf.bandwidth"))});
  // Every allowed oversampling ratio the chip accepts at this rate: the module re-applies the rate with the new ratio.
  // Ratio 32 needs a 640 MHz master clock (rate × 2 × ratio) at 10 MHz — beyond the CGEN range, so the device rejects
  // it (bench 2026-12-14) and keeps the ratio set; the test writes 0 back to leave the device usable.
  for (std::int64_t ratio : {std::int64_t{0}, std::int64_t{1}, std::int64_t{2}, std::int64_t{4}, std::int64_t{8},
                             std::int64_t{16}}) {
    check_one("rf.oversampling", Value{ratio});
  }
  auto const ratio_32 = dev().write({{Id{"rf.oversampling"}, Value{std::int64_t{32}}}}, progress);
  ASSERT_TRUE(ratio_32.has_value()) << ratio_32.error().message;
  ASSERT_EQ(ratio_32->results.size(), 1U);
  std::println("[lime] oversampling 32 at 10 MHz: outcome {} — {}", static_cast<int>(ratio_32->results[0].outcome),
               ratio_32->results[0].message);
  check_one("rf.oversampling", Value{std::int64_t{0}}); // the ratio back to auto, which re-applies the rate and recovers
  // The GFIR on and off: on writes ENABLE_GFIR_LPF with the current bandwidth, off DISABLE_GFIR_LPF.
  check_one("rf.gfir", Value{true});
  check_one("rf.gfir", Value{false});
  // The DC offset mode, the manual DC offset and the IQ balance.
  check_one("rf.dc_offset_mode", Value{true});
  check_one("rf.dc_offset_mode", Value{false});
  check_one("rf.dc_offset.re", Value{0.25});
  check_one("rf.dc_offset.im", Value{-0.25});
  check_one("rf.iq_balance.re", Value{1.0});
  check_one("rf.iq_balance.im", Value{0.0});
  // The clocking: the source and the reference rate; the master rate is read-only and printed.
  std::string const external = first_choice(schema, "clock.source") == "internal" ? "external" : "internal";
  check_one("clock.source", Value{external});
  check_one("clock.reference_rate", Value{40e6});
  auto const master = dev().read(std::vector<Id>{"clock.master_rate"}, progress);
  ASSERT_TRUE(master.has_value());
  std::println("[lime] clock.master_rate {} Hz", real(*master, "clock.master_rate"));
}

// Basic tier: the status sensors are read and printed with their units; read-only, nothing to restore.
TEST_F(SoapyHardware, ALimeSdrStatusSensorsAreRead) {
  open();
  Schema const schema = dev().schema();
  auto const all = dev().read({}, progress);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  for (Parameter const &param : schema.parameters) {
    if (!param.id.starts_with("status.")) {
      continue;
    }
    auto const *value = find(*all, param.id);
    ASSERT_NE(value, nullptr) << param.id << ": the read has no entry";
    if (auto const *number = std::get_if<double>(value)) {
      std::println("[sensor lime] {} {} {}", param.id, *number, param.unit);
    } else if (auto const *flag = std::get_if<bool>(value)) {
      std::println("[sensor lime] {} {}", param.id, *flag ? "true" : "false");
    } else {
      ADD_FAILURE() << param.id << ": the sensor carries no value";
    }
  }
}

TEST_F(SoapyHardware, ALimeSdrStreamsTenSecondsOfIqAtTenMSpsWithNoGap) {
  open();
  // The window that derives 10 MS/s: span + guard = 0.8 · rate / 2
  auto const report = written({{Id{"sweep.span"}, Value{span_for_rate(10e6)}}});
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
  CountingSink sink;
  auto const start = std::chrono::steady_clock::now();
  sink.deadline(start + 10s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  double const elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  double const rate_msps = static_cast<double>(sink.iq_samples()) / elapsed_s / 1e6;
  std::println("[iq 10 MS/s] {} iq frames, {} samples in {:.2f} s, {} gaps, {} x-discontinuities, mean {:.2f} MS/s", sink.iq_frames(),
               sink.iq_samples(), elapsed_s, sink.gaps(), sink.discontinuities(), rate_msps);
  EXPECT_GT(sink.iq_frames(), 0U);
  EXPECT_EQ(sink.gaps(), 0U) << "the iq stream overflowed within 10 s at 10 MS/s";
  EXPECT_EQ(sink.discontinuities(), 0U) << "the iq x axis is not consecutive";
}

TEST_F(SoapyHardware, ALimeSdrFindsTheHighestSustainableSampleRate) {
  open();
  // The rate ladder's steps, as windows that derive the rate; the run stops at the first rate the device does not
  // sustain
  std::array const steps = {10e6, 15e6, 20e6, 25e6, 30e6, 40e6, 50e6, 61.44e6};
  double highest_sustained = 0;
  for (double const rate : steps) {
    auto const report = written({{Id{"sweep.span"}, Value{span_for_rate(rate)}}});
    ASSERT_EQ(report.results.size(), 1U);
    EXPECT_EQ(report.results[0].outcome, Outcome::applied) << "the window write was not applied: " << report.results[0].message;
    auto const back = dev().read(std::vector<Id>{"rf.sample_rate"}, progress);
    ASSERT_TRUE(back.has_value());
    double const read_back = real(*back, "rf.sample_rate"); // the chip's rate, which is not always the requested one
    CountingSink sink;
    auto const start = std::chrono::steady_clock::now();
    sink.skip_first(100ms);
    sink.deadline(start + 10s);
    (void)dev().acquire(sink); // NOLINT(bugprone-unused-return-value): the ladder measures the sink's counted frames; a failed run only ends it
    double const elapsed_s = sink.counted_seconds();
    double const measured_msps = static_cast<double>(sink.iq_samples()) / elapsed_s / 1e6;
    // Sustained: no gap and the host keeps up with what the device reads out
    bool const sustained = sink.gaps() == 0 && measured_msps >= 0.98 * read_back / 1e6;
    std::println("[rate] asked {:.2f} MS/s, device reads {:.2f} MS/s: measured {:.2f} MS/s ({:.1f} MB/s CF32), {} gaps -> {}", rate / 1e6,
                 read_back / 1e6, measured_msps, measured_msps * 8, sink.gaps(), sustained ? "sustained" : "NOT sustained");
    if (!sustained) {
      break;
    }
    highest_sustained = read_back;
  }
  std::println("[rate] highest sustained {:.2f} MS/s = {:.1f} MB/s of CF32", highest_sustained / 1e6, highest_sustained * 8 / 1e6);
  EXPECT_GT(highest_sustained, 0.0);
}

TEST_F(SoapyHardware, ALimeSdrTraceFrameAtOneHundredMHz) {
  open();
  // The 99–101 MHz window: the frame's axis is exactly the window and the LO sits outside it; the test writes the whole
  // window instead of relying on the span the device holds
  written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{2e6}}});
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  EXPECT_EQ(frame.stream, "trace");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBFS");
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_GT(magnitude->size(), 0U);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; })) << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_EQ(grid->count, magnitude->size());
  EXPECT_DOUBLE_EQ(grid->start, 99e6);
  EXPECT_DOUBLE_EQ(grid->stop, 101e6);
  // the LO is outside the window: below the start, at least the guard away
  auto const back = dev().read(std::vector<Id>{"rf.frequency"}, progress);
  ASSERT_TRUE(back.has_value());
  double const lo_hz = real(*back, "rf.frequency");
  EXPECT_LT(lo_hz, 99e6) << "the LO is not below the window";
  std::println("[trace] {} bins, axis {}..{} Hz, LO {} Hz, max {:.1f} dBFS", grid->count, grid->start, grid->stop, lo_hz,
               *std::ranges::max_element(*magnitude));
}

// Basic tier: the zero-span frame's shape: the x axis is time from 0 to the sweep time, the points the written count;
// no assertion on what the RF input sees.
TEST_F(SoapyHardware, ALimeSdrZeroSpanFrameHasATimeAxis) {
  open();
  auto const report = written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{0.0}},
                               {Id{"sweep_time"}, Value{0.5}}, {Id{"sweep.points"}, Value{std::int64_t{101}}}});
  for (WriteResult const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  EXPECT_EQ(frame.stream, "trace");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBFS");
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_EQ(magnitude->size(), 101U);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; })) << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(frame.x.unit, "s");
  EXPECT_EQ(grid->count, 101U);
  EXPECT_DOUBLE_EQ(grid->start, 0.0);
  EXPECT_DOUBLE_EQ(grid->stop, 0.5);
  // The LO sits below the center — the window is zero-width there — so the measured level is above the DC spike
  auto const back = dev().read(std::vector<Id>{"rf.frequency"}, progress);
  ASSERT_TRUE(back.has_value());
  double const lo_hz = real(*back, "rf.frequency");
  EXPECT_LT(lo_hz, 100e6) << "the LO is not below the center";
  std::println("[zero span] {} points, axis 0..{} s, LO {} Hz, max {:.1f} dBFS", static_cast<std::size_t>(grid->count), grid->stop,
               lo_hz, *std::ranges::max_element(*magnitude));
  // the settings go back to what the session found (bench rules: leave them as found)
  written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{2e6}}, {Id{"sweep.points"}, Value{std::int64_t{1001}}},
           {Id{"sweep_time"}, Value{0.1}}});
}

// Advanced tier: the "an FM station" assertion is about what the RF input sees, so the test runs only with the setup
// lime_fm_antenna (an FM antenna on LNAW).
TEST_F(SoapyHardware, ALimeSdrTraceFrameAcrossTheFmBand) {
  if (!test_support::rf_setup("lime_fm_antenna")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=lime_fm_antenna is not set (an FM antenna on LNAW)";
  }
  open();
  // The FM antenna is on LNAW; the window 96–104 MHz at RBW 300 kHz
  auto const schema = dev().schema();
  std::string fm_antenna;
  for (Parameter const &param : schema.parameters) {
    if (param.id == "antenna") {
      for (Choice const &choice : param.choices) {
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
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  // the axis is exactly the written window; the bin at the LO — where the DC spike sits — is outside it
  EXPECT_DOUBLE_EQ(grid->start, 96e6);
  EXPECT_DOUBLE_EQ(grid->stop, 104e6);
  auto const back = dev().read(std::vector<Id>{"rf.frequency"}, progress);
  ASSERT_TRUE(back.has_value());
  double const lo_hz = real(*back, "rf.frequency");
  EXPECT_LT(lo_hz, 96e6) << "the LO is not outside the window";
  // The LO sits at least the guard below the window, so the DC spike's skirt — measured to reach about 100 kHz from the
  // LO on this unit — stays outside the frame.
  EXPECT_GE(96e6 - lo_hz, lo_guard_hz - 1e-6) << "the LO is closer to the window than the guard";
  // the maximum is an FM station on the antenna, well above the noise floor
  auto const peak = std::ranges::max_element(*magnitude);
  auto const index = static_cast<std::size_t>(peak - magnitude->begin());
  double const peak_hz = grid->start + ((grid->stop - grid->start) * static_cast<double>(index) / static_cast<double>(grid->count - 1));
  std::println("[fm] {} bins, axis {}..{} Hz, max {:.1f} dBFS at {} Hz", grid->count, grid->start, grid->stop, *peak, peak_hz);
  EXPECT_GT(*peak, -80.0F) << "no FM station on the antenna (the bench has one on LNAW)";
  // The level axis at the edges, as diagnostics: the bench carries its own signals there (an FM station at the window's
  // lower edge, 2026-12-12), so the edges are printed and not asserted against the median.
  std::vector<double> sorted(magnitude->begin(), magnitude->end());
  std::ranges::sort(sorted);
  double const median_dbfs = sorted[sorted.size() / 2];
  std::size_t const edge = std::max<std::size_t>(1, magnitude->size() / 100);
  double const first_max = *std::ranges::max_element(magnitude->begin(), magnitude->begin() + static_cast<std::ptrdiff_t>(edge));
  double const last_max = *std::ranges::max_element(magnitude->end() - static_cast<std::ptrdiff_t>(edge), magnitude->end());
  std::println("[fm] median {:.1f} dBFS, first {} max {:.1f}, last {} max {:.1f}", median_dbfs, edge, first_max, edge, last_max);
}

// Advanced tier: at an FM station's frequency the zero-span level agrees with the same device's spectrum peak. The 300
// kHz RBW request (240 kHz resolved) holds the station's ±75 kHz deviation, so its envelope is flat and the zero-span
// median reads its power; the median stood 0.7–1.7 dB below the peak (2026-12-13), so 4 dB covers the bin quantization
// and the station's drift. Both runs report their resolved RBW, and a flat-density signal would read
// 10·log10(rbw_spectrum / rbw_zero) dB higher in the spectrum, so that offset is applied.
TEST_F(SoapyHardware, ALimeSdrZeroSpanAtAnFmStationAgreesWithTheSpectrumPeak) {
  if (!test_support::rf_setup("lime_fm_antenna")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=lime_fm_antenna is not set (an FM antenna on LNAW)";
  }
  open();
  // The FM antenna is on LNAW; the window 96–104 MHz at RBW 300 kHz
  auto const schema = dev().schema();
  std::string fm_antenna;
  for (Parameter const &param : schema.parameters) {
    if (param.id == "antenna") {
      for (Choice const &choice : param.choices) {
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
           {Id{"rbw"}, Value{300e3}}});
  CountingSink spectrum_sink;
  spectrum_sink.stop_after_trace();
  spectrum_sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const spectrum_run = dev().acquire(spectrum_sink);
  EXPECT_TRUE(spectrum_run.has_value()) << (spectrum_run.has_value() ? "" : spectrum_run.error().message);
  ASSERT_TRUE(spectrum_sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &spectrum = *spectrum_sink.first_trace();
  auto const *spectrum_levels = std::get_if<std::vector<float>>(&spectrum.channels[0].data);
  auto const *spectrum_grid = std::get_if<Grid>(&spectrum.x.points);
  ASSERT_NE(spectrum_levels, nullptr);
  ASSERT_NE(spectrum_grid, nullptr);
  auto const peak = std::ranges::max_element(*spectrum_levels);
  auto const peak_index = static_cast<std::size_t>(peak - spectrum_levels->begin());
  double const peak_hz = spectrum_grid->start +
                         ((spectrum_grid->stop - spectrum_grid->start) * static_cast<double>(peak_index) /
                          static_cast<double>(spectrum_grid->count - 1));
  double const peak_dbfs = *peak;
  std::println("[fm zero] the spectrum peaks at {:.3f} MHz with {:.1f} dBFS", peak_hz / 1e6, peak_dbfs);
  EXPECT_GT(peak_dbfs, -80.0) << "no FM station on the antenna (the bench has one on LNAW)";

  // The zero span at the station's frequency: the same RBW, a 0.5 s sweep.
  auto const zero_report = written({{Id{"sweep.center"}, Value{peak_hz}}, {Id{"sweep.span"}, Value{0.0}},
                                    {Id{"sweep_time"}, Value{0.5}}});
  for (WriteResult const &result : zero_report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  CountingSink zero_sink;
  zero_sink.stop_after_trace();
  zero_sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const zero_run = dev().acquire(zero_sink);
  EXPECT_TRUE(zero_run.has_value()) << (zero_run.has_value() ? "" : zero_run.error().message);
  ASSERT_TRUE(zero_sink.first_trace().has_value()) << "no zero-span frame arrived";
  Frame const &zero = *zero_sink.first_trace();
  EXPECT_EQ(zero.x.unit, "s");
  auto const *zero_levels = std::get_if<std::vector<float>>(&zero.channels[0].data);
  ASSERT_NE(zero_levels, nullptr);
  ASSERT_GT(zero_levels->size(), 10U);
  std::vector<float> sorted(zero_levels->begin(), zero_levels->end());
  std::ranges::sort(sorted);
  double const median_dbfs = sorted[sorted.size() / 2];
  auto const percentile = [&](double fraction) {
    auto const position = static_cast<std::size_t>(fraction * static_cast<double>(sorted.size() - 1));
    return sorted[position];
  };
  std::println("[fm zero] the zero-span median at the station is {:.1f} dBFS over {} points (p10 {:.1f} p90 {:.1f} max {:.1f})",
               median_dbfs, sorted.size(), percentile(0.10), percentile(0.90), sorted.back());
  double const rbw_spectrum = real(spectrum.provenance, "rbw");
  double const rbw_zero = real(zero.provenance, "rbw");
  double const offset_db = 10.0 * std::log10(rbw_spectrum / rbw_zero);
  std::println("[fm zero] resolved RBW {:.3f} kHz spectrum vs {:.3f} kHz zero span, offset {:.1f} dB", rbw_spectrum / 1e3,
               rbw_zero / 1e3, offset_db);
  EXPECT_LE(std::abs((median_dbfs - peak_dbfs) + offset_db), 4.0)
      << "the zero-span level and the spectrum peak disagree by more than the RBW offset ± 4 dB";

  // the settings go back to what the session found (bench rules: leave them as found)
  written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{2e6}}, {Id{"sweep.points"}, Value{std::int64_t{1001}}},
           {Id{"sweep_time"}, Value{0.1}}});
}

TEST_F(SoapyHardware, ALimeSdrMaxHoldIsAtLeastClearWrite) {
  open();
  // The FM antenna is on LNAW; the window 88–108 MHz at RBW 10 kHz
  auto const schema = dev().schema();
  std::string fm_antenna;
  for (Parameter const &param : schema.parameters) {
    if (param.id == "antenna") {
      for (Choice const &choice : param.choices) {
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
  // One clear-write frame as a baseline: printed, not asserted
  CountingSink clear;
  clear.stop_after_trace();
  clear.deadline(std::chrono::steady_clock::now() + 30s);
  auto const clear_result = dev().acquire(clear);
  EXPECT_TRUE(clear_result.has_value()) << (clear_result.has_value() ? "" : clear_result.error().message);
  ASSERT_TRUE(clear.first_trace().has_value()) << "no clear-write trace frame arrived";
  auto const *clear_levels = std::get_if<std::vector<float>>(&clear.first_trace()->channels[0].data);
  ASSERT_NE(clear_levels, nullptr);
  // the hold runs for 2 s; the mode write restarts it, so its first frame is a clear-write frame
  written({{Id{"trace[1].mode"}, Value{"max_hold"}}});
  CountingSink hold;
  hold.keep_first_and_last();
  hold.deadline(std::chrono::steady_clock::now() + 2s);
  auto const hold_result = dev().acquire(hold);
  EXPECT_TRUE(hold_result.has_value()) << (hold_result.has_value() ? "" : hold_result.error().message);
  ASSERT_TRUE(hold.first_trace().has_value()) << "no held trace frame arrived";
  ASSERT_TRUE(hold.last_trace().has_value()) << "no last held trace frame arrived";
  auto const *first_levels = std::get_if<std::vector<float>>(&hold.first_trace()->channels[0].data);
  auto const *last_levels = std::get_if<std::vector<float>>(&hold.last_trace()->channels[0].data);
  ASSERT_NE(first_levels, nullptr);
  ASSERT_NE(last_levels, nullptr);
  ASSERT_EQ(first_levels->size(), last_levels->size());
  // the held frame is ≥ the clear-write frame that started the hold at every point
  std::size_t lost = 0;
  for (auto const index : iota(std::size_t{0}, last_levels->size())) {
    if ((*last_levels)[index] < (*first_levels)[index]) {
      ++lost;
    }
  }
  EXPECT_EQ(lost, 0U) << "the max hold lost " << lost << " points of its own first frame";
  std::size_t below_clear = 0;
  auto const comparable = std::min(last_levels->size(), clear_levels->size());
  for (auto const index : iota(std::size_t{0}, comparable)) {
    if ((*last_levels)[index] < (*clear_levels)[index]) {
      ++below_clear;
    }
  }
  std::println("[max hold] {} points held over 2 s, {} below the earlier clear-write frame (about one point in sixty of the floor)",
               last_levels->size(), below_clear);
}

TEST_F(SoapyHardware, ALimeSdrAverageLowersTheFloorSpread) {
  open();
  // The FM antenna is on LNAW; the window 88–108 MHz at RBW 10 kHz
  auto const schema = dev().schema();
  std::string fm_antenna;
  for (Parameter const &param : schema.parameters) {
    if (param.id == "antenna") {
      for (Choice const &choice : param.choices) {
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
  EXPECT_TRUE(clear_result.has_value()) << (clear_result.has_value() ? "" : clear_result.error().message);
  ASSERT_TRUE(clear.first_trace().has_value()) << "no clear-write trace frame arrived";
  auto const *clear_levels = std::get_if<std::vector<float>>(&clear.first_trace()->channels[0].data);
  ASSERT_NE(clear_levels, nullptr);
  // the average of 20 frames: the run stops once 26 trace frames arrived, so the last one averages a full window
  written({{Id{"trace[1].mode"}, Value{"average"}}, {Id{"trace[1].average_count"}, Value{std::int64_t{20}}}});
  CountingSink avg;
  avg.stop_after_trace_frames(26);
  avg.deadline(std::chrono::steady_clock::now() + 60s);
  auto const avg_result = dev().acquire(avg);
  EXPECT_TRUE(avg_result.has_value()) << (avg_result.has_value() ? "" : avg_result.error().message);
  ASSERT_TRUE(avg.last_trace().has_value()) << "no averaged trace frame arrived";
  auto const *avg_levels = std::get_if<std::vector<float>>(&avg.last_trace()->channels[0].data);
  ASSERT_NE(avg_levels, nullptr);
  ASSERT_EQ(clear_levels->size(), avg_levels->size());
  // the floor: the points at or below the clear-write frame's median, for both frames; the spread: the standard
  // deviation of the differences of adjacent floor points (slow antenna features cancel in the differences)
  auto const spread = [](std::vector<float> const &levels, double median) {
    std::vector<double> diffs;
    auto const pairs = levels.size() >= 2 ? levels.size() - 1 : 0;
    for (auto const index : iota(std::size_t{0}, pairs)) {
      if (levels[index] <= median && levels[index + 1] <= median) {
        diffs.push_back(std::abs(static_cast<double>(levels[index + 1]) - static_cast<double>(levels[index])));
      }
    }
    if (diffs.size() < 10) {
      return std::numeric_limits<double>::quiet_NaN();
    }
    double total = 0;
    for (double const difference : diffs) {
      total += difference;
    }
    double const mean = total / static_cast<double>(diffs.size());
    double squared_total = 0;
    for (double const difference : diffs) {
      squared_total += (difference - mean) * (difference - mean);
    }
    double const var = squared_total / static_cast<double>(diffs.size());
    return std::sqrt(var);
  };
  std::vector<double> sorted(clear_levels->begin(), clear_levels->end());
  std::ranges::sort(sorted);
  double const floor_median = sorted[sorted.size() / 2];
  double const clear_spread = spread(*clear_levels, floor_median);
  double const avg_spread = spread(*avg_levels, floor_median);
  std::println("[average] floor spread {:.2f} dB clear-write, {:.2f} dB averaged over 20 frames ({:.1f}×)", clear_spread, avg_spread,
               clear_spread / avg_spread);
  EXPECT_LE(avg_spread, clear_spread / 2.0) << "the average did not lower the floor spread by 2×";
}

// Basic tier: the stitched frame's axis is exactly the written window — no assertion on what the RF input sees, so no
// antenna and no setup is needed; the seams and the FM band are the advanced test below.
TEST_F(SoapyHardware, ALimeSdrSteppedFrameAxisIsTheWindow) {
  open();
  // The window 70–1000 MHz at RBW 100 kHz: wider than one capture, so the sweep steps the LO and stitches.
  auto const report = written({{Id{"sweep.start"}, Value{70e6}}, {Id{"sweep.stop"}, Value{1000e6}},
                               {Id{"rbw"}, Value{100e3}}, {Id{"sweep.points"}, Value{std::int64_t{32768}}}});
  for (WriteResult const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 120s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  EXPECT_EQ(frame.stream, "trace");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBFS");
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_GT(magnitude->size(), 0U);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; })) << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_EQ(grid->count, magnitude->size());
  // the axis is exactly the written window, not a clamp to one capture
  EXPECT_DOUBLE_EQ(grid->start, 70e6);
  EXPECT_DOUBLE_EQ(grid->stop, 1000e6);
  std::println("[stepped axis] {} points, axis {}..{} Hz", static_cast<std::size_t>(grid->count), grid->start, grid->stop);
}

// Advanced tier: the seams and the FM band are assertions over the known RF path, so the test runs only with the setup
// lime_fm_antenna.
TEST_F(SoapyHardware, ALimeSdrTracesAWindowWiderThanOneCapture) {
  if (!test_support::rf_setup("lime_fm_antenna")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=lime_fm_antenna is not set (an FM antenna on LNAW)";
  }
  open();
  // The window 70–1000 MHz at RBW 100 kHz: wider than one capture at the device's highest rate, so the sweep runs 40 LO
  // steps and stitches them into one trace frame. The FM antenna is on LNAW.
  auto const schema = dev().schema();
  std::string fm_antenna;
  for (Parameter const &param : schema.parameters) {
    if (param.id == "antenna") {
      for (Choice const &choice : param.choices) {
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
  // in every sweep) remains, so the seam check's tolerance can sit well below the artifact it is meant to catch. The
  // probe that found the artifact averaged 20 frames the same way.
  std::size_t const n_sweeps = 16;
  std::vector<double> power;
  double grid_start = 0;
  double grid_stop = 0;
  std::uint32_t grid_count = 0;
  double sweep_s = 0;
  for (auto const sweep : iota(std::size_t{0}, n_sweeps)) {
    CountingSink sink;
    sink.stop_after_trace();
    sink.deadline(std::chrono::steady_clock::now() + 120s);
    auto const acquire_start = std::chrono::steady_clock::now();
    auto const result = dev().acquire(sink);
    sweep_s += std::chrono::duration<double>(std::chrono::steady_clock::now() - acquire_start).count();
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
    ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
    Frame const &frame = *sink.first_trace();
    EXPECT_EQ(frame.stream, "trace");
    ASSERT_EQ(frame.channels.size(), 1U);
    EXPECT_EQ(frame.channels[0].id, "trace[1]");
    EXPECT_EQ(frame.channels[0].unit, "dBFS");
    auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
    ASSERT_NE(magnitude, nullptr);
    ASSERT_GT(magnitude->size(), 0U);
    EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; })) << "a level is not finite dBFS";
    auto const *grid = std::get_if<Grid>(&frame.x.points);
    ASSERT_NE(grid, nullptr);
    EXPECT_EQ(frame.x.unit, "Hz");
    EXPECT_EQ(grid->count, magnitude->size());
    if (sweep == 0) {
      grid_start = grid->start;
      grid_stop = grid->stop;
      grid_count = grid->count;
      power.assign(magnitude->size(), 0.0);
    }
    for (auto const index : iota(std::size_t{0}, magnitude->size())) {
      power[index] += std::pow(10.0, static_cast<double>((*magnitude)[index]) / 10.0);
    }
  }
  // the axis is exactly the written window, not a clamp to one capture
  EXPECT_DOUBLE_EQ(grid_start, 70e6);
  EXPECT_DOUBLE_EQ(grid_stop, 1000e6);
  // The averaged power back to dBFS: the level every check below runs on.
  std::vector<float> avg(power.size());
  for (auto const index : iota(std::size_t{0}, power.size())) {
    avg[index] = static_cast<float>(10.0 * std::log10(power[index] / static_cast<double>(n_sweeps)));
  }
  // The derivation's step count: the window is wider than one capture at 61.44 MS/s, and the LO sits at least the 6 MHz
  // near-LO strip below each sub-window, so a step is 0.8 · rate / 2 − 6 MHz = 18.576 MHz wide and the window sweeps in
  // ceil(930/18.576) = 51 equal steps.
  double const guard = 150e3 + (8 * 100e3); // the rectangle window (the default), ENBW 1
  double const lo_dist = std::max(guard, 6e6); // the near-LO strip fits the step rate
  double const sub_width = (0.8 * 61.44e6 / 2) - lo_dist;
  auto const n_steps = static_cast<std::size_t>(std::ceil(930e6 / sub_width));
  // The FM band holds the maximum or a station above the floor.
  // 6 dB: the wide sweep's median sits above the floor near 100 MHz, and the bench measured the band 7.5 dB over it.
  constexpr double fm_margin_db = 6.0;
  double const bin_hz = (grid_stop - grid_start) / static_cast<double>(grid_count - 1);
  auto const peak = std::ranges::max_element(avg);
  auto const index = static_cast<std::size_t>(peak - avg.begin());
  double const peak_hz = grid_start + (bin_hz * static_cast<double>(index));
  std::vector<double> sorted(avg.begin(), avg.end());
  std::ranges::sort(sorted);
  double const median_dbfs = sorted[sorted.size() / 2];
  auto const fm_lo = static_cast<std::size_t>((88e6 - grid_start) / bin_hz);
  auto const fm_hi = static_cast<std::size_t>((108e6 - grid_start) / bin_hz);
  double const fm_max = *std::ranges::max_element(avg.begin() + static_cast<std::ptrdiff_t>(fm_lo),
                                                  avg.begin() + static_cast<std::ptrdiff_t>(fm_hi));
  EXPECT_TRUE((peak_hz >= 88e6 && peak_hz <= 108e6) || fm_max > median_dbfs + fm_margin_db)
      << "the FM band (88–108 MHz) holds neither the maximum nor a station above the floor";
  // The noise floor at each seam is within 8 dB across it. The boundary comparison above is specific to a stitching
  // step — a biased near-LO floor or a leaked spike prints one at a sub-window boundary — while the bench's slow
  // features (the 489–530 MHz antenna null) and its stations straddling a seam move both sides together; averaging the
  // sweeps above keeps the intermittent interference down. 8 dB sits above the few dB the bench's stations move a
  // seam's neighbourhood (5–7 dB measured) and well below the 10–15 dB seam steps a stitching artifact prints, so a
  // regression of the artifact would trip it.
  expect_seams_continuous(avg, n_steps, 8.0);
  std::println("[wide sweep] {} steps, {} points, {} sweeps in {:.2f} s, axis {}..{} Hz, median {:.1f} dBFS, peak {:.1f} dBFS at {} Hz, FM max {:.1f} dBFS",
               n_steps, static_cast<std::size_t>(grid_count), n_sweeps, sweep_s, grid_start, grid_stop, median_dbfs, *peak, peak_hz, fm_max);
}

// Advanced tier: the DC component of the iq stream — the mean of the samples of LO-centred blocks, the centre bin of
// the LO — measured with rf.dc_offset_mode on and off over ~1 s each. The measure and the tolerance are what the bench
// answered with; the test reports why none holds when the mode does not move the spike.
TEST_F(SoapyHardware, ALimeSdrDcOffsetModeChangesTheCentreBin) {
  if (!test_support::rf_setup("lime_fm_antenna")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=lime_fm_antenna is not set (an FM antenna on LNAW)";
  }
  open();
  // The FM antenna is on LNAW
  auto const schema = dev().schema();
  std::string fm_antenna;
  for (Parameter const &param : schema.parameters) {
    if (param.id == "antenna") {
      for (Choice const &choice : param.choices) {
        if (choice.id == "lnaw" || choice.label == "LNAW") {
          fm_antenna = choice.id;
        }
      }
    }
  }
  if (fm_antenna.empty()) {
    GTEST_SKIP() << "the LimeSDR reports no LNAW antenna";
  }
  StartState const guard{dev(), progress, {Id{"antenna"}, Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"},
                                           Id{"rf.dc_offset_mode"}}};
  written({{Id{"antenna"}, Value{fm_antenna}}, {Id{"sweep.center"}, Value{100e6}},
           {Id{"sweep.span"}, Value{span_for_rate(2e6)}}, {Id{"rbw"}, Value{10e3}}});
  // One ~1 s run of the iq stream at the written mode; the mean of its samples is the DC component.
  auto const measure = [&](bool mode) {
    check_setting(dev(), progress, "rf.dc_offset_mode", Value{mode});
    CountingSink sink;
    sink.deadline(std::chrono::steady_clock::now() + 1s);
    auto const result = dev().acquire(sink);
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
    EXPECT_GT(sink.iq_samples(), 0U) << "no iq samples arrived";
    return sink.iq_mean();
  };
  std::complex<double> const on_mean = measure(true);
  std::complex<double> const off_mean = measure(false);
  std::println("[dc lime] the centre bin with the mode on {:.6f}{:+.6f}j (|{:.6f}|), off {:.6f}{:+.6f}j (|{:.6f}|)",
               on_mean.real(), on_mean.imag(), std::abs(on_mean), off_mean.real(), off_mean.imag(), std::abs(off_mean));
  // The measure is finite and the runs delivered. The bench (2026-12-14) measured the mode-off centre bin 58× the
  // mode-on one — the automatic correction suppresses the spike — so the test asserts the mode-off bin is at least 5×
  // the mode-on one, a tolerance well below the measured effect.
  EXPECT_TRUE(std::isfinite(on_mean.real()) && std::isfinite(on_mean.imag()));
  EXPECT_TRUE(std::isfinite(off_mean.real()) && std::isfinite(off_mean.imag()));
  EXPECT_GT(std::abs(off_mean), 5.0 * std::abs(on_mean))
      << "the DC offset mode does not move the centre bin: on |" << std::abs(on_mean) << "|, off |" << std::abs(off_mean) << "|";
}

// Basic tier: both RX channels at once — rf.mimo on, every iq frame carries both channels, the stream delivers at the
// configured rate, and the two channels' noise floors agree within a few dB. The inputs are terminated (no external
// signal): both channels see the same bench environment, so their floors are comparable. Not yet verified on the
// device.
TEST_F(SoapyHardware, ALimeSdrMimoDeliversBothChannels) {
  open();
  auto const schema = dev().schema();
  ASSERT_NE(find_param(schema, "rf.mimo"), nullptr) << "rf.mimo is not offered on the LimeSDR";
  StartState const guard{dev(), progress, {Id{"antenna"}, Id{"gain"}, Id{"sweep.center"}, Id{"sweep.span"}}};
  // The same gain and antenna port on both channels, so the two noise floors are comparable
  std::string const antenna = first_choice(schema, "antenna");
  Values changes{{Id{"rf.mimo"}, Value{true}},
                 {Id{"gain"}, Value{fit(20.0, span_of(schema, "gain"))}},
                 {Id{"sweep.center"}, Value{100e6}},
                 {Id{"sweep.span"}, Value{span_for_rate(10e6)}}};
  if (!antenna.empty()) {
    changes.emplace_back(Id{"antenna"}, Value{antenna});
  }
  auto const report = written(changes);
  ASSERT_EQ(report.results.size(), changes.size());
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_TRUE(report.schema_changed) << "the toggle changed the schema and did not say so";
  auto const back = dev().read(std::vector<Id>{"rf.sample_rate", "trace.fft_size"}, progress);
  ASSERT_TRUE(back.has_value());
  double const rate = real(*back, "rf.sample_rate");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(*back, "trace.fft_size"));
  CountingSink sink;
  sink.keep_first_and_last();
  sink.expect_iq_channels(2); // every iq frame carries both channels
  sink.skip_first(500ms);     // the blocks the driver buffered before the rate write are not counted
  sink.deadline(std::chrono::steady_clock::now() + 5s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  ASSERT_GT(sink.iq_frames(), 0U) << "no iq frame arrived";
  EXPECT_EQ(sink.iq_channel_violations(), 0U) << "an iq frame did not carry both channels";
  double const elapsed_s = sink.counted_seconds();
  double const measured_msps = static_cast<double>(sink.iq_frames()) * static_cast<double>(fft_size) / elapsed_s / 1e6;
  std::println("[mimo] {} iq frames in {:.2f} s: {:.2f} MS/s per channel (device {:.2f} MS/s), {} gaps", sink.iq_frames(),
               elapsed_s, measured_msps, rate / 1e6, sink.gaps());
  EXPECT_GE(measured_msps, 0.9 * rate / 1e6) << "the stream did not deliver at the configured rate";
  auto const &trace = *sink.first_trace();
  ASSERT_EQ(trace.channels.size(), 2U);
  EXPECT_EQ(trace.channels[0].id, "trace[1]");
  EXPECT_EQ(trace.channels[1].id, "trace[2]");
  auto const *first = std::get_if<std::vector<float>>(&trace.channels[0].data);
  auto const *second = std::get_if<std::vector<float>>(&trace.channels[1].data);
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  ASSERT_FALSE(first->empty());
  ASSERT_FALSE(second->empty());
  // The terminated inputs: the two channels see the same environment, so their median floors agree within a few dB
  std::vector<float> sorted(first->begin(), first->end());
  std::ranges::sort(sorted);
  double const floor_first = sorted[sorted.size() / 2];
  std::vector<float> sorted2(second->begin(), second->end());
  std::ranges::sort(sorted2);
  double const floor_second = sorted2[sorted2.size() / 2];
  std::println("[mimo] trace noise floors {:.1f} / {:.1f} dBFS", floor_first, floor_second);
  EXPECT_LT(std::abs(floor_first - floor_second), 6.0) << "the two channels' noise floors differ by more than a few dB";
}

TEST_F(SoapyHardware, ALimeSdrCloseDuringAReadStreamReturnsWithin200Ms) {
  open(); // the open reads the device's state and writes nothing
  RunnerRecorder recorder;
  runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  runner->watch();
  // The first acquire sets up the stream (the open writes nothing), so the test waits for the first frame and closes
  // during the readStream — the case its name names.
  ASSERT_TRUE(recorder.wait_for_frames(1, 30s)) << "no frame from the acquisition";
  auto const start = std::chrono::steady_clock::now();
  runner->close();
  auto const elapsed = std::chrono::steady_clock::now() - start;
  std::println("[close] returned after {} ms", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
  EXPECT_LT(elapsed, 200ms);
  runner.reset();
  device.reset();
}

// ---- the LibreSDR (plutosdr) on this bench, receive only ---- Parameterized by transport: "usb" and "ip". A variant
// skips when its transport is not found, and also when the open of its address fails — the module caches enumeration
// results process-wide, so a listed device may be gone.

class PlutoHardware : public testing::TestWithParam<std::string> {
protected:
  void SetUp() override {
    if (!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    std::string const prefix = GetParam() + ":";
    // The first plutosdr enumeration in the process scans USB and the network and costs about 1.6 s; the module caches
    // its results, so the later rounds of this run return them at once.
    auto const scan_start = std::chrono::steady_clock::now();
    auto const devices = enumerate_soapy("plutosdr");
    auto const scan_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - scan_start).count();
    std::println("[discovery] plutosdr enumeration ({} variant) took {} ms", GetParam(), static_cast<long long>(scan_ms));
    for (auto const &info : devices) {
      auto const uri_it = info.find("uri");
      if (uri_it != info.end() && uri_it->second.starts_with(prefix)) {
        uri = uri_it->second;
        break;
      }
    }
    if (uri.empty()) {
      GTEST_SKIP() << "no LibreSDR on the " << GetParam() << " transport (SoapySDR driver=plutosdr)";
    }
    // The product open, through the driver's address and wire format; a failure here is the clean skip — the module's
    // cache can list a device that is gone. The driver is a fixture member: the device holds the driver's clock for the
    // sensor poll, so it must outlive the device.
    driver = std::make_unique<SoapyDriver>();
    auto opened = driver->open("soapy:driver=plutosdr,uri=" + uri, host, progress);
    if (!opened.has_value()) {
      GTEST_SKIP() << "cannot open the LibreSDR at " << uri << ": " << opened.error().message;
    }
    device = std::move(*opened);
  }
  // The device destructor deactivates and closes the stream; nothing transmits, so there is no output to switch off.
  void TearDown() override {
    device.reset();
    runner.reset();
    driver.reset(); // the device holds the driver's clock; it goes last
  }

  // Opens the device on one wire format for the rate test, which measures CF32 and CS16 itself. It returns false and
  // fills open_error on failure so the caller asserts in the test body — an ASSERT here would only leave device null.
  [[nodiscard]] bool open_on_format(std::string const &format) {
    auto sdr = make_soapy_sdr("plutosdr", std::nullopt, std::optional<std::string>{uri});
    if (!sdr.has_value()) {
      open_error = sdr.error().message;
      return false;
    }
    auto opened = open_soapy(std::move(*sdr), host, progress, clock, format);
    if (!opened.has_value()) {
      open_error = opened.error().message;
      return false;
    }
    device = std::move(*opened);
    return true;
  }

  Device &dev() { return *device; }
  WriteReport written(Values const &changes) {
    auto report = dev().write(changes, progress);
    EXPECT_TRUE(report.has_value()) << (report.has_value() ? "" : report.error().message);
    if (!report.has_value()) {
      return WriteReport{};
    }
    return report.value();
  }

  std::string uri;
  std::string open_error;
  QuietHost host;
  NullProgress progress;
  SteadyClock clock;
  std::unique_ptr<SoapyDriver> driver;
  std::unique_ptr<Device> device;
  std::unique_ptr<DeviceRunner> runner;
};

INSTANTIATE_TEST_SUITE_P(Pluto, PlutoHardware, testing::Values("usb", "ip"));

TEST_P(PlutoHardware, APlutoSdrIsDiscovered) {
  SoapyDriver driver;
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  std::string const want = "soapy:driver=plutosdr,uri=" + uri;
  auto const it = std::ranges::find_if(found, [&](Found const &candidate) { return candidate.address == want; });
  ASSERT_NE(it, found.end()) << "the LibreSDR was not discovered on the " << GetParam() << " transport";
  EXPECT_TRUE(it->label.starts_with("PlutoSDR")) << "the label names the unit and shows the transport: " << it->label;
  EXPECT_TRUE(it->serial.empty()) << "the enumeration carries no serial";
  EXPECT_FALSE(it->in_use);
  std::println("[discovery] {} — {}", it->address, it->label);
}

TEST_P(PlutoHardware, APlutoSdrOpens) {
  auto const all = dev().read({}, progress);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  EXPECT_EQ(std::get<std::string>(*find(*all, "info.hardware")), "ADALM-PLUTO") << "info.hardware";
  EXPECT_TRUE(std::get<std::string>(*find(*all, "info.serial")).empty()) << "the module reports no serial key";
  auto const schema = dev().schema();
  std::println("[open] {} at {}", schema.device_label, uri);
  for (Parameter const &param : schema.parameters) {
    if (!param.ranges.empty()) {
      std::println("[open] {} {}..{}", param.id, param.ranges.front().min, param.ranges.back().max);
    }
    if (param.id == "antenna") {
      for (Choice const &choice : param.choices) {
        std::println("[open] antenna {}", choice.id);
      }
    }
  }
}

TEST_P(PlutoHardware, APlutoSdrReadsBackEverySetting) {
  Schema const schema = dev().schema();
  auto const check_one = [&](Id const &id, Value value) { check_setting(dev(), progress, id, std::move(value)); };
  // The writable settings of the schema; rf.* and trace.fft_size are read-only results and are not written.
  check_one("sweep.center", Value{fit(433e6, span_of(schema, "sweep.center"))});
  check_one("sweep.span", Value{2e6});
  check_one("rbw", Value{20e3});
  check_one("gain", Value{fit(20.0, span_of(schema, "gain"))});
  for (Parameter const &param : schema.parameters) {
    if (param.id.starts_with("gain.") && !param.ranges.empty()) {
      check_one(param.id, Value{fit((param.ranges.front().min + param.ranges.front().max) / 2, span_of(schema, param.id))});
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

// Basic tier: every writable receive control the schema carries on this transport, written and read back, never
// rejected; the start state is restored at the end and on failure, and one trace frame arrives after each change.
TEST_P(PlutoHardware, APlutoSdrReadsBackEveryReceiveControl) {
  Schema const schema = dev().schema();
  StartState const guard{dev(), progress, {Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"rf.sample_rate"},
                                           Id{"rf.bandwidth"}, Id{"rf.sample_rate.auto"}, Id{"rf.bandwidth.auto"},
                                           Id{"agc.mode"}, Id{"rf.dc_offset_mode"}, Id{"rf.iq_tracking"},
                                           Id{"rf.freq_correction"}}};
  auto const check_one = [&](Id const &id, Value value) {
    check_setting(dev(), progress, id, std::move(value));
    expect_trace_frame(dev(), progress);
  };
  // Both transports: the fixed rate and the span coercion; the rate stays within the sustained 8 MS/s.
  check_one("rf.sample_rate.auto", Value{false});
  double const fixed_rate = fit(4e6, span_of(schema, "rf.sample_rate"));
  check_one("rf.sample_rate", Value{fixed_rate});
  double const guard_at_10k = 150e3 + (8 * 10e3);
  double const widest = (0.4 * fixed_rate) - guard_at_10k;
  auto const wide = dev().write({{Id{"sweep.span"}, Value{widest * 2}}}, progress);
  ASSERT_TRUE(wide.has_value()) << wide.error().message;
  ASSERT_EQ(wide->results.size(), 1U);
  EXPECT_EQ(wide->results[0].outcome, Outcome::coerced) << "the too-wide window was not coerced: " << wide->results[0].message;
  auto const span_back = dev().read(std::vector<Id>{"sweep.span"}, progress);
  ASSERT_TRUE(span_back.has_value());
  EXPECT_NEAR(real(*span_back, "sweep.span"), widest, 1.0);
  expect_trace_frame(dev(), progress);
  // The fixed bandwidth: the device's own rounding reads back as a coercion.
  check_one("rf.bandwidth.auto", Value{false});
  check_one("rf.bandwidth", Value{fit(2e6, span_of(schema, "rf.bandwidth"))});
  // The AGC mode: over usb the module's two choices, over ip: the libiio gain_control_mode's four.
  check_one("agc.mode", Value{std::string{"manual"}});
  check_one("agc.mode", Value{std::string{"slow_attack"}});
  if (GetParam() == "ip") {
    check_one("agc.mode", Value{std::string{"fast_attack"}});
    check_one("agc.mode", Value{std::string{"hybrid"}});
    // The libiio rows over ip: rf.dc_offset_mode and rf.iq_tracking need attributes the LibreSDR's firmware does not
    // carry (bench 2026-12-14), so the schema does not offer them; rf.freq_correction is offered, but the device
    // refuses the write outside a narrow window around its read value.
    std::array<Id, 2> const absent_rows = {Id{"rf.dc_offset_mode"}, Id{"rf.iq_tracking"}};
    for (Id const &id : absent_rows) {
      if (find_param(schema, id) == nullptr) {
        std::println("[ip] {} is absent: the firmware does not carry its libiio attribute", id);
      }
    }
    auto const correction = dev().write({{Id{"rf.freq_correction"}, Value{5.0}}}, progress);
    ASSERT_TRUE(correction.has_value()) << correction.error().message;
    ASSERT_EQ(correction->results.size(), 1U);
    std::println("[ip] rf.freq_correction 5.0: outcome {} — {}", static_cast<int>(correction->results[0].outcome),
                 correction->results[0].message);
  } else {
    std::println("[{}] the transport does not carry the libiio rows: rf.dc_offset_mode, rf.iq_tracking, "
                 "rf.freq_correction, rf.rssi and the fast_attack/hybrid AGC choices",
                 GetParam());
  }
  // The libiio context info the module's getHardwareInfo carries: read and printed.
  auto const info = dev().read(std::vector<Id>{"info.hw_serial", "info.fw_version"}, progress);
  ASSERT_TRUE(info.has_value());
  auto const *serial_value = find(*info, "info.hw_serial");
  auto const *fw_value = find(*info, "info.fw_version");
  ASSERT_NE(serial_value, nullptr);
  ASSERT_NE(fw_value, nullptr);
  std::println("[{}] info.hw_serial '{}' info.fw_version '{}'", GetParam(), std::get<std::string>(*serial_value),
               std::get<std::string>(*fw_value));
}

// Basic tier: every status.* sensor the schema carries is read and printed with its units; the same list over both
// transports — the sensors travel through the module, not libiio. Read-only, nothing to restore.
TEST_P(PlutoHardware, APlutoSdrStatusSensorsAreRead) {
  Schema const schema = dev().schema();
  auto const all = dev().read({}, progress);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  for (Parameter const &param : schema.parameters) {
    if (!param.id.starts_with("status.")) {
      continue;
    }
    auto const *value = find(*all, param.id);
    ASSERT_NE(value, nullptr) << param.id << ": the read has no entry";
    if (auto const *number = std::get_if<double>(value)) {
      std::println("[sensor {}] {} {} {}", GetParam(), param.id, *number, param.unit);
    } else if (auto const *flag = std::get_if<bool>(value)) {
      std::println("[sensor {}] {} {}", GetParam(), param.id, *flag ? "true" : "false");
    } else {
      // The module's sensor list is fixed; a sensor the device does not carry reads back empty and carries no value
      // (the LibreSDR's adm1177 pair, bench 2026-12-14).
      std::println("[sensor {}] {} no value (the device does not carry it)", GetParam(), param.id);
    }
  }
  // The chip temperature is the one sensor every bench device carries; one that reads no value for it is broken.
  auto const *temperature = find(*all, "status.temperature");
  ASSERT_NE(temperature, nullptr);
  EXPECT_TRUE(std::holds_alternative<double>(*temperature)) << "status.temperature carries no value";
}

TEST_P(PlutoHardware, APlutoSdrStreamsTenSecondsOfIqAtTwoMSpsWithNoGap) {
  // The window that derives 2 MS/s: span + guard = 0.8 · rate / 2
  auto const report = written({{Id{"sweep.span"}, Value{span_for_rate(2e6)}}});
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
  CountingSink sink;
  auto const start = std::chrono::steady_clock::now();
  sink.deadline(start + 10s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  double const elapsed_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  double const rate_msps = static_cast<double>(sink.iq_samples()) / elapsed_s / 1e6;
  std::println("[iq 2 MS/s {}] {} iq frames, {} samples in {:.2f} s, {} gaps, {} x-discontinuities, mean {:.2f} MS/s", GetParam(),
               sink.iq_frames(), sink.iq_samples(), elapsed_s, sink.gaps(), sink.discontinuities(), rate_msps);
  EXPECT_GT(sink.iq_frames(), 0U);
  EXPECT_EQ(sink.gaps(), 0U) << "the iq stream reported a gap within 10 s at 2 MS/s";
  EXPECT_EQ(sink.discontinuities(), 0U) << "the iq x axis is not consecutive";
}

TEST_P(PlutoHardware, APlutoSdrFindsTheHighestSustainableSampleRate) {
  device.reset(); // the rate test opens each wire format itself; the busy guard counts sessions
  std::array const steps = {1e6, 2e6, 2.5e6, 3e6, 4e6, 5e6, 6e6, 8e6, 10e6, 12e6, 15e6, 20e6, 25e6, 30e6};
  for (char const *format : {"CF32", "CS16"}) {
    ASSERT_TRUE(open_on_format(format)) << open_error;
    double highest_sustained = 0;
    for (double const rate : steps) {
      // The window that derives the step's rate
      auto const report = written({{Id{"sweep.span"}, Value{span_for_rate(rate)}}});
      ASSERT_EQ(report.results.size(), 1U);
      EXPECT_EQ(report.results[0].outcome, Outcome::applied) << "the window write was not applied: " << report.results[0].message;
      auto const back = dev().read(std::vector<Id>{"rf.sample_rate"}, progress);
      ASSERT_TRUE(back.has_value());
      double const read_back = real(*back, "rf.sample_rate");
      CountingSink sink;
      auto const start = std::chrono::steady_clock::now();
      sink.skip_first(100ms);
      sink.deadline(start + 10s);
      (void)dev().acquire(sink); // NOLINT(bugprone-unused-return-value): the ladder measures the sink's counted frames; a failed run only ends it
      double const elapsed_s = sink.counted_seconds();
      double const measured_msps = static_cast<double>(sink.iq_samples()) / elapsed_s / 1e6;
      // Sustained: no gap and the host keeps up with what the device reads out; this module never reports a gap
      bool const sustained = sink.gaps() == 0 && measured_msps >= 0.98 * read_back / 1e6;
      std::println("[rate {} {}] asked {:.2f} MS/s, device reads {:.2f} MS/s: measured {:.2f} MS/s ({:.1f} MB/s), {} gaps -> {}", GetParam(),
                   format, rate / 1e6, read_back / 1e6, measured_msps, measured_msps * 8, sink.gaps(), sustained ? "sustained" : "NOT sustained");
      if (!sustained) {
        break;
      }
      highest_sustained = read_back;
    }
    std::println("[rate {} {}] highest sustained {:.2f} MS/s = {:.1f} MB/s", GetParam(), format, highest_sustained / 1e6,
                 highest_sustained * 8 / 1e6);
    EXPECT_GT(highest_sustained, 0.0);
    device.reset(); // close before the next format
  }
}

TEST_P(PlutoHardware, APlutoSdrTraceFrameAtOneHundredMHz) {
  // The 99–101 MHz window: the frame's axis is exactly the window and the LO sits outside it; the test writes the whole
  // window instead of relying on the span the device holds
  written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{2e6}}});
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  EXPECT_EQ(frame.stream, "trace");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBFS");
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_GT(magnitude->size(), 0U);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; })) << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_EQ(grid->count, magnitude->size());
  EXPECT_DOUBLE_EQ(grid->start, 99e6);
  EXPECT_DOUBLE_EQ(grid->stop, 101e6);
  auto const back = dev().read(std::vector<Id>{"rf.frequency"}, progress);
  ASSERT_TRUE(back.has_value());
  double const lo_hz = real(*back, "rf.frequency");
  EXPECT_LT(lo_hz, 99e6) << "the LO is not below the window";
  std::println("[trace {}] {} bins, axis {}..{} Hz, LO {} Hz, max {:.1f} dBFS", GetParam(),
               static_cast<std::size_t>(grid->count), grid->start, grid->stop, lo_hz, *std::ranges::max_element(*magnitude));
}

// Basic tier: the zero-span frame's shape: the x axis is time from 0 to the sweep time, the points the written count;
// no assertion on what the RF input sees.
TEST_P(PlutoHardware, APlutoSdrZeroSpanFrameHasATimeAxis) {
  auto const report = written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{0.0}},
                               {Id{"sweep_time"}, Value{0.5}}, {Id{"sweep.points"}, Value{std::int64_t{101}}}});
  for (WriteResult const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  EXPECT_EQ(frame.stream, "trace");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBFS");
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_EQ(magnitude->size(), 101U);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; })) << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(frame.x.unit, "s");
  EXPECT_EQ(grid->count, 101U);
  EXPECT_DOUBLE_EQ(grid->start, 0.0);
  EXPECT_DOUBLE_EQ(grid->stop, 0.5);
  // The LO sits below the center — the window is zero-width there — so the measured level is above the DC spike
  auto const back = dev().read(std::vector<Id>{"rf.frequency"}, progress);
  ASSERT_TRUE(back.has_value());
  double const lo_hz = real(*back, "rf.frequency");
  EXPECT_LT(lo_hz, 100e6) << "the LO is not below the center";
  std::println("[zero span {}] {} points, axis 0..{} s, LO {} Hz, max {:.1f} dBFS", GetParam(),
               static_cast<std::size_t>(grid->count), grid->stop, lo_hz, *std::ranges::max_element(*magnitude));
  // the settings go back to what the session found (bench rules: leave them as found)
  written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{2e6}}, {Id{"sweep.points"}, Value{std::int64_t{1001}}},
           {Id{"sweep_time"}, Value{0.1}}});
}

TEST_P(PlutoHardware, APlutoSdrTraceFrameWithATwoMegahertzWindow) {
  // The test checks the axis and that no DC spike sits in the window — the bin at the LO is outside it; what the
  // antenna on RX1A picks up is not asserted.
  written({{Id{"sweep.start"}, Value{99e6}}, {Id{"sweep.stop"}, Value{101e6}}});
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_GT(magnitude->size(), 0U);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; })) << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_EQ(grid->count, magnitude->size());
  // the axis is exactly the 2 MHz window, well inside what the sustained 8 MS/s holds (0.8 · 8 MHz / 2 − guard)
  EXPECT_DOUBLE_EQ(grid->start, 99e6);
  EXPECT_DOUBLE_EQ(grid->stop, 101e6);
  auto const back = dev().read(std::vector<Id>{"rf.frequency", "rf.sample_rate"}, progress);
  ASSERT_TRUE(back.has_value());
  double const lo_hz = real(*back, "rf.frequency");
  EXPECT_LT(lo_hz, 99e6) << "the LO — where the DC spike sits — is not outside the window";
  EXPECT_GT(real(*back, "rf.sample_rate"), 4e6) << "the derived rate does not hold the window in the usable band";
  std::println("[2 MHz window {}] {} bins, axis {}..{} Hz, LO {} Hz at {} MS/s, max {:.1f} dBFS", GetParam(),
               static_cast<std::size_t>(grid->count), grid->start, grid->stop, lo_hz, real(*back, "rf.sample_rate") / 1e6,
               *std::ranges::max_element(*magnitude));
}

// Basic tier: the stitched frame's axis is exactly the written window — no assertion on what the RF input sees; the
// seams are the advanced test below.
TEST_P(PlutoHardware, APlutoSdrSteppedFrameAxisIsTheWindow) {
  // The window 400–500 MHz at RBW 100 kHz: wider than one capture at the step rate (8 MS/s), so the sweep runs 45 LO
  // steps stitched into one trace frame.
  auto const report = written({{Id{"sweep.start"}, Value{400e6}}, {Id{"sweep.stop"}, Value{500e6}}, {Id{"rbw"}, Value{100e3}},
                               {Id{"sweep.points"}, Value{std::int64_t{32768}}}}); // one bin per point (coerced to the bin count)
  for (WriteResult const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 60s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  EXPECT_EQ(frame.stream, "trace");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBFS");
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_GT(magnitude->size(), 0U);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; })) << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_EQ(grid->count, magnitude->size());
  // the axis is exactly the written window, not a clamp to one capture
  EXPECT_DOUBLE_EQ(grid->start, 400e6);
  EXPECT_DOUBLE_EQ(grid->stop, 500e6);
  std::println("[stepped axis {}] {} points, axis {}..{} Hz", GetParam(), static_cast<std::size_t>(grid->count), grid->start, grid->stop);
}

// Advanced tier: the seam check is an assertion over the known RF path (an antenna on RX1A), so the test runs only with
// the setup libresdr_antenna.
TEST_P(PlutoHardware, APlutoSdrTracesAWindowWiderThanOneCapture) {
  if (!test_support::rf_setup("libresdr_antenna")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=libresdr_antenna is not set (an antenna on RX1A)";
  }
  // The window 400–500 MHz at RBW 100 kHz: wider than one capture at the step rate (8 MS/s), so the sweep runs 45 LO
  // steps stitched into one trace frame. What the antenna on RX1A picks up is not asserted: the axis and the seams are
  // all the test checks.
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
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  double const sweep_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  ASSERT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &frame = *sink.first_trace();
  EXPECT_EQ(frame.stream, "trace");
  ASSERT_EQ(frame.channels.size(), 1U);
  EXPECT_EQ(frame.channels[0].id, "trace[1]");
  EXPECT_EQ(frame.channels[0].unit, "dBFS");
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_GT(magnitude->size(), 0U);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; })) << "a level is not finite dBFS";
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(frame.x.unit, "Hz");
  EXPECT_EQ(grid->count, magnitude->size());
  // the axis is exactly the written window, not a clamp to one capture
  EXPECT_DOUBLE_EQ(grid->start, 400e6);
  EXPECT_DOUBLE_EQ(grid->stop, 500e6);
  // The derivation's step count: the window steps at 8 MS/s (the plutosdr cap), so each sub-window holds 0.8 · 8 MHz /
  // 2 − guard = 2.25 MHz and the sweep runs 45 steps.
  double const guard = 150e3 + (8 * 100e3); // the rectangle window (the default), ENBW 1
  double const sub_width = (0.8 * 8e6 / 2) - guard;
  auto const n_steps = static_cast<std::size_t>(std::ceil(100e6 / sub_width));
  // The noise floor at each seam is within 20 dB of its neighbouring bins.
  expect_seams_continuous(*magnitude, n_steps, 20.0);
  std::vector<double> sorted(magnitude->begin(), magnitude->end());
  std::ranges::sort(sorted);
  double const median_dbfs = sorted[sorted.size() / 2];
  double const peak = *std::ranges::max_element(*magnitude);
  std::println("[wide sweep {}] {} steps, {} points, {:.2f} s, axis {}..{} Hz, median {:.1f} dBFS, max {:.1f} dBFS", GetParam(),
               n_steps, static_cast<std::size_t>(grid->count), sweep_s, grid->start, grid->stop, median_dbfs, peak);
}

// Advanced tier: the zero-span frame at an FM station's frequency on RX1A. The bench's antenna on RX1A carries
// intermittent signals — across seven runs on 2026-12-13 the spectrum's peak stood 12-25 dB above the zero-span's
// median and the same frequency read 30-40 dB apart across window widths — so the level agreement the lime FM test
// asserts cannot be checked here; the file's RX1A precedent (the wide-sweep test asserts no level) stands. The test
// checks the frame's shape at the station's frequency, prints the level comparison as diagnostics, and skips when the
// band shows no clear station.
TEST_P(PlutoHardware, APlutoSdrZeroSpanAtAnFmStationCarriesATimeAxis) {
  if (!test_support::rf_setup("libresdr_antenna")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=libresdr_antenna is not set (an antenna on RX1A)";
  }
  // The FM band at RBW 10 kHz: where the antenna on RX1A shows a station, the zero span follows it.
  written({{Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw"}, Value{10e3}}});
  CountingSink spectrum_sink;
  spectrum_sink.stop_after_trace();
  spectrum_sink.deadline(std::chrono::steady_clock::now() + 60s);
  auto const spectrum_run = dev().acquire(spectrum_sink);
  EXPECT_TRUE(spectrum_run.has_value()) << (spectrum_run.has_value() ? "" : spectrum_run.error().message);
  ASSERT_TRUE(spectrum_sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &spectrum = *spectrum_sink.first_trace();
  auto const *spectrum_levels = std::get_if<std::vector<float>>(&spectrum.channels[0].data);
  auto const *spectrum_grid = std::get_if<Grid>(&spectrum.x.points);
  ASSERT_NE(spectrum_levels, nullptr);
  ASSERT_NE(spectrum_grid, nullptr);
  auto const peak = std::ranges::max_element(*spectrum_levels);
  auto const peak_index = static_cast<std::size_t>(peak - spectrum_levels->begin());
  double const peak_hz = spectrum_grid->start +
                         ((spectrum_grid->stop - spectrum_grid->start) * static_cast<double>(peak_index) /
                          static_cast<double>(spectrum_grid->count - 1));
  double const peak_dbfs = *peak;
  std::println("[fm zero {}] the spectrum peaks at {:.3f} MHz with {:.1f} dBFS", GetParam(), peak_hz / 1e6, peak_dbfs);
  if (peak_dbfs < -70.0) {
    GTEST_SKIP() << "no clear station on the antenna on RX1A (the bench's antenna is not an FM antenna)";
  }

  // The zero span at the station's frequency: the same RBW, a 0.5 s sweep; the frame's shape is the check.
  auto const zero_report = written({{Id{"sweep.center"}, Value{peak_hz}}, {Id{"sweep.span"}, Value{0.0}},
                                    {Id{"sweep_time"}, Value{0.5}}});
  for (WriteResult const &result : zero_report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  CountingSink zero_sink;
  zero_sink.stop_after_trace();
  zero_sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const zero_run = dev().acquire(zero_sink);
  EXPECT_TRUE(zero_run.has_value()) << (zero_run.has_value() ? "" : zero_run.error().message);
  ASSERT_TRUE(zero_sink.first_trace().has_value()) << "no zero-span frame arrived";
  Frame const &zero = *zero_sink.first_trace();
  EXPECT_EQ(zero.x.unit, "s");
  auto const *grid = std::get_if<Grid>(&zero.x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 0.0);
  EXPECT_DOUBLE_EQ(grid->stop, 0.5);
  auto const *zero_levels = std::get_if<std::vector<float>>(&zero.channels[0].data);
  ASSERT_NE(zero_levels, nullptr);
  ASSERT_GT(zero_levels->size(), 10U);
  EXPECT_TRUE(std::ranges::all_of(*zero_levels, [](float level) { return std::isfinite(level); })) << "a level is not finite";
  std::vector<float> sorted(zero_levels->begin(), zero_levels->end());
  std::ranges::sort(sorted);
  double const offset_db = 10.0 * std::log10(real(spectrum.provenance, "rbw") / real(zero.provenance, "rbw"));
  std::println("[fm zero {}] the zero-span median at the station is {:.1f} dBFS (max {:.1f}) over {} points, the spectrum "
               "peak minus the RBW offset {:.1f} dB is {:.1f} dBFS — the agreement is not asserted on RX1A",
               GetParam(), sorted[sorted.size() / 2], sorted.back(), sorted.size(), offset_db, peak_dbfs - offset_db);

  // the settings go back to what the session found (bench rules: leave them as found)
  written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{2e6}}, {Id{"sweep.points"}, Value{std::int64_t{1001}}},
           {Id{"sweep_time"}, Value{0.1}}});
}

// Advanced tier: the RSSI of the chip against the FFT level of the same signal — over ip: only, rf.rssi needs the
// libiio context. With a clear station on RX1A the test compares rf.rssi with the frame's level at the station and at
// the noise floor and prints the relation; the tolerance is what the bench answered with, and the test reports why none
// holds when no relation does.
TEST_P(PlutoHardware, APlutoSdrRssiAgainstTheFftLevel) {
  if (!test_support::rf_setup("libresdr_antenna")) {
    GTEST_SKIP() << "RFBENCH_RF_SETUP=libresdr_antenna is not set (an antenna on RX1A)";
  }
  if (GetParam() != "ip") {
    GTEST_SKIP() << "rf.rssi needs the libiio context: the usb transport does not carry it";
  }
  StartState const guard{dev(), progress, {Id{"sweep.start"}, Id{"sweep.stop"}, Id{"rbw"}}};
  // The FM band at RBW 10 kHz: where the antenna on RX1A shows a clear station, the RSSI is compared with it.
  written({{Id{"sweep.start"}, Value{88e6}}, {Id{"sweep.stop"}, Value{108e6}}, {Id{"rbw"}, Value{10e3}}});
  CountingSink spectrum_sink;
  spectrum_sink.stop_after_trace();
  spectrum_sink.deadline(std::chrono::steady_clock::now() + 60s);
  auto const spectrum_run = dev().acquire(spectrum_sink);
  EXPECT_TRUE(spectrum_run.has_value()) << (spectrum_run.has_value() ? "" : spectrum_run.error().message);
  ASSERT_TRUE(spectrum_sink.first_trace().has_value()) << "no trace frame arrived";
  Frame const &spectrum = *spectrum_sink.first_trace();
  auto const *levels = std::get_if<std::vector<float>>(&spectrum.channels[0].data);
  auto const *grid = std::get_if<Grid>(&spectrum.x.points);
  ASSERT_NE(levels, nullptr);
  ASSERT_NE(grid, nullptr);
  // the peak and median arithmetic below indexes the levels and divides by the grid's interval count, so an empty frame
  // or a one-point grid would read out of bounds or divide by zero rather than fail cleanly.
  ASSERT_FALSE(levels->empty()) << "the trace frame carries no bins";
  ASSERT_GT(grid->count, 1U) << "the grid has no interval to place the peak on";
  auto const peak = std::ranges::max_element(*levels);
  auto const peak_index = static_cast<std::size_t>(peak - levels->begin());
  double const peak_hz = grid->start +
                         ((grid->stop - grid->start) * static_cast<double>(peak_index) / static_cast<double>(grid->count - 1));
  double const peak_dbfs = *peak;
  std::vector<double> sorted(levels->begin(), levels->end());
  std::ranges::sort(sorted);
  double const floor_dbfs = sorted[sorted.size() / 2];
  std::println("[rssi {}] the spectrum peaks at {:.3f} MHz with {:.1f} dBFS, the floor median {:.1f} dBFS", GetParam(),
               peak_hz / 1e6, peak_dbfs, floor_dbfs);
  if (peak_dbfs < -70.0) {
    GTEST_SKIP() << "no clear station on the antenna on RX1A (the bench's antenna is not an FM antenna)";
  }
  // The RSSI of the same signal: read and compared with the frame's level at the station and at the floor.
  auto const rssi_read = dev().read(std::vector<Id>{"rf.rssi"}, progress);
  ASSERT_TRUE(rssi_read.has_value());
  auto const *rssi_value = find(*rssi_read, "rf.rssi");
  ASSERT_NE(rssi_value, nullptr) << "the schema carries no rf.rssi";
  ASSERT_TRUE(std::holds_alternative<double>(*rssi_value));
  double const rssi_db = std::get<double>(*rssi_value);
  EXPECT_TRUE(std::isfinite(rssi_db)) << "rf.rssi is not finite";
  std::println("[rssi {}] rf.rssi {:.1f} (the device's own unit, unverified): {:.1f} from the station's level, {:.1f} "
               "from the floor",
               GetParam(), rssi_db, rssi_db - peak_dbfs, rssi_db - floor_dbfs);
}

TEST_P(PlutoHardware, APlutoSdrCloseDuringAReadStreamReturnsWithin200Ms) {
  RunnerRecorder recorder;
  runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<QuietHost>(), recorder, clock);
  runner->watch();
  // The first acquire sets up the stream (the open writes nothing), so the test waits for the first frame and closes
  // during the readStream — the case its name names.
  ASSERT_TRUE(recorder.wait_for_frames(1, 30s)) << "no frame from the acquisition";
  auto const start = std::chrono::steady_clock::now();
  runner->close();
  auto const elapsed = std::chrono::steady_clock::now() - start;
  std::println("[close {}] returned after {} ms", GetParam(),
               static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()));
  EXPECT_LT(elapsed, 200ms);
  runner.reset();
  device.reset();
}

TEST_P(PlutoHardware, APlutoSdrSecondOpenIsBusy) {
  // SetUp holds this transport's device open; a second plutosdr open must be refused while it is.
  SoapyDriver driver;
  std::string const other_uri = GetParam() == "usb" ? std::string("ip:libre.local") : std::string("usb:3.45.5");
  auto const result = driver.open("soapy:driver=plutosdr,uri=" + other_uri, host, progress);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::busy) << "the second plutosdr open was not busy: " << result.error().message;
  std::println("[busy {}] {} refused while {} is open: {}", GetParam(), other_uri, uri, result.error().message);
}

} // namespace