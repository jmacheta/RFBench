// The hardware tests of the LimeSDR-USB and the LibreSDR (plutosdr) on this bench. They skip unless RFBENCH_HARDWARE=1,
// and a test whose instrument is not found skips with a message naming it. The LimeSDR's TX ports have nothing cabled:
// its transmit tests (suite LimeTransmit) check read-backs, states and what the receiver does with the chip's own signal. Every test has a time limit
// and closes its stream on every path, also on failure (the device destructor). No test depends on a signal from the air: the LimeSDR's inputs are
// terminated and its tone tests use the chip's own test signal. The LibreSDR's advanced tests (label hardware_rf) transmit from TX1A into RX1A and
// run only when RFBENCH_RF_SETUP names libresdr_loopback_<dB>db, dB at least 20.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <cstdio>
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

#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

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
    if(std::chrono::steady_clock::now() >= stop_at) {
      return StopReason::idle;
    }
    if(stop_after_first_trace && trace_frame_count >= 1) {
      return StopReason::idle;
    }
    if(trace_frame_limit != 0 && trace_frame_count >= trace_frame_limit) {
      return limit_reason;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    auto const now = std::chrono::steady_clock::now();
    if(!first_frame.has_value()) {
      first_frame = now; // the stream is set up by the first acquire: the rate counts from its first frame
    }
    if(now - first_frame.value() < skip) {
      return; // the blocks the driver buffered before the rate write are not part of the measured rate
    }
    if(!counted_from.has_value()) {
      counted_from = now;
    }
    counted_until = now;
    if(frame.stream == "iq") {
      ++iq_frame_count;
      if(frame.gap) {
        ++gap_count;
      }
      if(iq_channels != 0 && frame.channels.size() != iq_channels) {
        ++iq_channel_violation_count;
      }
      // the iq x axis must be consecutive: each block starts where the previous one ended
      if(auto const *grid = std::get_if<Grid>(&frame.x.points); grid != nullptr) {
        if(have_last_stop && std::abs(grid->start - last_stop) > 1e-9) {
          ++discontinuity_count;
        }
        last_stop = grid->stop;
        have_last_stop = true;
      }
      if(auto const *samples = std::get_if<std::vector<std::complex<float>>>(&frame.channels[0].data); samples != nullptr) {
        iq_sample_count += samples->size();
        for(std::complex<float> const &sample : *samples) {
          iq_sum += std::complex<double>(static_cast<double>(sample.real()), static_cast<double>(sample.imag()));
        }
      }
    } else if(frame.stream == "trace") {
      ++trace_frame_count;
      if(hold_first_trace && !kept_first_trace.has_value()) {
        kept_first_trace = frame; // a copy: the frame may still be kept as the last one
      }
      if(hold_last_trace) {
        kept_last_trace = std::move(frame);
      }
    }
  }
  void changed([[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t sequence) override {}
  void schema_changed() override {}

  void deadline(SteadyTime deadline) { stop_at = deadline; }
  void stop_after_trace() {
    stop_after_first_trace = true;
    hold_first_trace = true;
  }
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
  // The frame limit ends the run with a pause, as a write does: the hardware stream keeps running.
  void leave_running() { limit_reason = StopReason::pause; }
  // The channel count every iq frame must carry; a frame that differs counts as a violation (0: no check).
  void expect_iq_channels(std::size_t wanted) { iq_channels = wanted; }
  [[nodiscard]] std::size_t iq_channel_violations() const { return iq_channel_violation_count; }
  // Skips the first `delay` after the first frame when the rate is measured: the driver's buffers hold older blocks then.
  void skip_first(std::chrono::milliseconds delay) { skip = delay; }
  // The time between the first and the last counted frame, in seconds.
  [[nodiscard]] double counted_seconds() const {
    if(!counted_from.has_value()) {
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
  StopReason limit_reason = StopReason::idle;
  bool hold_last_trace = false;
  double last_stop = 0;
  std::size_t iq_frame_count = 0;
  std::size_t trace_frame_count = 0;
  std::size_t gap_count = 0;
  std::size_t iq_channels = 0;                // the channel count every iq frame must carry; 0: no check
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
  for(auto const &[value_id, value] : values) {
    if(value_id == id) {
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
  if(param != nullptr && !param->ranges.empty()) {
    span.min = param->ranges.front().min;
    span.max = param->ranges.front().max;
    for(Range const &range : param->ranges) {
      span.min = std::min(span.min, range.min);
      span.max = std::max(span.max, range.max);
    }
  }
  return span;
}

// A value inside the parameter's range, near the wanted one.
double fit(double wanted, Span const &span) {
  if(span.min >= span.max) {
    return wanted;
  }
  return std::clamp(wanted, span.min, span.max);
}

// The LO guard at the default RBW 10 kHz and the rectangle window: 150 kHz + 8 bins = 230 kHz.
double const lo_guard_hz = 150e3 + (8 * 10e3);

// The span whose derivation gives the wanted sample rate: span + guard = 0.8 · rate / 2.
double span_for_rate(double rate) { return (rate * 0.8 / 2) - lo_guard_hz; }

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
    if(values.empty()) {
      return std::numeric_limits<double>::quiet_NaN();
    }
    auto const index = static_cast<std::size_t>(fraction * static_cast<double>(values.size() - 1));
    return static_cast<double>(values[index]);
  };
  auto const slice = [&](std::size_t first, std::size_t last) {
    std::vector<float> part;
    for(auto const element : iota(std::min(first, count), std::min(last, count))) {
      part.push_back(magnitude[element]);
    }
    return part;
  };
  std::size_t const band = std::max<std::size_t>(10, count / 300);
  double largest_db = 0;
  for(auto const step : iota(std::size_t{1}, n_steps)) {
    std::size_t const seam = (step * (count - 1)) / n_steps;
    std::vector<float> const below = slice(seam > band ? seam - band : 0, seam);
    std::vector<float> const above = slice(seam, std::min(count, seam + band + 1));
    double const lo_db = percentile(below, 0.25);
    double const hi_db = percentile(above, 0.25);
    if(std::isnan(lo_db) || std::isnan(hi_db)) {
      continue;
    }
    largest_db = std::max(largest_db, std::abs(lo_db - hi_db));
    EXPECT_NEAR(lo_db, hi_db, tolerance_db) << "the noise floor jumps at the seam of step " << step;
  }
  std::println("[seams] the largest floor step is {:.2f} dB", largest_db);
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
  if(!report.has_value()) {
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
  if(auto const *want = std::get_if<double>(&result.value)) {
    auto const *back_number = std::get_if<double>(got);
    ASSERT_TRUE(back_number != nullptr) << id;
    EXPECT_NEAR(*back_number, *want, 1e-6 + (1e-9 * std::abs(*want))) << id; // within the device's float precision
  } else if(auto const *want = std::get_if<std::int64_t>(&result.value)) {
    EXPECT_EQ(std::get<std::int64_t>(*got), *want) << id;
  } else if(auto const *want = std::get_if<std::string>(&result.value)) {
    EXPECT_EQ(std::get<std::string>(*got), *want) << id;
  } else if(auto const *want = std::get_if<bool>(&result.value)) {
    EXPECT_EQ(std::get<bool>(*got), *want) << id;
  }
  if(result.outcome == Outcome::coerced) {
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
    for(Id const &id : ids) {
      std::vector<Id> const one{id};
      auto const back = device.read(one, *progress_);
      if(back.has_value()) {
        saved_.insert(saved_.end(), back->begin(), back->end());
      }
    }
  }
  ~StartState() {
    if(device_ != nullptr && !saved_.empty()) {
      // NOLINTNEXTLINE(bugprone-unused-return-value): the restore is best effort; the test's own assertions already ran
      (void)device_->write(saved_, *progress_);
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
  if(!sink.first_trace().has_value()) {
    ADD_FAILURE() << "no trace frame arrived";
    return;
  }
  Frame const &frame = *sink.first_trace();
  auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; })) << "a level is not finite dBFS";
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
    if(!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    auto const devices = enumerate_soapy("lime");
    if(devices.empty()) {
      GTEST_SKIP() << "no LimeSDR (SoapySDR driver=lime) on the bus"; // the basic tier skips when the instrument is absent
    }
    auto const serial_it = devices.front().find("serial");
    serial = serial_it != devices.front().end() ? serial_it->second : std::string{};
  }
  // The device destructor deactivates and closes the stream; and switches the output off.
  void TearDown() override {
    device.reset();
    runner.reset();
  }

  void open() {
    auto sdr = make_soapy_sdr("lime", serial.empty() ? std::nullopt : std::optional<std::string>{serial});
    ASSERT_TRUE(sdr.has_value()) << sdr.error().message;
    chip = sdr->get();
    // The driver name the production path passes: it selects the maximum safe input level and the offer of both receivers.
    auto opened = open_soapy(std::move(*sdr), host, progress, clock, "CF32", "lime");
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device = std::move(*opened);
  }
  Device &dev() { return *device; }
  WriteReport written(Values const &changes) {
    auto report = dev().write(changes, progress);
    EXPECT_TRUE(report.has_value()) << (report.has_value() ? "" : report.error().message);
    if(!report.has_value()) {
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
  Soapy *chip = nullptr; // the open device's Soapy, owned by it: for the chip settings the plugin does not offer
};

// The LMS7002M's RX test signal in place of one channel's ADC samples, while this lives: a tone an eighth of the sample
// rate above the LO, near full scale. It tests the path from the chip's digital part to the frame without an RF signal.
class TestTone {
public:
  explicit TestTone(Soapy &sdr, std::size_t channel = 0, char const *divider = "8") : sdr_(&sdr), channel_(channel) { set(divider); }
  ~TestTone() { set("-1"); }
  TestTone(TestTone const &) = delete;
  TestTone &operator=(TestTone const &) = delete;
  TestTone(TestTone &&) = delete;
  TestTone &operator=(TestTone &&) = delete;

private:
  void set(char const *divider) {
    auto const written = sdr_->write_setting(soapysdr_rx, channel_, "TSG_NCO", divider);
    EXPECT_TRUE(written.has_value()) << (written.has_value() ? "" : written.error().message);
  }
  Soapy *sdr_;
  std::size_t channel_;
};

// The strongest point of one channel of a trace frame: its level and, on a Hz axis, its frequency.
struct Peak {
  double level = 0;
  double hz = 0;
};
Peak peak_of(Frame const &frame, std::size_t channel = 0) {
  auto const *levels = std::get_if<std::vector<float>>(&frame.channels.at(channel).data);
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  if(levels == nullptr || grid == nullptr || levels->size() < 2) {
    ADD_FAILURE() << "not a trace frame";
    return {};
  }
  auto const top = std::ranges::max_element(*levels);
  auto const index = static_cast<double>(top - levels->begin());
  return {.level = *top, .hz = grid->start + ((grid->stop - grid->start) * index / static_cast<double>(grid->count - 1))};
}

// One acquire up to its first trace frame.
std::optional<Frame> one_trace(Device &device) {
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = device.acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  EXPECT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  return sink.first_trace();
}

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
  for(Parameter const &param : schema.parameters) {
    if(!param.ranges.empty()) {
      std::println("[open] {} {}..{}", param.id, param.ranges.front().min, param.ranges.back().max);
    }
    if(param.id == "antenna") {
      for(Choice const &choice : param.choices) {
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
  for(Parameter const &param : schema.parameters) {
    if(param.id.starts_with("gain.") && !param.ranges.empty()) {
      check_one(param.id, Value{fit((param.ranges.front().min + param.ranges.front().max) / 2, span_of(schema, param.id))});
    }
  }
  std::string const antenna = first_choice(schema, "antenna");
  if(!antenna.empty()) {
    check_one("antenna", Value{antenna});
  }
  check_one("receiver", Value{std::string{"rx1"}});
  check_one("ref_level", Value{-20.0});
  check_one("display.range", Value{80.0});
  check_one("trace.window", Value{std::string{"hann"}});
}

// Basic tier: every writable receive control of the LimeSDR, written and read back, never rejected; the start state is
// restored at the end and on failure, and one trace frame with the right shape arrives after each change.
TEST_F(SoapyHardware, ALimeSdrReadsBackEveryReceiveControl) {
  open();
  Schema const schema = dev().schema();
  StartState const guard{dev(),
                         progress,
                         {Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"rf.sample_rate"}, Id{"rf.bandwidth"}, Id{"rf.sample_rate.auto"},
                          Id{"rf.bandwidth.auto"}, Id{"rf.oversampling"}, Id{"rf.gfir"}, Id{"rf.dc_offset_mode"}, Id{"rf.dc_offset.re"},
                          Id{"rf.dc_offset.im"}, Id{"rf.iq_balance.re"}, Id{"rf.iq_balance.im"}, Id{"clock.source"}, Id{"clock.reference_rate"}}};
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
  for(std::int64_t ratio : {std::int64_t{0}, std::int64_t{1}, std::int64_t{2}, std::int64_t{4}, std::int64_t{8}, std::int64_t{16}}) {
    check_one("rf.oversampling", Value{ratio});
  }
  // The chip cannot run 32 at 10 MHz: the write is rejected, the previous ratio stays and the rate still writes.
  auto const ratio_32 = written({{Id{"rf.oversampling"}, Value{std::int64_t{32}}}});
  ASSERT_EQ(ratio_32.results.size(), 1U);
  EXPECT_EQ(ratio_32.results[0].outcome, Outcome::rejected) << ratio_32.results[0].message;
  auto const ratio_now = dev().read(std::vector<Id>{"rf.oversampling"}, progress);
  ASSERT_TRUE(ratio_now.has_value());
  EXPECT_EQ(std::get<std::int64_t>(*find(*ratio_now, "rf.oversampling")), 16);
  check_setting(dev(), progress, "rf.sample_rate", Value{8e6});
  check_one("rf.oversampling", Value{std::int64_t{0}});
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
  for(Parameter const &param : schema.parameters) {
    if(!param.id.starts_with("status.")) {
      continue;
    }
    auto const *value = find(*all, param.id);
    ASSERT_NE(value, nullptr) << param.id << ": the read has no entry";
    if(auto const *number = std::get_if<double>(value)) {
      std::println("[sensor lime] {} {} {}", param.id, *number, param.unit);
    } else if(auto const *flag = std::get_if<bool>(value)) {
      std::println("[sensor lime] {} {}", param.id, *flag ? "true" : "false");
    } else {
      ADD_FAILURE() << param.id << ": the sensor carries no value";
    }
  }
}

// LimeSuite does not tune the receive LO to exactly 1200 MHz, where it starts, and reports no error.
TEST_F(SoapyHardware, ALimeSdrLocksItsLoAtTwelveHundredMHz) {
  open();
  auto const locked_at = [&]() -> std::pair<bool, double> {
    auto const back = dev().read(std::vector<Id>{"status.lo_locked", "rf.frequency"}, progress);
    if(!back.has_value()) {
      return {false, 0};
    }
    auto const *locked = std::get_if<bool>(find(*back, "status.lo_locked"));
    return {locked != nullptr && *locked, real(*back, "rf.frequency")};
  };
  EXPECT_TRUE(locked_at().first) << "after the open";
  auto const edges = dev().read(std::vector<Id>{"sweep.start", "sweep.stop"}, progress);
  ASSERT_TRUE(edges.has_value());
  double const start = real(*edges, "sweep.start");
  double const stop = real(*edges, "sweep.stop");
  ASSERT_TRUE(dev().write({{"sweep.start", start + 1e9}, {"sweep.stop", stop + 1e9}}, progress).has_value());
  double const guard = start + 1e9 - locked_at().second;
  ASSERT_TRUE(dev().write({{"sweep.start", 1200e6 + guard}, {"sweep.stop", 1200e6 + guard + stop - start}}, progress).has_value());
  auto const [locked, lo_hz] = locked_at();
  EXPECT_TRUE(locked);
  EXPECT_NEAR(lo_hz, 1200e6, 100);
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
  for(double const rate : steps) {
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
    if(!sustained) {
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
  auto const report = written({{Id{"sweep.center"}, Value{100e6}},
                               {Id{"sweep.span"}, Value{0.0}},
                               {Id{"sweep_time"}, Value{0.5}},
                               {Id{"sweep.points"}, Value{std::int64_t{101}}}});
  for(WriteResult const &result : report.results) {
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
  std::println("[zero span] {} points, axis 0..{} s, LO {} Hz, max {:.1f} dBFS", static_cast<std::size_t>(grid->count), grid->stop, lo_hz,
               *std::ranges::max_element(*magnitude));
  // the settings go back to what the session found (bench rules: leave them as found)
  written({{Id{"sweep.center"}, Value{100e6}},
           {Id{"sweep.span"}, Value{2e6}},
           {Id{"sweep.points"}, Value{std::int64_t{1001}}},
           {Id{"sweep_time"}, Value{0.1}}});
}

// The window 96–104 MHz: with the input terminated the LO's DC spike, left uncorrected, stays outside the frame; with
// the chip's test signal on, the tone lands on the frequency axis where the LO and the rate put it.
TEST_F(SoapyHardware, ALimeSdrTraceFrameShowsTheTestToneAtItsFrequency) {
  open();
  StartState const restore{dev(), progress, {Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"rf.dc_offset_mode"}}};
  written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}, {Id{"rbw"}, Value{10e3}}, {Id{"rf.dc_offset_mode"}, Value{false}}});
  auto const quiet = one_trace(dev());
  ASSERT_TRUE(quiet.has_value());
  auto const *grid = std::get_if<Grid>(&quiet->x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 96e6);
  EXPECT_DOUBLE_EQ(grid->stop, 104e6);
  auto const back = dev().read(std::vector<Id>{"rf.frequency", "rf.sample_rate"}, progress);
  ASSERT_TRUE(back.has_value());
  double const lo_hz = real(*back, "rf.frequency");
  double const rate = real(*back, "rf.sample_rate");
  EXPECT_GE(96e6 - lo_hz, lo_guard_hz - 1.0) << "the LO is closer to the window than the guard"; // 1 Hz: the PLL's step
  // the spike's skirt reaches about 100 kHz from the LO: the first 100 kHz of the frame stay at the floor
  auto const *levels = std::get_if<std::vector<float>>(&quiet->channels[0].data);
  ASSERT_NE(levels, nullptr);
  std::vector<float> sorted(levels->begin(), levels->end());
  std::ranges::sort(sorted);
  double const floor_dbfs = sorted[sorted.size() / 2];
  auto const edge = static_cast<std::ptrdiff_t>(static_cast<double>(levels->size()) * 100e3 / 8e6);
  double const edge_dbfs = *std::ranges::max_element(levels->begin(), levels->begin() + edge);
  std::println("[tone off] floor {:.1f} dBFS, first 100 kHz max {:.1f} dBFS, LO {} Hz", floor_dbfs, edge_dbfs, lo_hz);
  EXPECT_LT(edge_dbfs, floor_dbfs + 20.0) << "the DC spike reaches into the frame";

  TestTone const tone{*chip};
  auto const frame = one_trace(dev());
  ASSERT_TRUE(frame.has_value());
  Peak const peak = peak_of(*frame);
  std::println("[tone] {:.1f} dBFS at {:.4f} MHz, expected {:.4f} MHz", peak.level, peak.hz / 1e6, (lo_hz + (rate / 8)) / 1e6);
  EXPECT_GT(peak.level, -3.0);
  EXPECT_NEAR(peak.hz, lo_hz + (rate / 8), 2 * 8e6 / 1000); // two of the frame's points
}

// The zero-span level at a tone's frequency agrees with the spectrum's peak. The test signal sits an eighth of the rate
// above the LO, so the fixed rates are chosen around the LO guard: 16 guards put the tone inside the spectrum's window,
// 8 guards put it on the zero span's center.
TEST_F(SoapyHardware, ALimeSdrZeroSpanAtTheTestToneAgreesWithTheSpectrumPeak) {
  open();
  StartState const restore{dev(), progress, {Id{"rf.sample_rate.auto"}, Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"sweep_time"}}};
  double const guard_hz = 150e3 + (8 * 100e3); // at RBW 100 kHz, the rectangle window
  TestTone const tone{*chip};
  written(
      {{Id{"rbw"}, Value{100e3}}, {Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{4e6}}, {Id{"rf.sample_rate"}, Value{16 * guard_hz}}});
  auto const spectrum = one_trace(dev());
  ASSERT_TRUE(spectrum.has_value());
  Peak const peak = peak_of(*spectrum);

  auto const report = written({{Id{"rf.sample_rate"}, Value{8 * guard_hz}},
                               {Id{"sweep.center"}, Value{peak.hz}},
                               {Id{"sweep.span"}, Value{0.0}},
                               {Id{"sweep_time"}, Value{0.1}}});
  for(WriteResult const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  auto const zero = one_trace(dev());
  ASSERT_TRUE(zero.has_value());
  EXPECT_EQ(zero->x.unit, "s");
  auto const *levels = std::get_if<std::vector<float>>(&zero->channels[0].data);
  ASSERT_NE(levels, nullptr);
  ASSERT_GT(levels->size(), 10U);
  std::vector<float> sorted(levels->begin(), levels->end());
  std::ranges::sort(sorted);
  double const median_dbfs = sorted[sorted.size() / 2];
  std::println("[tone zero] spectrum peak {:.2f} dBFS at {:.4f} MHz, zero-span median {:.2f} dBFS", peak.level, peak.hz / 1e6, median_dbfs);
  EXPECT_GT(peak.level, -3.0);
  EXPECT_NEAR(median_dbfs, peak.level, 1.5);
}

TEST_F(SoapyHardware, ALimeSdrMaxHoldIsAtLeastClearWrite) {
  open();
  // The FM antenna is on LNAW; the window 88–108 MHz at RBW 10 kHz
  auto const schema = dev().schema();
  std::string fm_antenna;
  for(Parameter const &param : schema.parameters) {
    if(param.id == "antenna") {
      for(Choice const &choice : param.choices) {
        if(choice.id == "lnaw" || choice.label == "LNAW") {
          fm_antenna = choice.id;
        }
      }
    }
  }
  if(fm_antenna.empty()) {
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
  for(auto const index : iota(std::size_t{0}, last_levels->size())) {
    if((*last_levels)[index] < (*first_levels)[index]) {
      ++lost;
    }
  }
  EXPECT_EQ(lost, 0U) << "the max hold lost " << lost << " points of its own first frame";
  std::size_t below_clear = 0;
  auto const comparable = std::min(last_levels->size(), clear_levels->size());
  for(auto const index : iota(std::size_t{0}, comparable)) {
    if((*last_levels)[index] < (*clear_levels)[index]) {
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
  for(Parameter const &param : schema.parameters) {
    if(param.id == "antenna") {
      for(Choice const &choice : param.choices) {
        if(choice.id == "lnaw" || choice.label == "LNAW") {
          fm_antenna = choice.id;
        }
      }
    }
  }
  if(fm_antenna.empty()) {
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
    for(auto const index : iota(std::size_t{0}, pairs)) {
      if(levels[index] <= median && levels[index + 1] <= median) {
        diffs.push_back(std::abs(static_cast<double>(levels[index + 1]) - static_cast<double>(levels[index])));
      }
    }
    if(diffs.size() < 10) {
      return std::numeric_limits<double>::quiet_NaN();
    }
    double total = 0;
    for(double const difference : diffs) {
      total += difference;
    }
    double const mean = total / static_cast<double>(diffs.size());
    double squared_total = 0;
    for(double const difference : diffs) {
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
  auto const report = written({{Id{"sweep.start"}, Value{70e6}},
                               {Id{"sweep.stop"}, Value{1000e6}},
                               {Id{"rbw"}, Value{100e3}},
                               {Id{"sweep.points"}, Value{std::int64_t{32768}}}});
  for(WriteResult const &result : report.results) {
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

// The stitched frame of a window wider than one capture. On the terminated input every step's noise floor repeats from
// sweep to sweep — a block that still carries the retune does not — and is continuous across the seams; with the chip's
// test signal on, every step shows the tone where its own LO puts it.
TEST_F(SoapyHardware, ALimeSdrTracesAWindowWiderThanOneCapture) {
  open();
  StartState const restore{dev(), progress, {Id{"antenna"}, Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"sweep.points"}}};
  // The window 70–1000 MHz at RBW 100 kHz: wider than one capture at the device's highest rate, so the sweep runs in LO
  // steps and stitches them into one trace frame. No input port: what LNAW picks up on this bench (900 MHz) moves the floor.
  auto const report = written({{Id{"antenna"}, Value{std::string{"none"}}},
                               {Id{"sweep.start"}, Value{70e6}},
                               {Id{"sweep.stop"}, Value{1000e6}},
                               {Id{"rbw"}, Value{100e3}},
                               {Id{"sweep.points"}, Value{std::int64_t{32768}}}});
  // sweep.points at its maximum is coerced to the bin count: one bin per point, so the checks see the stitched bins.
  for(WriteResult const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  // The derivation's step count: the window is wider than one capture at 61.44 MS/s, and the LO sits at least the 6 MHz
  // near-LO strip below each sub-window, so a step is 0.8 · rate / 2 − 6 MHz = 18.576 MHz wide and the window sweeps in
  // ceil(930/18.576) = 51 equal steps.
  double const rate = 61.44e6;
  double const lo_dist = 6e6; // the near-LO strip fits the step rate
  auto const n_steps = static_cast<std::size_t>(std::ceil(930e6 / ((0.8 * rate / 2) - lo_dist)));
  // One sweep in about a hundred steps would carry the retune, so eight sweeps see it if it is not dropped.
  std::size_t const n_sweeps = 8;
  std::vector<std::vector<double>> floors(n_steps); // each step's noise floor, one per sweep
  std::vector<double> power;
  double grid_start = 0;
  double grid_stop = 0;
  std::uint32_t grid_count = 0;
  double sweep_s = 0;
  for(auto const sweep : iota(std::size_t{0}, n_sweeps)) {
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
    EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level) && level >= -300.0F; }))
        << "a level is not finite dBFS";
    auto const *grid = std::get_if<Grid>(&frame.x.points);
    ASSERT_NE(grid, nullptr);
    EXPECT_EQ(frame.x.unit, "Hz");
    EXPECT_EQ(grid->count, magnitude->size());
    if(sweep == 0) {
      grid_start = grid->start;
      grid_stop = grid->stop;
      grid_count = grid->count;
      power.assign(magnitude->size(), 0.0);
    }
    for(auto const index : iota(std::size_t{0}, magnitude->size())) {
      power[index] += std::pow(10.0, static_cast<double>((*magnitude)[index]) / 10.0);
    }
    for(auto const step : iota(std::size_t{0}, n_steps)) {
      // the step's quarter-percentile level, two bins inside its edges
      std::vector<float> part(magnitude->begin() + static_cast<std::ptrdiff_t>((step * magnitude->size() / n_steps) + 2),
                              magnitude->begin() + static_cast<std::ptrdiff_t>(((step + 1) * magnitude->size() / n_steps) - 2));
      std::ranges::sort(part);
      floors[step].push_back(part[part.size() / 4]);
    }
  }
  double largest_bump_db = 0;
  for(auto const step : iota(std::size_t{0}, n_steps)) {
    std::vector<double> sorted_floor = floors[step];
    std::ranges::sort(sorted_floor);
    double const bump_db = sorted_floor.back() - sorted_floor[sorted_floor.size() / 2];
    largest_bump_db = std::max(largest_bump_db, bump_db);
    EXPECT_LT(bump_db, 4.0) << "one sweep's noise floor of step " << step << " stands above the other sweeps'";
  }
  // the axis is exactly the written window, not a clamp to one capture
  EXPECT_DOUBLE_EQ(grid_start, 70e6);
  EXPECT_DOUBLE_EQ(grid_stop, 1000e6);
  // The averaged power back to dBFS: the level every check below runs on.
  std::vector<float> avg(power.size());
  for(auto const index : iota(std::size_t{0}, power.size())) {
    avg[index] = static_cast<float>(10.0 * std::log10(power[index] / static_cast<double>(n_sweeps)));
  }
  std::vector<float> sorted(avg);
  std::ranges::sort(sorted);
  double const median_dbfs = sorted[sorted.size() / 2];
  // A stitching artifact — a biased near-LO floor, a leaked spike — prints a step of 10–15 dB at a sub-window boundary.
  expect_seams_continuous(avg, n_steps, 8.0);
  std::println("[wide sweep] {} steps, {} points, {} sweeps in {:.2f} s, axis {}..{} Hz, median {:.1f} dBFS, largest floor bump {:.1f} dB", n_steps,
               static_cast<std::size_t>(grid_count), n_sweeps, sweep_s, grid_start, grid_stop, median_dbfs, largest_bump_db);

  TestTone const tone{*chip};
  auto const toned = one_trace(dev());
  ASSERT_TRUE(toned.has_value());
  auto const *levels = std::get_if<std::vector<float>>(&toned->channels[0].data);
  ASSERT_NE(levels, nullptr);
  double const bin_hz = 930e6 / static_cast<double>(levels->size() - 1);
  for(auto const step : iota(std::size_t{0}, n_steps)) {
    auto const first = static_cast<std::ptrdiff_t>(step * levels->size() / n_steps);
    auto const last = static_cast<std::ptrdiff_t>((step + 1) * levels->size() / n_steps);
    auto const top = std::max_element(levels->begin() + first, levels->begin() + last);
    double const found_hz = 70e6 + (bin_hz * static_cast<double>(top - levels->begin()));
    // the step's LO is lo_dist below its sub-window, the tone an eighth of the rate above the LO
    double const expected_hz = 70e6 + (930e6 * static_cast<double>(step) / static_cast<double>(n_steps)) - lo_dist + (rate / 8);
    EXPECT_GT(*top, -6.0F) << "no tone in step " << step;
    EXPECT_NEAR(found_hz, expected_hz, 2 * bin_hz) << "the tone of step " << step << " is misplaced";
  }
}

// The DC component of the iq stream — the mean of the samples of LO-centred blocks, the centre bin of the LO — measured
// with rf.dc_offset_mode on and off over ~1 s each: the chip's own offset, on the terminated input.
TEST_F(SoapyHardware, ALimeSdrDcOffsetModeChangesTheCentreBin) {
  open();
  StartState const guard{dev(), progress, {Id{"antenna"}, Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"rf.dc_offset_mode"}}};
  written({{Id{"antenna"}, Value{std::string{"lnaw"}}},
           {Id{"sweep.center"}, Value{100e6}},
           {Id{"sweep.span"}, Value{span_for_rate(2e6)}},
           {Id{"rbw"}, Value{10e3}}});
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
  std::println("[dc lime] the centre bin with the mode on {:.6f}{:+.6f}j (|{:.6f}|), off {:.6f}{:+.6f}j (|{:.6f}|)", on_mean.real(), on_mean.imag(),
               std::abs(on_mean), off_mean.real(), off_mean.imag(), std::abs(off_mean));
  // The automatic correction suppresses the spike by well over 20 times, so 5 times is a wide margin.
  EXPECT_TRUE(std::isfinite(on_mean.real()) && std::isfinite(on_mean.imag()));
  EXPECT_TRUE(std::isfinite(off_mean.real()) && std::isfinite(off_mean.imag()));
  EXPECT_GT(std::abs(off_mean), 5.0 * std::abs(on_mean))
      << "the DC offset mode does not move the centre bin: on |" << std::abs(on_mean) << "|, off |" << std::abs(off_mean) << "|";
}

// Basic tier: both RX channels at once, every iq frame carries both channels, the stream delivers at the
// configured rate, and the two channels' noise floors agree within a few dB. No input port is selected, so their floors
// are comparable; the test signal on the second channel alone shows that the channels are not
// mixed.
TEST_F(SoapyHardware, ALimeSdrMimoDeliversBothChannels) {
  open();
  auto const schema = dev().schema();
  ASSERT_NE(find_param(schema, "receiver"), nullptr) << "the receiver choice is not offered on the LimeSDR";
  StartState const guard{dev(), progress, {Id{"antenna"}, Id{"gain"}, Id{"sweep.center"}, Id{"sweep.span"}}};
  // The same gain on both channels and no input port, so nothing the ports pick up is in the floors
  Values const changes{{Id{"receiver"}, Value{std::string{"both"}}},
                       {Id{"gain"}, Value{fit(20.0, span_of(schema, "gain"))}},
                       {Id{"rx[2].gain"}, Value{fit(20.0, span_of(schema, "gain"))}},
                       {Id{"sweep.center"}, Value{100e6}},
                       {Id{"sweep.span"}, Value{span_for_rate(10e6)}},
                       {Id{"antenna"}, Value{std::string{"none"}}},
                       {Id{"rx[2].antenna"}, Value{std::string{"none"}}}};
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
  std::println("[mimo] {} iq frames in {:.2f} s: {:.2f} MS/s per channel (device {:.2f} MS/s), {} gaps", sink.iq_frames(), elapsed_s, measured_msps,
               rate / 1e6, sink.gaps());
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
  // The two receivers alone, without an input: their median floors agree within a few dB
  std::vector<float> sorted(first->begin(), first->end());
  std::ranges::sort(sorted);
  double const floor_first = sorted[sorted.size() / 2];
  std::vector<float> sorted2(second->begin(), second->end());
  std::ranges::sort(sorted2);
  double const floor_second = sorted2[sorted2.size() / 2];
  std::println("[mimo] trace noise floors {:.1f} / {:.1f} dBFS", floor_first, floor_second);
  EXPECT_LT(std::abs(floor_first - floor_second), 6.0) << "the two channels' noise floors differ by more than a few dB";

  // the tone, an eighth of the 10 MS/s above the LO, lies inside the window
  TestTone const tone{*chip, 1};
  auto const toned = one_trace(dev());
  ASSERT_TRUE(toned.has_value());
  std::println("[mimo tone] trace[1] max {:.1f} dBFS, trace[2] max {:.1f} dBFS", peak_of(*toned, 0).level, peak_of(*toned, 1).level);
  EXPECT_GT(peak_of(*toned, 1).level, -3.0);
  EXPECT_LT(peak_of(*toned, 0).level, -40.0) << "the second channel's tone shows in the first channel";

  // Swept in steps on both channels, the tone in every step: a retune that stalls the stream takes seconds, and a block
  // with samples missing smears the tone.
  (void)written({{Id{"sweep.start"}, Value{400e6}}, {Id{"sweep.stop"}, Value{500e6}}, {Id{"rbw"}, Value{100e3}}});
  auto const begin = std::chrono::steady_clock::now();
  TestTone const stepped_tone{*chip, 1, "4"}; // a quarter of the rate above the LO: inside every step's sub-window
  CountingSink swept;
  swept.stop_after_trace_frames(5);
  swept.deadline(begin + 15s);
  auto const run = dev().acquire(swept);
  EXPECT_TRUE(run.has_value()) << (run.has_value() ? "" : run.error().message);
  std::println("[mimo sweep] 5 sweeps of 100 MHz in {:.2f} s", std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count());
  ASSERT_TRUE(swept.last_trace().has_value()) << "no stepped sweep on both channels";
  EXPECT_LT(std::chrono::steady_clock::now() - begin, 10s);
  auto const *const levels = std::get_if<std::vector<float>>(&swept.last_trace()->channels.at(1).data);
  ASSERT_NE(levels, nullptr);
  auto const smeared = std::ranges::count_if(*levels, [](float level) { return level > -40; });
  std::println("[mimo sweep] trace[2] max {:.1f} dBFS, {} of {} points above -40 dBFS", peak_of(*swept.last_trace(), 1).level, smeared,
               levels->size());
  EXPECT_GT(peak_of(*swept.last_trace(), 1).level, -3.0);
  EXPECT_LT(smeared, static_cast<std::ptrdiff_t>(levels->size() / 10));
}

// The median of one channel of a trace frame: its noise floor.
double floor_of(Frame const &frame, std::size_t channel) {
  auto levels = std::get<std::vector<float>>(frame.channels.at(channel).data);
  std::ranges::sort(levels);
  return levels[levels.size() / 2];
}

// The receivers share one LO: tuning the second alone must leave no digital shift in the first. With the automatic DC
// correction off, the chip's own offset stands at 0 Hz of the samples, and a shift left on moves it away from there.
TEST_F(SoapyHardware, ALimeSdrFirstReceiverStaysOnItsFrequencyWhileTheSecondIsTuned) {
  open();
  StartState const guard{dev(), progress, {Id{"antenna"}, Id{"sweep.center"}, Id{"sweep.span"}, Id{"rf.dc_offset_mode"}}};
  auto const offset = [&] {
    check_setting(dev(), progress, "rf.dc_offset_mode", Value{false});
    CountingSink sink;
    sink.deadline(std::chrono::steady_clock::now() + 1s);
    auto const result = dev().acquire(sink);
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
    EXPECT_GT(sink.iq_samples(), 0U) << "no iq samples arrived";
    return std::abs(sink.iq_mean());
  };
  (void)written({{Id{"antenna"}, Value{std::string{"none"}}}, {Id{"sweep.span"}, Value{4e6}}, {Id{"sweep.center"}, Value{449e6}}});
  double const before = offset();
  (void)written({{Id{"receiver"}, Value{std::string{"rx2"}}}});
  for(double const center : {450e6, 449e6}) {
    (void)written({{Id{"sweep.center"}, Value{center}}});
    CountingSink sink;
    sink.deadline(std::chrono::steady_clock::now() + 200ms);
    EXPECT_TRUE(dev().acquire(sink).has_value());
  }
  (void)written({{Id{"receiver"}, Value{std::string{"rx1"}}}});
  double const after = offset();
  std::println("[lime lo] the first receiver's DC offset {:.6f} before, {:.6f} after the second was tuned", before, after);
  EXPECT_GT(after, before / 3) << "the first receiver is shifted from its frequency";
  // Nor may the second's frequency stall a sweep of the first past it.
  (void)written({{Id{"sweep.start"}, Value{400e6}}, {Id{"sweep.stop"}, Value{500e6}}, {Id{"rbw"}, Value{100e3}}});
  CountingSink swept;
  swept.stop_after_trace_frames(2);
  swept.deadline(std::chrono::steady_clock::now() + 10s);
  auto const run = dev().acquire(swept);
  EXPECT_TRUE(run.has_value()) << (run.has_value() ? "" : run.error().message);
  EXPECT_TRUE(swept.last_trace().has_value()) << "no sweep past the second receiver's frequency";
}

// Each receiver's gain and antenna are its own on the chip: a write of one leaves the other's read-back and noise floor,
// and they survive a switch to one receiver and back.
TEST_F(SoapyHardware, ALimeSdrControlsEachReceiverOnItsOwn) {
  open();
  StartState const guard{dev(), progress, {Id{"receiver"}, Id{"antenna"}, Id{"gain"}, Id{"sweep.center"}, Id{"sweep.span"}}};
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}, {Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{2e6}}});
  auto const read = [this](char const *id) {
    auto const back = dev().read(std::vector<Id>{Id{id}}, progress);
    return back.has_value() ? back->front().second : Value{};
  };
  auto const floors = [this](double first_db, double second_db) {
    (void)written({{Id{"gain"}, Value{first_db}}, {Id{"rx[2].gain"}, Value{second_db}}});
    auto const frame = one_trace(dev());
    EXPECT_TRUE(frame.has_value() && frame->channels.size() == 2);
    return frame.has_value() && frame->channels.size() == 2 ? std::pair{floor_of(*frame, 0), floor_of(*frame, 1)} : std::pair{0.0, 0.0};
  };
  auto const low = floors(10.0, 10.0);
  auto const second_up = floors(10.0, 60.0);
  auto const first_up = floors(60.0, 10.0);
  std::println("[receivers] floors rx1/rx2: 10/10 dB {:.1f}/{:.1f}, 10/60 dB {:.1f}/{:.1f}, 60/10 dB {:.1f}/{:.1f} dBFS", low.first, low.second,
               second_up.first, second_up.second, first_up.first, first_up.second);
  EXPECT_GT(second_up.second, low.second + 6.0) << "RX2's gain does not move RX2's floor";
  EXPECT_LT(std::abs(second_up.first - low.first), 3.0) << "RX2's gain moved RX1's floor";
  EXPECT_GT(first_up.first, low.first + 6.0) << "RX1's gain does not move RX1's floor";
  EXPECT_LT(std::abs(first_up.second - low.second), 3.0) << "RX1's gain moved RX2's floor";

  (void)written({{Id{"antenna"}, Value{std::string{"lnal"}}}, {Id{"rx[2].antenna"}, Value{std::string{"lnaw"}}}});
  EXPECT_EQ(std::get<std::string>(read("antenna")), "lnal");
  EXPECT_EQ(std::get<std::string>(read("rx[2].antenna")), "lnaw");
  (void)written({{Id{"rx[2].antenna"}, Value{std::string{"lnah"}}}});
  EXPECT_EQ(std::get<std::string>(read("antenna")), "lnal") << "RX2's antenna moved RX1's";
  (void)written({{Id{"gain"}, Value{20.0}}, {Id{"rx[2].gain"}, Value{40.0}}});
  double const gain_first = std::get<double>(read("gain"));
  double const gain_second = std::get<double>(read("rx[2].gain"));
  (void)written({{Id{"receiver"}, Value{std::string{"rx2"}}}});
  EXPECT_EQ(std::get<double>(read("gain")), gain_second);
  EXPECT_EQ(std::get<std::string>(read("antenna")), "lnah");
  (void)written({{Id{"receiver"}, Value{std::string{"rx1"}}}});
  EXPECT_EQ(std::get<double>(read("gain")), gain_first);
  EXPECT_EQ(std::get<std::string>(read("antenna")), "lnal");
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

// ---- the LibreSDR (plutosdr) on this bench ---- Parameterized by transport: "usb" and "ip". A variant
// skips when its transport is not found, and also when the open of its address fails — the module caches enumeration
// results process-wide, so a listed device may be gone.

class PlutoHardware : public testing::TestWithParam<std::string> {
protected:
  void SetUp() override {
    if(!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    std::string const prefix = GetParam() + ":";
    // The first plutosdr enumeration in the process scans USB and the network and costs about 1.6 s; the module caches
    // its results, so the later rounds of this run return them at once.
    auto const scan_start = std::chrono::steady_clock::now();
    auto const devices = enumerate_soapy("plutosdr");
    auto const scan_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - scan_start).count();
    std::println("[discovery] plutosdr enumeration ({} variant) took {} ms", GetParam(), static_cast<long long>(scan_ms));
    for(auto const &info : devices) {
      auto const uri_it = info.find("uri");
      if(uri_it != info.end() && uri_it->second.starts_with(prefix)) {
        uri = uri_it->second;
        break;
      }
    }
    if(uri.empty()) {
      GTEST_SKIP() << "no LibreSDR on the " << GetParam() << " transport (SoapySDR driver=plutosdr)";
    }
    // The product open, through the driver's address and wire format; a failure here is the clean skip — the module's
    // cache can list a device that is gone. The driver is a fixture member: the device holds the driver's clock for the
    // sensor poll, so it must outlive the device.
    driver = std::make_unique<SoapyDriver>();
    auto opened = driver->open("soapy:driver=plutosdr,uri=" + uri, host, progress);
    if(!opened.has_value()) {
      GTEST_SKIP() << "cannot open the LibreSDR at " << uri << ": " << opened.error().message;
    }
    device = std::move(*opened);
  }
  // The device destructor deactivates and closes the stream; these tests never switch the output on.
  void TearDown() override {
    device.reset();
    runner.reset();
    driver.reset(); // the device holds the driver's clock; it goes last
  }

  // Opens the device on one wire format for the rate test, which measures CF32 and CS16 itself. It returns false and
  // fills open_error on failure so the caller asserts in the test body — an ASSERT here would only leave device null.
  [[nodiscard]] bool open_on_format(std::string const &format) {
    auto sdr = make_soapy_sdr("plutosdr", std::nullopt, std::optional<std::string>{uri});
    if(!sdr.has_value()) {
      open_error = sdr.error().message;
      return false;
    }
    auto opened = open_soapy(std::move(*sdr), host, progress, clock, format);
    if(!opened.has_value()) {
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
    if(!report.has_value()) {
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
  for(Parameter const &param : schema.parameters) {
    if(!param.ranges.empty()) {
      std::println("[open] {} {}..{}", param.id, param.ranges.front().min, param.ranges.back().max);
    }
    if(param.id == "antenna") {
      for(Choice const &choice : param.choices) {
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
  for(Parameter const &param : schema.parameters) {
    if(param.id.starts_with("gain.") && !param.ranges.empty()) {
      check_one(param.id, Value{fit((param.ranges.front().min + param.ranges.front().max) / 2, span_of(schema, param.id))});
    }
  }
  std::string const antenna = first_choice(schema, "antenna");
  if(!antenna.empty()) {
    check_one("antenna", Value{antenna});
  }
  check_one("ref_level", Value{-20.0});
  check_one("display.range", Value{80.0});
  check_one("trace.window", Value{std::string{"hann"}});
}

// Basic tier: every writable receive control the schema carries on this transport, written and read back, never
// rejected; the start state is restored at the end and on failure, and one trace frame arrives after each change.
TEST_P(PlutoHardware, APlutoSdrReadsBackEveryReceiveControl) {
  Schema const schema = dev().schema();
  StartState const guard{dev(),
                         progress,
                         {Id{"sweep.center"}, Id{"sweep.span"}, Id{"rbw"}, Id{"rf.sample_rate"}, Id{"rf.bandwidth"}, Id{"rf.sample_rate.auto"},
                          Id{"rf.bandwidth.auto"}, Id{"agc.mode"}, Id{"rf.dc_offset_mode"}, Id{"rf.iq_tracking"}, Id{"rf.freq_correction"}}};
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
  if(GetParam() == "ip") {
    check_one("agc.mode", Value{std::string{"fast_attack"}});
    check_one("agc.mode", Value{std::string{"hybrid"}});
    // The libiio rows over ip: rf.dc_offset_mode and rf.iq_tracking need attributes the LibreSDR's firmware does not
    // carry (bench 2026-12-14), so the schema does not offer them; rf.freq_correction is offered, but the device
    // refuses the write outside a narrow window around its read value.
    std::array<Id, 2> const absent_rows = {Id{"rf.dc_offset_mode"}, Id{"rf.iq_tracking"}};
    for(Id const &id : absent_rows) {
      if(find_param(schema, id) == nullptr) {
        std::println("[ip] {} is absent: the firmware does not carry its libiio attribute", id);
      }
    }
    auto const correction = dev().write({{Id{"rf.freq_correction"}, Value{5.0}}}, progress);
    ASSERT_TRUE(correction.has_value()) << correction.error().message;
    ASSERT_EQ(correction->results.size(), 1U);
    std::println("[ip] rf.freq_correction 5.0: outcome {} — {}", static_cast<int>(correction->results[0].outcome), correction->results[0].message);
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
  std::println("[{}] info.hw_serial '{}' info.fw_version '{}'", GetParam(), std::get<std::string>(*serial_value), std::get<std::string>(*fw_value));
}

// Basic tier: every status.* sensor the schema carries is read and printed with its units; the same list over both
// transports — the sensors travel through the module, not libiio. Read-only, nothing to restore.
TEST_P(PlutoHardware, APlutoSdrStatusSensorsAreRead) {
  Schema const schema = dev().schema();
  auto const all = dev().read({}, progress);
  ASSERT_TRUE(all.has_value()) << all.error().message;
  for(Parameter const &param : schema.parameters) {
    if(!param.id.starts_with("status.")) {
      continue;
    }
    auto const *value = find(*all, param.id);
    ASSERT_NE(value, nullptr) << param.id << ": the read has no entry";
    if(auto const *number = std::get_if<double>(value)) {
      std::println("[sensor {}] {} {} {}", GetParam(), param.id, *number, param.unit);
    } else if(auto const *flag = std::get_if<bool>(value)) {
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
  std::println("[iq 2 MS/s {}] {} iq frames, {} samples in {:.2f} s, {} gaps, {} x-discontinuities, mean {:.2f} MS/s", GetParam(), sink.iq_frames(),
               sink.iq_samples(), elapsed_s, sink.gaps(), sink.discontinuities(), rate_msps);
  EXPECT_GT(sink.iq_frames(), 0U);
  EXPECT_EQ(sink.gaps(), 0U) << "the iq stream reported a gap within 10 s at 2 MS/s";
  EXPECT_EQ(sink.discontinuities(), 0U) << "the iq x axis is not consecutive";
  auto const fault = dev().read(std::vector<Id>{"status.receiver_fault"}, progress);
  ASSERT_TRUE(fault.has_value());
  EXPECT_EQ(std::get<std::string>(fault->at(0).second), "") << "the receiver stands still";
}

TEST_P(PlutoHardware, APlutoSdrFindsTheHighestSustainableSampleRate) {
  device.reset(); // the rate test opens each wire format itself; the busy guard counts sessions
  std::array const steps = {1e6, 2e6, 2.5e6, 3e6, 4e6, 5e6, 6e6, 8e6, 10e6, 12e6, 15e6, 20e6, 25e6, 30e6};
  for(char const *format : {"CF32", "CS16"}) {
    ASSERT_TRUE(open_on_format(format)) << open_error;
    double highest_sustained = 0;
    for(double const rate : steps) {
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
      std::println("[rate {} {}] asked {:.2f} MS/s, device reads {:.2f} MS/s: measured {:.2f} MS/s ({:.1f} MB/s), {} gaps -> {}", GetParam(), format,
                   rate / 1e6, read_back / 1e6, measured_msps, measured_msps * 8, sink.gaps(), sustained ? "sustained" : "NOT sustained");
      if(!sustained) {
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
  std::println("[trace {}] {} bins, axis {}..{} Hz, LO {} Hz, max {:.1f} dBFS", GetParam(), static_cast<std::size_t>(grid->count), grid->start,
               grid->stop, lo_hz, *std::ranges::max_element(*magnitude));
}

// Basic tier: the zero-span frame's shape: the x axis is time from 0 to the sweep time, the points the written count;
// no assertion on what the RF input sees.
TEST_P(PlutoHardware, APlutoSdrZeroSpanFrameHasATimeAxis) {
  auto const report = written({{Id{"sweep.center"}, Value{100e6}},
                               {Id{"sweep.span"}, Value{0.0}},
                               {Id{"sweep_time"}, Value{0.5}},
                               {Id{"sweep.points"}, Value{std::int64_t{101}}}});
  for(WriteResult const &result : report.results) {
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
  std::println("[zero span {}] {} points, axis 0..{} s, LO {} Hz, max {:.1f} dBFS", GetParam(), static_cast<std::size_t>(grid->count), grid->stop,
               lo_hz, *std::ranges::max_element(*magnitude));
  // the settings go back to what the session found (bench rules: leave them as found)
  written({{Id{"sweep.center"}, Value{100e6}},
           {Id{"sweep.span"}, Value{2e6}},
           {Id{"sweep.points"}, Value{std::int64_t{1001}}},
           {Id{"sweep_time"}, Value{0.1}}});
}

TEST_P(PlutoHardware, APlutoSdrTraceFrameWithATwoMegahertzWindow) {
  // The test checks the axis and that no DC spike sits in the window — the bin at the LO is outside it; what
  // reaches RX1A over the loopback is not asserted.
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
  std::println("[2 MHz window {}] {} bins, axis {}..{} Hz, LO {} Hz at {} MS/s, max {:.1f} dBFS", GetParam(), static_cast<std::size_t>(grid->count),
               grid->start, grid->stop, lo_hz, real(*back, "rf.sample_rate") / 1e6, *std::ranges::max_element(*magnitude));
}

// Basic tier: the stitched frame's axis is exactly the written window — no assertion on what the RF input sees; the
// seams are the advanced test below.
TEST_P(PlutoHardware, APlutoSdrSteppedFrameAxisIsTheWindow) {
  // The window 400–500 MHz at RBW 100 kHz: wider than one capture at the step rate (8 MS/s), so the sweep runs 45 LO
  // steps stitched into one trace frame.
  auto const report = written({{Id{"sweep.start"}, Value{400e6}},
                               {Id{"sweep.stop"}, Value{500e6}},
                               {Id{"rbw"}, Value{100e3}},
                               {Id{"sweep.points"}, Value{std::int64_t{32768}}}}); // one bin per point (coerced to the bin count)
  for(WriteResult const &result : report.results) {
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

// A window wider than one capture is one stitched frame.
TEST_P(PlutoHardware, APlutoSdrTracesAWindowWiderThanOneCapture) {
  // The window 400–500 MHz at RBW 100 kHz: wider than one capture at the step rate (8 MS/s), so the sweep runs 45 LO
  // steps stitched into one trace frame. No signal at RX1A is needed: the axis and the seams are all the test checks.
  auto const report = written({{Id{"sweep.start"}, Value{400e6}},
                               {Id{"sweep.stop"}, Value{500e6}},
                               {Id{"rbw"}, Value{100e3}},
                               {Id{"sweep.points"}, Value{std::int64_t{32768}}}}); // one bin per point (coerced to the bin count)
  for(WriteResult const &result : report.results) {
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
  std::println("[wide sweep {}] {} steps, {} points, {:.2f} s, axis {}..{} Hz, median {:.1f} dBFS, max {:.1f} dBFS", GetParam(), n_steps,
               static_cast<std::size_t>(grid->count), sweep_s, grid->start, grid->stop, median_dbfs, peak);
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

// ---- the generator, from TX1A through the attenuator into RX1A ----

// The strongest TX gain a test sets: 89 dB of range minus 40 dB of attenuation, so TX1A stays at or below -32 dBm.
constexpr double tx_gain_limit_db = 49.0;
constexpr double tx_gain_db = 39.0;
constexpr double carrier_hz = 433.92e6;

bool loopback_fitted() {
  auto const attenuation = test_support::rf_setup_parameter("libresdr_loopback_", "db");
  return attenuation.has_value() && *attenuation >= 20;
}

// The level of the strongest point within 2 kHz of a frequency.
double level_at(Frame const &frame, double wanted_hz) {
  double out = -300;
  if(frame.channels.empty()) {
    ADD_FAILURE() << "not a trace frame";
    return out;
  }
  auto const *levels = std::get_if<std::vector<float>>(&frame.channels[0].data);
  auto const *grid = std::get_if<Grid>(&frame.x.points);
  if(levels == nullptr || grid == nullptr || levels->size() < 2) {
    ADD_FAILURE() << "not a trace frame";
    return out;
  }
  double const step = (grid->stop - grid->start) / static_cast<double>(levels->size() - 1);
  for(std::size_t const index : iota(std::size_t{0}, levels->size())) {
    if(std::abs(grid->start + (step * static_cast<double>(index)) - wanted_hz) <= 2e3) {
      out = std::max(out, static_cast<double>((*levels)[index]));
    }
  }
  return out;
}

class LimeTransmit : public SoapyHardware {
protected:
  void SetUp() override {
    SoapyHardware::SetUp();
    if(IsSkipped()) {
      return;
    }
    open();
  }
  // The output is switched off and seen off, also after a failure.
  void TearDown() override {
    if(device != nullptr) {
      (void)dev().write({{Id{"generator.output"}, Value{false}}}, progress); // NOLINT(bugprone-unused-return-value): the reads below say what holds
      EXPECT_FALSE(output_is_on());
      if(switched_on) {
        expect_tx_muted(*chip);
      }
    }
    SoapyHardware::TearDown();
  }
  // The chip's TX muted: the PAD at its lowest, the IAMP at the lowest the TX filter's calibration leaves it.
  static void expect_tx_muted(Soapy &sdr) {
    EXPECT_NEAR(sdr.get_gain(soapysdr_tx, 0, "PAD"), 0.0, 0.1);
    EXPECT_LE(sdr.get_gain(soapysdr_tx, 0, "IAMP"), -6.0);
  }
  Value one(std::string_view id) {
    auto const back = dev().read(std::vector<Id>{Id{id}}, progress);
    auto const *value = back.has_value() ? find(*back, id) : nullptr;
    return value != nullptr ? *value : Value{};
  }
  double number(std::string_view id) {
    auto const value = one(id);
    auto const *real_value = std::get_if<double>(&value);
    return real_value != nullptr ? *real_value : std::nan("");
  }
  std::int64_t underruns() {
    auto const value = one("generator.underruns");
    auto const *count = std::get_if<std::int64_t>(&value);
    return count != nullptr ? *count : -1;
  }
  std::string fault() {
    auto const value = one("generator.fault");
    auto const *text = std::get_if<std::string>(&value);
    return text != nullptr ? *text : "no generator.fault";
  }
  bool output_is_on() {
    auto const value = one("generator.output");
    auto const *flag = std::get_if<bool>(&value);
    return flag != nullptr && *flag;
  }
  void expect_no_fault() {
    EXPECT_TRUE(output_is_on());
    EXPECT_EQ(fault(), "");
  }
  void write_all(Values const &changes) {
    for(WriteResult const &result : written(changes).results) {
      EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
    }
  }
  void switch_on(Values more = {}) {
    switched_on = true;
    more.emplace_back(Id{"generator.output"}, Value{true});
    write_all(more);
    ASSERT_TRUE(output_is_on()) << fault();
  }
  // The eighth trace frame from here: what the driver still held is read through. The receive stream stays running, so
  // the writes that follow meet it as a client's do.
  Frame trace() {
    CountingSink sink;
    sink.stop_after_trace_frames(8);
    sink.leave_running();
    sink.deadline(std::chrono::steady_clock::now() + 30s);
    auto const result = dev().acquire(sink);
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
    EXPECT_TRUE(sink.last_trace().has_value()) << "no trace frame arrived";
    return sink.last_trace().value_or(Frame{});
  }
  // Each receive channel shows its own test tone (a rate / 8 on the first, a rate / 4 on the second) at the rate that
  // reads back: the channels are neither mixed nor swapped.
  void expect_tones(std::vector<std::size_t> const &channels) {
    Frame const frame = trace();
    ASSERT_EQ(frame.channels.size(), channels.size());
    double const rate = number("rf.sample_rate");
    double const lo_hz = number("rf.frequency");
    auto const *grid = std::get_if<Grid>(&frame.x.points);
    ASSERT_NE(grid, nullptr);
    double const point_hz = (grid->stop - grid->start) / static_cast<double>(grid->count - 1);
    for(std::size_t const slot : iota(std::size_t{0}, channels.size())) {
      EXPECT_NEAR(peak_of(frame, slot).hz, lo_hz + (rate / (channels[slot] == 0 ? 8 : 4)), std::max(2e3, 2 * point_hz)) << "slot " << slot;
    }
    EXPECT_NEAR(chip->get_sample_rate(soapysdr_rx, channels.front()), rate, 1.0);
  }
  // A receive window of one capture at about 2 MS/s.
  void window_at(double center_hz) { write_all({{Id{"sweep.center"}, Value{center_hz}}, {Id{"sweep.span"}, Value{span_for_rate(2e6)}}}); }

  bool switched_on = false;
};

TEST_F(LimeTransmit, TheOutputSwitchesOnAndOffAndTheChipFollows) {
  EXPECT_FALSE(output_is_on());
  switch_on({{Id{"generator.frequency"}, Value{433e6}}, {Id{"generator.gain.pad"}, Value{20.0}}, {Id{"generator.gain.iamp"}, Value{0.0}}});
  EXPECT_NEAR(chip->get_gain(soapysdr_tx, 0, "PAD"), 20.0, 0.1);
  EXPECT_NEAR(chip->get_gain(soapysdr_tx, 0, "IAMP"), 0.0, 0.1);
  EXPECT_NEAR(chip->get_frequency(soapysdr_tx, 0), 433e6 - 100e3, 100);
  std::this_thread::sleep_for(1s); // transmitting alone: no receive stream was ever set up
  expect_no_fault();
  std::println("[lime tx] alone for 1 s: {} underruns", underruns());
  EXPECT_EQ(underruns(), 0);
  {
    window_at(100e6);
    TestTone const tone(*chip);
    expect_tones({0}); // the receiver starts under the running output
  }
  expect_no_fault();
  write_all({{Id{"generator.output"}, Value{false}}});
  EXPECT_FALSE(output_is_on());
  expect_tx_muted(*chip);
}

TEST_F(LimeTransmit, EveryControlReadsBackWhileTheOutputIsOn) {
  window_at(100e6);
  (void)trace();
  switch_on();
  Schema const schema = dev().schema();
  auto const set = [&](char const *id, Value value) {
    SCOPED_TRACE(id);
    check_setting(dev(), progress, Id{id}, std::move(value));
    expect_no_fault();
  };
  for(double const carrier : {1e6, 30e6, 100.1e6, 433e6, 1.2e9, 2.4e9, 3.8e9}) {
    set("generator.frequency", Value{carrier});
  }
  set("generator.offset", Value{-200e3});
  set("generator.digital_level", Value{-20.0});
  for(char const *const waveform : {"am", "fm", "two_tone", "cw"}) {
    set("generator.waveform", Value{std::string{waveform}});
  }
  set("generator.mod_rate", Value{5e3});
  set("generator.depth", Value{80.0});
  set("generator.deviation", Value{25e3});
  set("generator.spacing", Value{40e3});
  // the whole range of both gain elements, between their steps too
  for(char const *const id : {"generator.gain.pad", "generator.gain.iamp"}) {
    Span const span = span_of(schema, id);
    for(int step = 0; span.min + (0.85 * step) < span.max; ++step) {
      set(id, Value{span.min + (0.85 * step)});
    }
    set(id, Value{span.max});
  }
  Parameter const *const antenna = find_param(schema, "generator.antenna");
  ASSERT_NE(antenna, nullptr);
  for(Choice const &choice : antenna->choices) {
    set("generator.antenna", Value{choice.id});
  }
  for(double const bandwidth : {5e6, 20e6, 45e6, 60e6, 130e6, 1e6}) {
    set("generator.bandwidth", Value{bandwidth});
    EXPECT_GE(number("generator.bandwidth"), 5e6);
  }
  Frame const frame = trace(); // the receiver still delivers
  EXPECT_FALSE(frame.channels.empty());
  expect_no_fault();
}

// The chip's receiver takes the transmitter's synthesizer while both LOs are equal: moving the transmitter away must
// not leave the receiver on the LO it had before.
TEST_F(LimeTransmit, TheReceiverKeepsItsLoWhileTheTransmitterMoves) {
  window_at(900e6);
  (void)trace();
  // the LO the window asks for, to the hertz: only then does the chip take one synthesizer for both
  double const shared_lo = number("sweep.start") - lo_guard_hz;
  window_at(600e6);
  (void)trace();
  switch_on({{Id{"generator.frequency"}, Value{shared_lo + 100e3}}});
  window_at(900e6); // the receiver comes to the transmitter's LO
  ASSERT_NEAR(number("rf.frequency"), shared_lo, 100);
  EXPECT_NEAR(chip->get_frequency(soapysdr_rx, 0), shared_lo, 100);
  write_all({{Id{"generator.frequency"}, Value{1.3e9}}});
  EXPECT_NEAR(chip->get_frequency(soapysdr_rx, 0), shared_lo, 100) << "the receiver is not where it reads";
  EXPECT_NEAR(chip->get_frequency(soapysdr_tx, 0), 1.3e9 - 100e3, 100);
  write_all({{Id{"generator.output"}, Value{false}}});
  switch_on({{Id{"generator.frequency"}, Value{700e6}}});
  EXPECT_NEAR(chip->get_frequency(soapysdr_rx, 0), shared_lo, 100);
}

TEST_F(LimeTransmit, ReceivingKeepsItsRateAndItsSignalWhileTransmitting) {
  window_at(100e6);
  TestTone const tone(*chip);
  expect_tones({0});
  switch_on(); // under a running receiver
  expect_tones({0});
  CountingSink sink;
  sink.skip_first(1s);
  sink.deadline(std::chrono::steady_clock::now() + 11s);
  auto const result = dev().acquire(sink); // ends idle: the next one restarts the receiver under the transmitter
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  double const rate = number("rf.sample_rate");
  double const received = static_cast<double>(sink.iq_samples()) / sink.counted_seconds();
  std::println("[lime tx duplex] rate {:.0f}, received {:.0f} S/s, {} gaps, {} underruns", rate, received, sink.gaps(), underruns());
  EXPECT_NEAR(received, rate, rate * 0.02);
  EXPECT_EQ(underruns(), 0);
  write_all({{Id{"sweep.span"}, Value{span_for_rate(4e6)}}}); // a rate change with the output on
  expect_tones({0});
  expect_no_fault();
  write_all({{Id{"generator.output"}, Value{false}}});
  expect_tones({0});
}

// SoapyLMS7 crashes on a TX stream set up under the two-channel receiver, and mixes the channels of a receiver set up
// under a running transmitter until the streams restart.
TEST_F(LimeTransmit, TheTwoChannelReceiverAndTheOutputSwitchInEitherOrder) {
  window_at(100e6);
  TestTone const first(*chip, 0, "8");
  TestTone const second(*chip, 1, "4");
  write_all({{Id{"receiver"}, Value{std::string{"both"}}}});
  expect_tones({0, 1});
  switch_on(); // under the running two-channel receiver
  expect_tones({0, 1});
  write_all({{Id{"receiver"}, Value{std::string{"rx1"}}}}); // rebuilds under the running output
  expect_tones({0});
  expect_no_fault();
  write_all({{Id{"receiver"}, Value{std::string{"rx2"}}}});
  expect_tones({1});
  expect_no_fault();
  write_all({{Id{"receiver"}, Value{std::string{"both"}}}});
  expect_tones({0, 1});
  expect_no_fault();
  write_all({{Id{"sweep.span"}, Value{span_for_rate(4e6)}}});
  expect_tones({0, 1});
  write_all({{Id{"generator.output"}, Value{false}}});
  expect_tones({0, 1});
  switch_on();
  expect_tones({0, 1});
}

// SoapyLMS7 re-applies the transmitter's last rate on an oversampling write, after the output is off too.
TEST_F(LimeTransmit, AnOversamplingWriteKeepsTheReceiversRate) {
  window_at(100e6);
  TestTone const tone(*chip);
  (void)trace();
  switch_on();
  write_all({{Id{"generator.output"}, Value{false}}});
  write_all({{Id{"sweep.span"}, Value{span_for_rate(8e6)}}});
  write_all({{Id{"rf.oversampling"}, Value{std::int64_t{8}}}});
  expect_tones({0});
  switch_on();
  write_all({{Id{"rf.oversampling"}, Value{std::int64_t{4}}}});
  expect_tones({0});
  expect_no_fault();
  write_all({{Id{"rf.oversampling"}, Value{std::int64_t{0}}}});
}

// A second handle keeps the driver open over the close, so the chip's TX state is read as the close left it.
TEST_F(LimeTransmit, TheOutputIsOffAfterCloseWhileReceiving) {
  auto held = make_soapy_sdr("lime", serial.empty() ? std::nullopt : std::optional<std::string>{serial});
  ASSERT_TRUE(held.has_value()) << held.error().message;
  window_at(100e6);
  write_all({{Id{"receiver"}, Value{std::string{"both"}}}});
  (void)trace();
  switch_on({{Id{"generator.gain.pad"}, Value{30.0}}, {Id{"generator.gain.iamp"}, Value{0.0}}});
  (void)trace();
  ASSERT_NEAR((*held)->get_gain(soapysdr_tx, 0, "PAD"), 30.0, 0.1);
  device.reset();
  expect_tx_muted(**held);
}

class PlutoTransmit : public PlutoHardware {
protected:
  void SetUp() override {
    if(!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    if(!loopback_fitted()) {
      GTEST_SKIP() << "RFBENCH_RF_SETUP does not name libresdr_loopback_<dB>db (TX1A through at least 20 dB into RX1A)";
    }
    PlutoHardware::SetUp(); // finds the unit on this transport
    if(IsSkipped()) {
      return;
    }
    reopen();
  }
  // The output is switched off and seen off, also after a failure.
  void TearDown() override {
    if(device != nullptr && chip != nullptr) {
      (void)dev().write({{Id{"generator.output"}, Value{false}}}, progress); // NOLINT(bugprone-unused-return-value): nothing to report it to
      EXPECT_FALSE(output_is_on());
      // A test that never switched on leaves the gain as it found it.
      if(switched_on) {
        EXPECT_DOUBLE_EQ(chip_gain(), 0.0) << "the TX attenuation is not the highest after the test";
      }
    }
    PlutoHardware::TearDown();
    chip = nullptr;
  }

  // The device opened again, keeping hold of its Soapy to read the chip's TX state back.
  void reopen() {
    device.reset();
    chip = nullptr;
    auto sdr = make_soapy_sdr("plutosdr", std::nullopt, std::optional<std::string>{uri});
    ASSERT_TRUE(sdr.has_value()) << sdr.error().message;
    Soapy *const held = sdr->get();
    auto opened = open_soapy(std::move(*sdr), host, progress, clock, "CF32", "plutosdr");
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    chip = held;
    device = std::move(*opened);
  }
  double chip_gain() { return chip->get_gain(soapysdr_tx, 0, "PGA"); }
  bool output_is_on() {
    auto const back = dev().read(std::vector<Id>{"generator.output"}, progress);
    return back.has_value() && std::get<bool>(*find(*back, "generator.output"));
  }
  // A narrow window around the carrier that leaves the TX LO, 100 kHz below it, outside.
  void look_at_the_carrier() {
    written({{Id{"sweep.center"}, Value{carrier_hz}},
             {Id{"sweep.span"}, Value{150e3}},
             {Id{"rbw"}, Value{1e3}},
             {Id{"trace.window"}, Value{std::string{"blackman_harris"}}},
             {Id{"gain"}, Value{40.0}}});
  }
  // The attenuation is written and read back while no stream runs; only then does the output go on.
  void switch_on(double gain_db, Values more = {}) {
    ASSERT_LE(gain_db, tx_gain_limit_db);
    ASSERT_FALSE(output_is_on());
    ASSERT_TRUE(chip->set_gain(soapysdr_tx, 0, "PGA", gain_db).has_value());
    ASSERT_LE(chip_gain(), tx_gain_limit_db) << "the TX attenuation did not take";
    switched_on = true;
    more.emplace_back(Id{"generator.frequency"}, Value{carrier_hz});
    more.emplace_back(Id{"generator.gain.pga"}, Value{gain_db});
    more.emplace_back(Id{"generator.output"}, Value{true});
    auto const report = written(more);
    for(WriteResult const &result : report.results) {
      ASSERT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
    }
    ASSERT_LE(chip_gain(), tx_gain_limit_db);
  }
  // The eighth trace from here: the driver reports no stream time, so the blocks it still holds are read through.
  Frame trace() {
    CountingSink sink;
    sink.stop_after_trace_frames(8);
    sink.deadline(std::chrono::steady_clock::now() + 30s);
    auto const result = dev().acquire(sink);
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
    EXPECT_TRUE(sink.last_trace().has_value()) << "no trace frame arrived";
    return sink.last_trace().value_or(Frame{});
  }

  Soapy *chip = nullptr; // owned by the device
  bool switched_on = false;
};

INSTANTIATE_TEST_SUITE_P(Pluto, PlutoTransmit, testing::Values("usb", "ip"));

TEST_P(PlutoTransmit, ATonePresentOnlyWhileTheOutputIsOnFollowsTheGain) {
  look_at_the_carrier();
  double const floor_db = level_at(trace(), carrier_hz);
  switch_on(tx_gain_db);
  Frame const with_tone = trace();
  double const level_db = level_at(with_tone, carrier_hz);
  EXPECT_FALSE(with_tone.overload) << "the receiver clips";
  ASSERT_GT(level_db, floor_db + 30) << "no tone at the set frequency";
  EXPECT_NEAR(peak_of(with_tone).hz, carrier_hz, 2e3);
  auto const step = written({{Id{"generator.gain.pga"}, Value{tx_gain_db + 10}}});
  ASSERT_EQ(step.results.front().outcome, Outcome::applied) << step.results.front().message;
  EXPECT_DOUBLE_EQ(chip_gain(), tx_gain_db + 10);
  Frame const louder = trace();
  double const louder_db = level_at(louder, carrier_hz);
  EXPECT_FALSE(louder.overload);
  EXPECT_NEAR(louder_db - level_db, 10.0, 1.5);
  written({{Id{"generator.output"}, Value{false}}});
  EXPECT_DOUBLE_EQ(chip_gain(), 0.0);
  double const after_db = level_at(trace(), carrier_hz);
  std::println("[tx tone {}] off {:.1f} dBFS, on {:.1f} dBFS, +10 dB {:.1f} dBFS, off again {:.1f} dBFS", GetParam(), floor_db, level_db, louder_db,
               after_db);
  EXPECT_LT(after_db, floor_db + 10);
}

TEST_P(PlutoTransmit, AmSidebandsStandAtTheRateAndTheDepth) {
  look_at_the_carrier();
  switch_on(tx_gain_db,
            {{Id{"generator.waveform"}, Value{std::string{"am"}}}, {Id{"generator.mod_rate"}, Value{10e3}}, {Id{"generator.depth"}, Value{50.0}}});
  Frame const frame = trace();
  double const carrier = level_at(frame, carrier_hz);
  double const lower = level_at(frame, carrier_hz - 10e3);
  double const upper = level_at(frame, carrier_hz + 10e3);
  std::println("[tx am {}] carrier {:.1f} dBFS, sidebands {:.1f} and {:.1f} dBFS", GetParam(), carrier, lower, upper);
  double const expected_db = 20 * std::log10(0.5 / 2); // half the depth, against the carrier
  EXPECT_NEAR(lower - carrier, expected_db, 1.5);
  EXPECT_NEAR(upper - carrier, expected_db, 1.5);
  EXPECT_LT(level_at(frame, carrier_hz + 5e3), lower - 20);
}

TEST_P(PlutoTransmit, TwoTonesStandAtTheSpacing) {
  look_at_the_carrier();
  switch_on(tx_gain_db, {{Id{"generator.waveform"}, Value{std::string{"two_tone"}}}, {Id{"generator.spacing"}, Value{30e3}}});
  Frame const frame = trace();
  double const lower = level_at(frame, carrier_hz - 15e3);
  double const upper = level_at(frame, carrier_hz + 15e3);
  double const middle = level_at(frame, carrier_hz);
  std::println("[tx two tones {}] {:.1f} and {:.1f} dBFS, between them {:.1f} dBFS", GetParam(), lower, upper, middle);
  EXPECT_NEAR(lower, upper, 1.5);
  EXPECT_LT(middle, lower - 20);
}

// Receive and transmit at once: the receiver keeps its rate and the transmitter does not run dry.
TEST_P(PlutoTransmit, ReceivingKeepsItsRateWhileTransmitting) {
  written({{Id{"sweep.center"}, Value{carrier_hz}}, {Id{"sweep.span"}, Value{span_for_rate(2e6)}}});
  switch_on(0); // the weakest output: only the data path is measured
  CountingSink sink;
  sink.skip_first(1s);
  sink.deadline(std::chrono::steady_clock::now() + 11s);
  auto const result = dev().acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  auto const back = dev().read(std::vector<Id>{"generator.underruns", "rf.sample_rate"}, progress);
  ASSERT_TRUE(back.has_value());
  double const rate = real(*back, "rf.sample_rate");
  auto const underruns = std::get<std::int64_t>(*find(*back, "generator.underruns"));
  double const received = static_cast<double>(sink.iq_samples()) / sink.counted_seconds();
  std::println("[tx duplex {}] rate {:.0f}, received {:.0f} S/s, {} underruns", GetParam(), rate, received, underruns);
  EXPECT_NEAR(received, rate, rate * 0.02);
  EXPECT_EQ(underruns, 0);
  EXPECT_TRUE(output_is_on());
}

TEST_P(PlutoTransmit, TheZeroSpanAtTheToneAgreesWithTheSpectrumPeak) {
  look_at_the_carrier();
  switch_on(tx_gain_db);
  Frame const spectrum = trace();
  double const peak_db = peak_of(spectrum).level;
  written({{Id{"sweep.center"}, Value{peak_of(spectrum).hz}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.2}}});
  Frame const zero = trace();
  EXPECT_EQ(zero.x.unit, "s");
  ASSERT_FALSE(zero.channels.empty());
  auto const *levels = std::get_if<std::vector<float>>(&zero.channels[0].data);
  ASSERT_NE(levels, nullptr);
  ASSERT_FALSE(levels->empty());
  std::vector<float> sorted = *levels;
  std::ranges::sort(sorted);
  double const median_db = sorted[sorted.size() / 2];
  std::println("[tx zero span {}] median {:.1f} dBFS, spectrum peak {:.1f} dBFS", GetParam(), median_db, peak_db);
  EXPECT_NEAR(median_db, peak_db, 3.0);
}

// The chip's RSSI counts down from full scale: a stronger signal reads a smaller number.
TEST_P(PlutoTransmit, TheRssiMovesWithTheTone) {
  if(GetParam() != "ip") {
    GTEST_SKIP() << "rf.rssi needs the libiio context: the usb transport does not carry it";
  }
  auto const rssi = [this] {
    (void)trace();
    auto const back = dev().read(std::vector<Id>{"rf.rssi"}, progress);
    return back.has_value() ? real(*back, "rf.rssi") : std::nan("");
  };
  look_at_the_carrier();
  double const quiet = rssi();
  switch_on(tx_gain_limit_db);
  double const loud = rssi();
  std::println("[tx rssi {}] {:.1f} without, {:.1f} with the tone", GetParam(), quiet, loud);
  EXPECT_GT(quiet - loud, 10.0);
}

// The tracking generator over the loopback: two sweeps of one window agree point by point, the response stands far above
// the sweep with the output off, and the output goes off when the sweep stops. A narrow window and one of many steps.
TEST_P(PlutoTransmit, TheTrackingSweepRepeatsAndStandsAboveTheOutputOff) {
  struct Window {
    double start_hz;
    double stop_hz;
    double rbw_hz;
  };
  for(Window const window :
      {Window{.start_hz = 500e6, .stop_hz = 502e6, .rbw_hz = 10e3}, Window{.start_hz = 485e6, .stop_hz = 515e6, .rbw_hz = 30e3}}) {
    written({{Id{"sweep.start"}, Value{window.start_hz}},
             {Id{"sweep.stop"}, Value{window.stop_hz}},
             {Id{"rbw"}, Value{window.rbw_hz}},
             {Id{"sweep.points"}, Value{std::int64_t{201}}},
             {Id{"detector"}, Value{std::string{"rms"}}},
             {Id{"gain"}, Value{50.0}},
             {Id{"generator.tracking"}, Value{true}}});
    auto sweep = [this] {
      CountingSink sink;
      sink.stop_after_trace_frames(1);
      sink.leave_running(); // an idle stop would switch the tracking output off
      sink.deadline(std::chrono::steady_clock::now() + 60s);
      auto const result = dev().acquire(sink);
      EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
      EXPECT_TRUE(sink.last_trace().has_value()) << "no trace frame arrived";
      return sink.last_trace().value_or(Frame{});
    };
    auto levels = [](Frame const &frame) {
      EXPECT_EQ(frame.channels.size(), 1U);
      EXPECT_FALSE(frame.overload);
      auto const *values = frame.channels.empty() ? nullptr : std::get_if<std::vector<float>>(&frame.channels[0].data);
      return values == nullptr ? std::vector<float>{} : *values;
    };
    auto const off = levels(sweep());
    switch_on(tx_gain_limit_db);
    auto const start = std::chrono::steady_clock::now();
    auto const first = levels(sweep());
    double const sweep_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    auto const second = levels(sweep());
    ASSERT_EQ(first.size(), off.size());
    ASSERT_EQ(first.size(), second.size());
    ASSERT_FALSE(first.empty());
    double worst_db = 0;
    double least_above_db = 1000;
    for(std::size_t index = 0; index < first.size(); ++index) {
      worst_db = std::max(worst_db, std::abs(static_cast<double>(first[index] - second[index])));
      least_above_db = std::min(least_above_db, static_cast<double>(first[index] - off[index]));
    }
    std::println("[tracking {}] {:.0f} MHz span: {:.2f} s a sweep, repeats within {:.2f} dB, at least {:.1f} dB above the output off", GetParam(),
                 (window.stop_hz - window.start_hz) / 1e6, sweep_s, worst_db, least_above_db);
    EXPECT_LT(worst_db, 1.0);
    EXPECT_GT(least_above_db, 20.0);
    CountingSink idle;
    idle.stop_after_trace();
    idle.deadline(std::chrono::steady_clock::now() + 60s);
    EXPECT_TRUE(dev().acquire(idle).has_value());
    EXPECT_FALSE(output_is_on()) << "the output outlived the sweep";
    EXPECT_DOUBLE_EQ(chip_gain(), 0.0);
  }
}

// A gap in what the transmitter sends leaves part of a step without signal, and the step is captured once more; a gap
// that outlasts the second capture shows. Over 150 sweeps of a window of many steps at most one has a point far below
// what the first sweep read there.
TEST_P(PlutoTransmit, TheTrackingSweepLosesNoStepOverHundredsOfSweeps) {
  written({{Id{"sweep.start"}, Value{485e6}},
           {Id{"sweep.stop"}, Value{515e6}},
           {Id{"rbw"}, Value{30e3}},
           {Id{"sweep.points"}, Value{std::int64_t{201}}},
           {Id{"detector"}, Value{std::string{"rms"}}},
           {Id{"gain"}, Value{50.0}},
           {Id{"generator.tracking"}, Value{true}}});
  switch_on(tx_gain_limit_db);
  auto sweep = [this] {
    CountingSink sink;
    sink.stop_after_trace_frames(1);
    sink.leave_running();
    sink.deadline(std::chrono::steady_clock::now() + 60s);
    EXPECT_TRUE(dev().acquire(sink).has_value());
    auto const frame = sink.last_trace().value_or(Frame{});
    auto const *values = frame.channels.empty() ? nullptr : std::get_if<std::vector<float>>(&frame.channels[0].data);
    return values == nullptr ? std::vector<float>{} : *values;
  };
  auto const first = sweep();
  ASSERT_FALSE(first.empty());
  constexpr int sweeps = 150; // about two minutes at 0.83 s a sweep
  int lost = 0;
  auto const start = std::chrono::steady_clock::now();
  for(int count = 0; count < sweeps; ++count) {
    auto const next = sweep();
    ASSERT_EQ(next.size(), first.size());
    float fall = 0;
    for(std::size_t index = 0; index < next.size(); ++index) {
      fall = std::max(fall, first[index] - next[index]);
    }
    lost += fall > 10 ? 1 : 0;
  }
  std::println("[tracking {}] {} of {} sweeps lost a step, {:.2f} s a sweep", GetParam(), lost, sweeps,
               std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() / sweeps);
  EXPECT_LE(lost, 1);
}

// A carrier while the receiver sweeps a window of many steps: it stands at its frequency, so no step reads what the
// buffers held of the step before, and the rate stays where the transmitter gets its samples.
TEST_P(PlutoTransmit, ASteppedSweepShowsTheCarrierAtItsFrequency) {
  written({{Id{"sweep.start"}, Value{carrier_hz - 3.2e6}},
           {Id{"sweep.stop"}, Value{carrier_hz + 1.8e6}},
           {Id{"rbw"}, Value{10e3}},
           {Id{"sweep.points"}, Value{std::int64_t{32768}}},
           {Id{"gain"}, Value{40.0}}});
  switch_on(tx_gain_db);
  auto const back = dev().read(std::vector<Id>{"rf.sample_rate"}, progress);
  ASSERT_TRUE(back.has_value());
  EXPECT_LE(real(*back, "rf.sample_rate"), 2.5e6);
  for(int repeat = 0; repeat < 3; ++repeat) {
    CountingSink sink;
    sink.stop_after_trace();
    sink.deadline(std::chrono::steady_clock::now() + 60s);
    ASSERT_TRUE(dev().acquire(sink).has_value());
    ASSERT_TRUE(sink.first_trace().has_value());
    std::println("[stepped carrier {}] highest {:.1f} dBFS at {:.4f} MHz", GetParam(), peak_of(*sink.first_trace()).level,
                 peak_of(*sink.first_trace()).hz / 1e6);
    // the TX LO stands 100 kHz below the carrier: the highest point is the carrier's
    EXPECT_NEAR(peak_of(*sink.first_trace()).hz, carrier_hz, 20e3);
  }
}

TEST_P(PlutoTransmit, TheOutputIsOffAfterClose) {
  look_at_the_carrier();
  double const floor_db = level_at(trace(), carrier_hz);
  switch_on(tx_gain_db);
  ASSERT_GT(level_at(trace(), carrier_hz), floor_db + 30);
  reopen(); // the close switches off; the open writes nothing
  EXPECT_DOUBLE_EQ(chip_gain(), 0.0);
  look_at_the_carrier();
  double const after_db = level_at(trace(), carrier_hz);
  std::println("[tx close {}] floor {:.1f} dBFS, after close {:.1f} dBFS", GetParam(), floor_db, after_db);
  EXPECT_LT(after_db, floor_db + 10);
}

// The child of the next test: switches the output on, says so and waits to be killed.
TEST_P(PlutoTransmit, DISABLED_TransmitsUntilKilled) {
  look_at_the_carrier();
  switch_on(tx_gain_db);
  (void)trace();
  std::println("TRANSMITTING");
  std::fflush(stdout);              // NOLINT(cert-err33-c): nothing to report it to
  std::this_thread::sleep_for(60s); // the parent kills this process long before
}

TEST_P(PlutoTransmit, AKilledProcessLeavesNoSignal) {
  look_at_the_carrier();
  double const floor_db = level_at(trace(), carrier_hz);
  device.reset(); // the child is the only user of the unit
  chip = nullptr;

  std::array<int, 2> out{};
  ASSERT_EQ(pipe(out.data()), 0);
  posix_spawn_file_actions_t actions{};
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
  posix_spawn_file_actions_addclose(&actions, out[0]);
  std::string program = "/proc/self/exe";
  std::string const here = testing::UnitTest::GetInstance()->current_test_info()->name(); // ends in this transport's index
  std::string filter = "--gtest_filter=Pluto/PlutoTransmit.DISABLED_TransmitsUntilKilled" + here.substr(here.find('/'));
  std::string disabled = "--gtest_also_run_disabled_tests";
  std::array<char *, 4> arguments{program.data(), filter.data(), disabled.data(), nullptr};
  pid_t child = 0;
  int const spawned = posix_spawn(&child, program.c_str(), &actions, nullptr, arguments.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  close(out[1]);
  ASSERT_EQ(spawned, 0);
  std::string said;
  std::array<char, 512> chunk{};
  bool transmitting = false;
  auto const until = std::chrono::steady_clock::now() + 30s;
  while(!transmitting && std::chrono::steady_clock::now() < until) {
    pollfd waiting{.fd = out[0], .events = POLLIN, .revents = 0};
    if(poll(&waiting, 1, 500) <= 0) {
      continue;
    }
    auto const count = read(out[0], chunk.data(), chunk.size());
    if(count <= 0) {
      break;
    }
    said.append(chunk.data(), static_cast<std::size_t>(count));
    transmitting = said.find("TRANSMITTING") != std::string::npos;
  }
  kill(child, SIGKILL);
  int status = 0;
  waitpid(child, &status, 0);
  close(out[0]);

  reopen();
  ASSERT_NE(chip, nullptr);
  double const left_gain = chip_gain();
  look_at_the_carrier();
  double const after_db = level_at(trace(), carrier_hz);
  std::println("[tx kill {}] floor {:.1f} dBFS, after the kill {:.1f} dBFS; after the open the chip holds TX gain {:.0f} dB", GetParam(), floor_db,
               after_db, left_gain);
  EXPECT_DOUBLE_EQ(left_gain, 0.0) << "the open did not switch off what the killed process left";
  EXPECT_TRUE(transmitting) << "the child did not transmit: " << said;
  EXPECT_LT(after_db, floor_db + 10) << "the signal stayed on after the process was killed";
}

} // namespace
