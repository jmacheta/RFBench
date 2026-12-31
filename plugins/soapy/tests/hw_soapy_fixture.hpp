#pragma once

// LimeSDR-USB: inputs terminated, nothing cabled to the TX ports. LibreSDR (label hardware_rf): TX1A into RX1A, only when
// RFBENCH_RF_SETUP names libresdr_loopback_<dB>db with dB at least 20.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <poll.h>
#include <print>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/plugins/soapy/soapy_device.hpp"
#include "rfbench/test_support/hw_tiers.hpp"

namespace hw_soapy_test {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::soapy;
using namespace std::chrono_literals;
using SteadyTime = std::chrono::steady_clock::time_point;
using std::views::iota;

// A variant also skips when the open fails: the module caches enumeration results, so a listed device may be gone.

class QuietHost final : public Host {
public:
  void log([[maybe_unused]] Level level, [[maybe_unused]] std::string text) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

// Keeps no iq frames: at tens of MS/s they are large.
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
      // each block starts where the previous one ended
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
    } else if(frame.stream == "trace" && !frame.swept.has_value()) { // not a part of a stepped sweep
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
  void stop_after_trace_frames(std::size_t wanted) {
    trace_frame_limit = wanted;
    hold_last_trace = true;
  }
  void keep_first_and_last() {
    hold_first_trace = true;
    hold_last_trace = true;
  }
  // The frame limit ends the run with a pause, as a write does: the hardware stream keeps running.
  void leave_running() { limit_reason = StopReason::pause; }
  // 0: no check.
  void expect_iq_channels(std::size_t wanted) { iq_channels = wanted; }
  [[nodiscard]] std::size_t iq_channel_violations() const { return iq_channel_violation_count; }
  // For the rate: the driver's buffers hold older blocks then.
  void skip_first(std::chrono::milliseconds delay) { skip = delay; }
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
  // The DC component: the centre bin of the LO.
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
  std::size_t iq_channels = 0; // 0: no check
  std::size_t iq_channel_violation_count = 0;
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

  [[nodiscard]] bool wait_for_frames(std::size_t wanted, std::chrono::milliseconds timeout) {
    std::unique_lock lock{mutex};
    return condition.wait_for(lock, timeout, [this, wanted] { return frames >= wanted; });
  }

  std::mutex mutex;
  std::condition_variable condition;
  std::size_t frames = 0;
};

inline Value const *find(Values const &values, std::string_view id) {
  for(auto const &[value_id, value] : values) {
    if(value_id == id) {
      return &value;
    }
  }
  return nullptr;
}

inline double real(Values const &values, std::string_view id) {
  auto const *value = find(values, id);
  return value != nullptr && std::holds_alternative<double>(*value) ? std::get<double>(*value) : std::nan("");
}

inline Parameter const *find_param(Schema const &schema, std::string_view id) {
  auto const it = std::ranges::find_if(schema.parameters, [&](Parameter const &param) { return param.id == id; });
  return it == schema.parameters.end() ? nullptr : &*it;
}

// {0, 0} when it has none.
struct Span {
  double min = 0;
  double max = 0;
};
inline Span span_of(Schema const &schema, std::string_view id) {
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

inline double fit(double wanted, Span const &span) {
  if(span.min >= span.max) {
    return wanted;
  }
  return std::clamp(wanted, span.min, span.max);
}

inline double const least_lo_distance_hz = 150e3; // 8 bins of the FFT come on top

// span + guard = 0.8 · rate / 2
inline double span_for_rate(double rate) { return (rate * 0.8 / 2) - least_lo_distance_hz - (8 * 10e3); }

inline std::string first_choice(Schema const &schema, std::string_view id) {
  auto const *param = find_param(schema, id);
  return (param != nullptr && !param->choices.empty()) ? param->choices.front().id : std::string{};
}

// Compares the 25th-percentile levels just below and just above each seam: a low percentile ignores stations, and a slow
// feature such as an antenna null moves both sides together.
inline void expect_seams_continuous(std::vector<float> const &magnitude, std::size_t n_steps, double tolerance_db) {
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

// The read-back must carry the value the write reported.
inline void check_setting(Device &device, rfbench::device::SilentProgress &progress, Id const &id, Value value) {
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

// Restores the settings when the test leaves, in the order given: the rate and bandwidth writes turn their autos off, so
// the autos come last.
class StartState {
public:
  StartState(Device &device, rfbench::device::SilentProgress &progress, std::vector<Id> const &ids) : device_(&device), progress_(&progress) {
    // A batched read fails whole on the first unknown id, and the LibreSDR lacks some of the rows.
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
  rfbench::device::SilentProgress *progress_;
  Values saved_;
};

inline void expect_trace_frame(Device &device, rfbench::device::SilentProgress &progress) {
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
  // The device's destructor closes the stream and switches the output off.
  void TearDown() override {
    device.reset();
    runner.reset();
  }

  void open() {
    auto sdr = make_soapy_sdr("lime", serial.empty() ? std::map<std::string, std::string>{} : std::map<std::string, std::string>{{"serial", serial}});
    ASSERT_TRUE(sdr.has_value()) << sdr.error().message;
    chip = sdr->get();
    // The driver name selects the maximum safe input level and the offer of both receivers.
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
  rfbench::device::SilentProgress progress;
  SteadyClock clock;
  std::unique_ptr<Device> device;
  std::unique_ptr<DeviceRunner> runner;
  Soapy *chip = nullptr; // owned by the device: for the chip settings the plugin does not offer
};

// The LMS7002M's RX test signal in place of one channel's ADC samples: a tone an eighth of the rate above the LO, near full scale.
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

struct Peak {
  double level = 0;
  double hz = 0;
};
inline Peak peak_of(Frame const &frame, std::size_t channel = 0) {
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

inline std::optional<Frame> one_trace(Device &device) {
  CountingSink sink;
  sink.stop_after_trace();
  sink.deadline(std::chrono::steady_clock::now() + 30s);
  auto const result = device.acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  EXPECT_TRUE(sink.first_trace().has_value()) << "no trace frame arrived";
  return sink.first_trace();
}

// The median.
inline double floor_of(Frame const &frame, std::size_t channel) {
  auto levels = std::get<std::vector<float>>(frame.channels.at(channel).data);
  std::ranges::sort(levels);
  return levels[levels.size() / 2];
}

class PlutoHardware : public testing::TestWithParam<std::string> {
protected:
  void SetUp() override {
    if(!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    std::string const prefix = GetParam() + ":";
    // The first plutosdr enumeration in the process takes about 1.6 s; the module caches its results.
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
    // The device holds the driver's clock, so the driver must outlive it.
    driver = std::make_unique<SoapyDriver>();
    auto opened = driver->open("soapy:driver=plutosdr,uri=" + uri, host, progress);
    if(!opened.has_value()) {
      GTEST_SKIP() << "cannot open the LibreSDR at " << uri << ": " << opened.error().message;
    }
    device = std::move(*opened);
  }
  // These tests never switch the output on.
  void TearDown() override {
    device.reset();
    runner.reset();
    driver.reset(); // the device holds the driver's clock; it goes last
  }

  // False and open_error on failure: an ASSERT here would only leave device null.
  [[nodiscard]] bool open_on_format(std::string const &format) {
    auto sdr = make_soapy_sdr("plutosdr", {{"uri", uri}});
    if(!sdr.has_value()) {
      open_error = sdr.error().message;
      return false;
    }
    auto opened = open_soapy(std::move(*sdr), host, progress, clock, format, "plutosdr");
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
  rfbench::device::SilentProgress progress;
  SteadyClock clock;
  std::unique_ptr<SoapyDriver> driver;
  std::unique_ptr<Device> device;
  std::unique_ptr<DeviceRunner> runner;
};

} // namespace hw_soapy_test
