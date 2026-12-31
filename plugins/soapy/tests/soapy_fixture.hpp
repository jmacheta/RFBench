#pragma once

// What the receiver and generator tests share.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "fake_soapy.hpp"

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/plugins/soapy/soapy_device.hpp"

namespace soapy_test {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::soapy;
using namespace std::chrono_literals;
using SteadyTime = std::chrono::steady_clock::time_point;
namespace fake = rfbench::plugins::soapy::fake;

// At 61 MS/s and RBW 10 kHz one capture holds 0.8 · 61 MHz / 2 − 230 kHz = 24.17 MHz. A step's LO sits 6 MHz below its
// sub-window, so a step is 18.4 MHz wide, and 3.5 captures (84.595 MHz) take 5 steps.

// stop_requested follows a script.
class Probe final : public Sink {
public:
  void report(double fraction, std::string_view note) override {
    std::scoped_lock const lock{mutex};
    reports.emplace_back(fraction, std::string{note});
    if(on_report) {
      on_report();
    }
  }
  void busy_until([[maybe_unused]] SteadyTime until, [[maybe_unused]] std::string_view note) override {}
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
    (frame.swept.has_value() ? running : recorded_frames).push_back(std::move(frame));
  }
  void changed(Values values, std::uint64_t sequence) override {
    std::scoped_lock const lock{mutex};
    changed_values.push_back(std::move(values));
    changed_seq.push_back(sequence);
  }
  void schema_changed() override {}
  [[nodiscard]] std::vector<Values> changed_reports() const {
    std::scoped_lock const lock{mutex};
    return changed_values;
  }
  [[nodiscard]] std::vector<std::uint64_t> changed_sequences() const {
    std::scoped_lock const lock{mutex};
    return changed_seq;
  }

  std::function<void()> on_report;
  std::vector<Frame> running; // the frames of sweeps that had not ended

  void pause_after_frames(std::size_t wanted) {
    std::scoped_lock const lock{mutex};
    stop_script = [this, wanted] { return recorded_frames.size() >= wanted ? StopReason::pause : StopReason::none; };
  }
  // The trace stream runs at its own pace, so the frame count does not tell.
  void pause_after_trace_frames(std::size_t wanted) {
    std::scoped_lock const lock{mutex};
    stop_script = [this, wanted] { return trace_frames() >= wanted ? StopReason::pause : StopReason::none; };
  }
  void idle_after_frames(std::size_t wanted) {
    std::scoped_lock const lock{mutex};
    stop_script = [this, wanted] { return recorded_frames.size() >= wanted ? StopReason::idle : StopReason::none; };
  }
  void idle_after_iq_frames(std::size_t wanted) {
    std::scoped_lock const lock{mutex};
    stop_script = [this, wanted] { return iq_frames() >= wanted ? StopReason::idle : StopReason::none; };
  }
  // As a queued write interrupts a run mid-sweep: the runner reports it as pause.
  void stop_after_reads(std::size_t wanted, StopReason reason) {
    std::scoped_lock const lock{mutex};
    stop_script = [wanted, reason] {
      return std::cmp_greater_equal(static_cast<std::size_t>(fake::fake().read_count), wanted) ? reason : StopReason::none;
    };
  }
  void clear() {
    std::scoped_lock const lock{mutex};
    recorded_frames.clear();
    running.clear();
    stop_script = nullptr;
  }
  void clear_stop() {
    std::scoped_lock const lock{mutex};
    stop_script = nullptr;
  }
  [[nodiscard]] std::vector<Frame> frames() const {
    std::scoped_lock const lock{mutex};
    return recorded_frames;
  }
  [[nodiscard]] std::size_t iq_frames() const {
    std::scoped_lock const lock{mutex};
    return static_cast<std::size_t>(std::ranges::count_if(recorded_frames, [](Frame const &frame) { return frame.stream == "iq"; }));
  }
  [[nodiscard]] std::size_t trace_frames() const {
    std::scoped_lock const lock{mutex};
    return static_cast<std::size_t>(std::ranges::count_if(recorded_frames, [](Frame const &frame) { return frame.stream == "trace"; }));
  }
  [[nodiscard]] std::vector<float> last_trace_points() const {
    std::scoped_lock const lock{mutex};
    for(Frame const &frame : std::ranges::reverse_view(recorded_frames)) {
      if(frame.stream == "trace") {
        if(auto const *magnitude = std::get_if<std::vector<float>>(&frame.channels[0].data); magnitude != nullptr) {
          return *magnitude;
        }
      }
    }
    return {};
  }
  [[nodiscard]] std::vector<double> reported_fractions() const {
    std::scoped_lock const lock{mutex};
    std::vector<double> out;
    out.reserve(reports.size());
    for(auto const &[fraction, note] : reports) {
      out.push_back(fraction);
    }
    return out;
  }

private:
  mutable std::mutex mutex;
  std::function<StopReason()> stop_script;
  std::vector<Frame> recorded_frames;
  std::vector<std::pair<double, std::string>> reports;
  std::vector<Values> changed_values;
  std::vector<std::uint64_t> changed_seq;
};

class QuietHost final : public Host {
public:
  std::vector<std::string> warnings;
  void log(Level level, std::string message) override {
    if(level == Level::warning) {
      warnings.push_back(std::move(message));
    }
  }
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

class RunnerRecorder final : public RunnerEvents {
public:
  void schema([[maybe_unused]] Schema schema, [[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t sequence) override {}
  void values([[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t sequence) override {}
  void frame([[maybe_unused]] std::shared_ptr<Frame const> received) override {}
  void busy([[maybe_unused]] std::optional<SteadyTime> until, [[maybe_unused]] std::string note) override {}
  void unresponsive([[maybe_unused]] std::optional<SteadyTime> since) override {}
  void progress([[maybe_unused]] OperationId id, [[maybe_unused]] double fraction, [[maybe_unused]] std::string note) override {}
  void closed([[maybe_unused]] std::optional<Error> error) override {}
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

inline Frame const *find_trace(std::vector<Frame> const &frames) {
  for(Frame const &frame : frames) {
    if(frame.stream == "trace") {
      return &frame;
    }
  }
  return nullptr;
}

// The crop of the trace frame of a written window: the first and last FFT bin index whose centre lies inside [start,
// stop], computed from the read-back LO, rate and FFT size.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the doubles are the LO, the rate and the window edges; every call names them
inline std::pair<long, long> crop_bins(double lo_hz, double rate, std::int64_t fft_size, double start, double stop) {
  double const bin_hz = rate / static_cast<double>(fft_size);
  double const bin0 = lo_hz - (rate / 2);
  double const last_index = static_cast<double>(fft_size) - 1;
  long const first = static_cast<long>(std::clamp(std::ceil((start - bin0) / bin_hz), 0.0, last_index));
  long const last = static_cast<long>(std::clamp(std::floor((stop - bin0) / bin_hz), 0.0, last_index));
  return {first, last};
}

// The per-step crop of each sub-window, the LO at sub_start − guard, summed: a gap or an overlap at a seam changes it.
inline std::size_t expected_stepped_points(double start, double span, std::size_t n_steps, double rate, std::int64_t fft_size, double guard) {
  std::size_t total = 0;
  for(std::size_t const step : std::views::iota(std::size_t{0}, n_steps)) {
    double const sub_start = start + (span * static_cast<double>(step) / static_cast<double>(n_steps));
    double const sub_stop = start + (span * static_cast<double>(step + 1) / static_cast<double>(n_steps));
    auto const [first, last] = crop_bins(sub_start - guard, rate, fft_size, sub_start, sub_stop);
    total += last >= first ? static_cast<std::size_t>(last - first + 1) : 1U;
  }
  return total;
}

// The bin centre nearest the center; the fft-shift puts the fake's bin b at index (b + fft_size/2) mod fft_size.
inline std::int64_t zero_span_tone_bin(double lo_hz, double rate, std::int64_t fft_size, double center_hz) {
  double const bin_hz = rate / static_cast<double>(fft_size);
  double const post = std::clamp(static_cast<double>(std::lround((center_hz - (lo_hz - rate / 2)) / bin_hz)), 0.0, static_cast<double>(fft_size - 1));
  auto const index = static_cast<std::int64_t>(post);
  return ((index - fft_size / 2) % fft_size + fft_size) % fft_size;
}

// An acquire of another thread is in its read.
inline void wait_for_a_read() {
  for(;;) {
    {
      std::scoped_lock const lock{fake::fake().mutex};
      if(fake::fake().read_count > 0) {
        return;
      }
    }
    std::this_thread::sleep_for(1ms);
  }
}

class Soapy : public testing::Test {
protected:
  void SetUp() override {
    fake::fake().reset();
    fake::pluto_enumerated().clear();
  }
  void TearDown() override {
    device.reset();
    fake::fake().release_reads();
    fake::fake().reset();
  }

  Device &open(std::string const &driver = "lime") {
    auto opened = open_soapy(fake::make(), host, probe, clock, "CF32", driver);
    EXPECT_TRUE(opened.has_value()) << (opened.has_value() ? "" : opened.error().message);
    device = std::move(*opened);
    return *device;
  }
  // One bin per tone: the tests that count bins.
  Device &open_with_rectangle(std::string const &driver = "lime") {
    Device &opened = open(driver);
    (void)written({{Id{"trace.window"}, Value{"rectangle"}}});
    return opened;
  }
  Device &dev() { return *device; }
  Result<WriteReport> write(Values const &changes) { return dev().write(changes, probe); }
  WriteReport written(Values const &changes) {
    auto report = write(changes);
    EXPECT_TRUE(report.has_value()) << (report.has_value() ? "" : report.error().message);
    return report.has_value() ? *report : WriteReport{};
  }
  Values values(std::vector<Id> ids = {}) {
    auto out = dev().read(ids, probe);
    EXPECT_TRUE(out.has_value()) << (out.has_value() ? "" : out.error().message);
    return out.has_value() ? *out : Values{};
  }
  // `frames` more in total
  void acquire_until(std::size_t frames) {
    probe.pause_after_frames(frames);
    auto result = dev().acquire(probe);
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  }
  // in total
  void acquire_trace_until(std::size_t traces) {
    probe.pause_after_trace_frames(traces);
    auto result = dev().acquire(probe);
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  }
  // Idle deactivates the stream.
  void acquire_until_idle(std::size_t frames) {
    probe.idle_after_frames(frames);
    auto result = dev().acquire(probe);
    EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  }

  SteadyClock clock;
  // A fixture member, so that it outlives the device after a failed assertion.
  ManualClock poll_clock;
  QuietHost host;
  Probe probe;
  std::unique_ptr<Device> device;
};

class Generator : public Soapy {
protected:
  // The TX gain holds a leftover high value.
  Device &open_pluto() {
    fake::fake().set_pluto();
    Device &opened = open("plutosdr");
    fake::fake().clear_calls(); // the open's switch-off has its own test
    return opened;
  }
  WriteResult output(bool wanted) {
    auto const report = written({{Id{"generator.output"}, Value{wanted}}});
    return report.results.empty() ? WriteResult{.id = "", .outcome = Outcome::rejected, .value = {}, .message = "no result"} : report.results.front();
  }
  bool output_is_on() {
    auto const back = values({Id{"generator.output"}});
    auto const *flag = std::get_if<bool>(find(back, "generator.output"));
    return flag != nullptr && *flag;
  }
  static double tx_gain() { return fake::fake().tx_gains.at("PGA"); }
  // No stream left, the gain lowest.
  static void expect_off_on_the_device() {
    EXPECT_FALSE(fake::fake().tx_stream_open);
    EXPECT_FALSE(fake::fake().tx_stream_active);
    EXPECT_DOUBLE_EQ(tx_gain(), 0.0);
  }
  static bool wait_for(std::function<bool()> const &done) {
    for(int step = 0; step < 4000 && !done(); ++step) {
      std::this_thread::sleep_for(1ms);
    }
    return done();
  }
  static std::vector<std::complex<float>> next_samples(std::size_t count) {
    {
      std::scoped_lock const lock{fake::fake().mutex};
      fake::fake().tx_samples.clear();
    }
    EXPECT_TRUE(wait_for([count] {
      std::scoped_lock const lock{fake::fake().mutex};
      return fake::fake().tx_samples.size() >= count;
    }));
    std::scoped_lock const lock{fake::fake().mutex};
    return {fake::fake().tx_samples.begin(), fake::fake().tx_samples.begin() + static_cast<long>(std::min(count, fake::fake().tx_samples.size()))};
  }
  static double amplitude_at(std::vector<std::complex<float>> const &samples, double tone_hz, double rate) {
    std::complex<double> sum{};
    for(std::size_t index = 0; index < samples.size(); ++index) {
      double const angle = -2 * std::numbers::pi * tone_hz * static_cast<double>(index) / rate;
      sum += std::complex<double>(samples[index]) * std::complex<double>(std::cos(angle), std::sin(angle));
    }
    return std::abs(sum) / static_cast<double>(samples.size());
  }
  // Between neighbouring samples.
  static std::pair<double, double> frequencies(std::vector<std::complex<float>> const &samples, double rate) {
    double low = rate;
    double high = -rate;
    for(std::size_t index = 1; index < samples.size(); ++index) {
      double const instant_hz = std::arg(samples[index] * std::conj(samples[index - 1])) * rate / (2 * std::numbers::pi);
      low = std::min(low, instant_hz);
      high = std::max(high, instant_hz);
    }
    return {low, high};
  }
};

} // namespace soapy_test
