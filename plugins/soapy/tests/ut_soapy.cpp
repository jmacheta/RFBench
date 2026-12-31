// Only the module-load test runs the real enumeration of the drivers, and any result passes.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <functional>
#include <memory>
#include <numbers>
#include <ranges>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/device/runner.hpp"

#include "fake_soapy.hpp"
#include "rfbench/plugins/soapy/soapy_device.hpp"
#include "rfbench/test_support/latency.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::soapy;
using namespace std::chrono_literals;
using SteadyTime = std::chrono::steady_clock::time_point;
namespace fake = rfbench::plugins::soapy::fake;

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

Frame const *find_trace(std::vector<Frame> const &frames) {
  for(Frame const &frame : frames) {
    if(frame.stream == "trace") {
      return &frame;
    }
  }
  return nullptr;
}

double spread_db(std::vector<float> const &values) {
  double mean = 0;
  for(float const value : values) {
    mean += value;
  }
  mean /= static_cast<double>(values.size());
  double variance = 0;
  for(float const value : values) {
    variance += (value - mean) * (value - mean);
  }
  return std::sqrt(variance / static_cast<double>(values.size()));
}

double mean_power(std::vector<float> const &values) {
  double power = 0;
  for(float const value : values) {
    power += std::pow(10.0, static_cast<double>(value) / 10.0);
  }
  return power / static_cast<double>(values.size());
}

// The crop of the trace frame of a written window: the first and last FFT bin index whose centre lies inside [start,
// stop], computed from the read-back LO, rate and FFT size.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the doubles are the LO, the rate and the window edges; every call names them
std::pair<long, long> crop_bins(double lo_hz, double rate, std::int64_t fft_size, double start, double stop) {
  double const bin_hz = rate / static_cast<double>(fft_size);
  double const bin0 = lo_hz - (rate / 2);
  double const last_index = static_cast<double>(fft_size) - 1;
  long const first = static_cast<long>(std::clamp(std::ceil((start - bin0) / bin_hz), 0.0, last_index));
  long const last = static_cast<long>(std::clamp(std::floor((stop - bin0) / bin_hz), 0.0, last_index));
  return {first, last};
}

// The per-step crop of each sub-window, the LO at sub_start − guard, summed: a gap or an overlap at a seam changes it.
std::size_t expected_stepped_points(double start, double span, std::size_t n_steps, double rate, std::int64_t fft_size, double guard) {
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
std::int64_t zero_span_tone_bin(double lo_hz, double rate, std::int64_t fft_size, double center_hz) {
  double const bin_hz = rate / static_cast<double>(fft_size);
  double const post = std::clamp(static_cast<double>(std::lround((center_hz - (lo_hz - rate / 2)) / bin_hz)), 0.0, static_cast<double>(fft_size - 1));
  auto const index = static_cast<std::int64_t>(post);
  return ((index - fft_size / 2) % fft_size + fft_size) % fft_size;
}

// An acquire of another thread is in its read.
void wait_for_a_read() {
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

TEST_F(Soapy, TheSoapyModuleLoads) {
  auto library = PluginLibrary::load(RFBENCH_UT_MODULE_SOAPY);
  ASSERT_TRUE(library.has_value()) << library.error().message;
  EXPECT_EQ(library.value()->driver().name(), "soapy");
  // with or without a device attached
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = library.value()->driver().discover(context);
  for(Found const &found_device : found) {
    EXPECT_TRUE(found_device.address.starts_with("soapy:driver=")) << found_device.address;
  }
}

TEST_F(Soapy, ASoapyShowsNoNameLikeItsHardwareAndNoEmptySerial) {
  fake::fake().hardware_info.clear();
  Schema const schema = open().schema();
  EXPECT_NE(find_param(schema, "info.hardware"), nullptr);
  EXPECT_EQ(find_param(schema, "info.name"), nullptr);
  EXPECT_EQ(find_param(schema, "info.serial"), nullptr);
}

TEST_F(Soapy, ASoapyBuildsTheSchemaFromTheFakeRanges) {
  open();
  Schema const schema = dev().schema();
  EXPECT_EQ(schema.device_label, "LimeSDR-USB 0009070602503135");
  auto const *rate = find_param(schema, "rf.sample_rate");
  ASSERT_NE(rate, nullptr);
  // the fake's range has a gap
  ASSERT_EQ(rate->ranges.size(), 2U);
  EXPECT_DOUBLE_EQ(rate->ranges[0].min, 1);
  EXPECT_DOUBLE_EQ(rate->ranges[0].max, 20e6);
  EXPECT_DOUBLE_EQ(rate->ranges[1].min, 20e6 + 1);
  EXPECT_DOUBLE_EQ(rate->ranges[1].max, 61e6);

  auto const *freq = find_param(schema, "rf.frequency");
  ASSERT_NE(freq, nullptr);
  ASSERT_EQ(freq->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(freq->ranges[0].min, 70e6);
  EXPECT_DOUBLE_EQ(freq->ranges[0].max, 6e9);

  auto const *gain = find_param(schema, "gain");
  ASSERT_NE(gain, nullptr);
  EXPECT_DOUBLE_EQ(gain->ranges[0].min, 0);
  EXPECT_DOUBLE_EQ(gain->ranges[0].max, 72);

  auto const *bandwidth = find_param(schema, "rf.bandwidth");
  ASSERT_NE(bandwidth, nullptr);
  ASSERT_EQ(bandwidth->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(bandwidth->ranges[0].min, 200e3);
  EXPECT_DOUBLE_EQ(bandwidth->ranges[0].max, 28e6);

  for(char const *id : {"info.driver", "info.hardware", "info.serial", "info.name"}) {
    auto const *param = find_param(schema, id);
    ASSERT_NE(param, nullptr) << id;
    EXPECT_EQ(param->access, Access::read) << id;
  }

  EXPECT_NE(find_param(schema, "gain.lna"), nullptr);
  EXPECT_NE(find_param(schema, "gain.tia"), nullptr);
  auto const *antenna = find_param(schema, "antenna");
  ASSERT_NE(antenna, nullptr);
  ASSERT_EQ(antenna->choices.size(), 3U);
  EXPECT_EQ(antenna->choices[0].id, "lnap");
  EXPECT_EQ(antenna->choices[0].label, "LNAP");

  auto const *fft = find_param(schema, "trace.fft_size");
  ASSERT_NE(fft, nullptr);
  EXPECT_EQ(fft->tag, "") << "the frame is cropped to the window: the FFT size is not the points per trace";
  EXPECT_FALSE(fft->allowed.empty());
  EXPECT_EQ(fft->access, Access::read) << "the FFT size is a derived result of the window";

  // The display values are kept in the plugin.
  for(auto const &[id, tag] :
      {std::pair{"sweep.start", "spectrum.start"}, std::pair{"sweep.stop", "spectrum.stop"}, std::pair{"sweep.center", "spectrum.center"},
       std::pair{"sweep.span", "spectrum.span"}, std::pair{"rbw", "spectrum.rbw"}}) {
    auto const *param = find_param(schema, id);
    ASSERT_NE(param, nullptr) << id;
    EXPECT_EQ(param->tag, tag) << id;
    EXPECT_EQ(param->access, Access::read_write) << id;
    EXPECT_TRUE(param->shapes_data) << id;
  }
  auto const *start = find_param(schema, "sweep.start");
  ASSERT_EQ(start->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(start->ranges[0].min, 70e6);
  EXPECT_DOUBLE_EQ(start->ranges[0].max, 6e9);
  EXPECT_TRUE(find_param(schema, "sweep.span")->ranges.empty()) << "the span is a plugin copy, not device-ranged";
  auto const *ref = find_param(schema, "ref_level");
  ASSERT_NE(ref, nullptr);
  EXPECT_EQ(ref->tag, "spectrum.ref_level");
  EXPECT_EQ(ref->unit, "dBFS");
  EXPECT_FALSE(ref->shapes_data) << "the display values are plugin-side";
  auto const *range = find_param(schema, "display.range");
  ASSERT_NE(range, nullptr);
  EXPECT_EQ(range->tag, "spectrum.display_range");
  EXPECT_EQ(range->unit, "dB");
  EXPECT_FALSE(range->shapes_data);
  for(char const *id : {"rf.frequency"}) {
    auto const *param = find_param(schema, id);
    ASSERT_NE(param, nullptr) << id;
    EXPECT_EQ(param->access, Access::read) << id << " is a derived result of the window";
  }
  for(char const *id : {"rf.sample_rate", "rf.bandwidth"}) {
    auto const *param = find_param(schema, id);
    ASSERT_NE(param, nullptr) << id;
    EXPECT_EQ(param->access, Access::read_write) << id;
    EXPECT_TRUE(param->shapes_data) << id;
  }
  EXPECT_EQ(find_param(schema, "rf.sample_rate.auto")->auto_of, "rf.sample_rate");
  EXPECT_EQ(find_param(schema, "rf.bandwidth.auto")->auto_of, "rf.bandwidth");
  EXPECT_NE(find_param(schema, "rf.oversampling"), nullptr);
  EXPECT_NE(find_param(schema, "rf.gfir"), nullptr);
  EXPECT_NE(find_param(schema, "rf.dc_offset_mode"), nullptr);
  EXPECT_NE(find_param(schema, "rf.dc_offset.re"), nullptr);
  EXPECT_NE(find_param(schema, "rf.iq_balance.re"), nullptr);
  EXPECT_NE(find_param(schema, "clock.source"), nullptr);
  EXPECT_NE(find_param(schema, "clock.reference_rate"), nullptr);
  EXPECT_EQ(find_param(schema, "clock.master_rate")->access, Access::read);
  EXPECT_NE(find_param(schema, "status.temperature"), nullptr);
  EXPECT_NE(find_param(schema, "status.clock_locked"), nullptr);
  EXPECT_NE(find_param(schema, "status.lo_locked"), nullptr);
  // Without a context; the Lime has no gain mode.
  EXPECT_EQ(find_param(schema, "rf.freq_correction"), nullptr);
  EXPECT_EQ(find_param(schema, "rf.rssi"), nullptr);
  EXPECT_EQ(find_param(schema, "rf.iq_tracking"), nullptr);
  EXPECT_EQ(find_param(schema, "agc.mode"), nullptr);
  ASSERT_EQ(schema.actions.size(), 2U);
  EXPECT_EQ(schema.actions[0].id, "calibrate_rx");
  EXPECT_EQ(schema.actions[1].id, "calibrate_tx");
  EXPECT_FALSE(schema.actions[0].cancellable);

  ASSERT_EQ(schema.streams.size(), 2U);
  EXPECT_EQ(schema.streams[0].id, "iq");
  EXPECT_EQ(schema.streams[0].kind, StreamKind::iq);
  EXPECT_EQ(schema.streams[1].id, "trace");
  EXPECT_EQ(schema.streams[1].kind, StreamKind::trace);
}

// The window is placed around the LO the device holds: start = LO + guard.
TEST_F(Soapy, ASoapyOpenWritesNothingAndReadsTheDevicesValues) {
  open();
  auto const calls = fake::fake().calls();
  EXPECT_EQ(std::ranges::count_if(calls, [](auto const &call) { return call.method.starts_with("set_"); }), 0);
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "gain"), 20);
  EXPECT_DOUBLE_EQ(real(back, "gain.lna"), 20);
  EXPECT_DOUBLE_EQ(real(back, "gain.tia"), 0);
  auto const *antenna = find(back, "antenna");
  ASSERT_NE(antenna, nullptr);
  EXPECT_EQ(std::get<std::string>(*antenna), "lnap");
  // the window starts at the LO + the guard: 150 kHz and 8 bins of rate / 2048, with rate = 2 · (2 MHz + guard) / 0.8
  EXPECT_NEAR(real(back, "sweep.center"), 101e6 + (169531.25 / (1 - (2.5 / 256))), 1);
  EXPECT_DOUBLE_EQ(real(back, "rf.frequency"), 100e6); // the LO the device holds, unwritten
  EXPECT_DOUBLE_EQ(real(back, "rf.sample_rate"), 2e6); // the rate the device holds, unwritten
  EXPECT_DOUBLE_EQ(real(back, "rf.bandwidth"), 1e6);   // the bandwidth the device holds, unwritten
}

TEST_F(Soapy, ASoapyFiveOpenCloseCyclesLeaveTheFrequencyUnwritten) {
  for(int const cycle : std::views::iota(0, 5)) {
    open();
    EXPECT_DOUBLE_EQ(fake::fake().frequency, 100e6) << "cycle " << cycle;
    device.reset();
  }
}

// The open sets up no stream.
TEST_F(Soapy, ASoapyCloseOfAnIdleDeviceMakesNoDeviceCall) {
  open();
  auto const calls_before = fake::fake().calls().size();
  device.reset();
  EXPECT_EQ(fake::fake().calls().size(), calls_before) << "the close made a device call";
}

TEST_F(Soapy, ASoapyReadsBackEverySetting) {
  open();
  auto const report = written({{Id{"receiver"}, Value{std::string{"rx2"}}},
                               {Id{"sweep.center"}, Value{200e6}},
                               {Id{"sweep.span"}, Value{4e6}},
                               {Id{"sweep.start"}, Value{197e6}},
                               {Id{"sweep.stop"}, Value{203e6}},
                               {Id{"rbw"}, Value{20e3}},
                               {Id{"gain"}, Value{30.0}},
                               {Id{"gain.lna"}, Value{25.0}},
                               {Id{"antenna"}, Value{std::string{"lnaw"}}},
                               {Id{"ref_level"}, Value{-20.0}},
                               {Id{"display.range"}, Value{60.0}},
                               {Id{"trace.window"}, Value{std::string{"hann"}}}});
  for(auto const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "sweep.center"), 200e6);
  EXPECT_DOUBLE_EQ(real(back, "sweep.span"), 6e6);
  EXPECT_DOUBLE_EQ(real(back, "sweep.start"), 197e6);
  EXPECT_DOUBLE_EQ(real(back, "sweep.stop"), 203e6);
  EXPECT_DOUBLE_EQ(real(back, "gain"), 30.0);
  EXPECT_DOUBLE_EQ(real(back, "gain.lna"), 25.0);
  EXPECT_EQ(std::get<std::string>(*find(back, "antenna")), "lnaw");
  EXPECT_EQ(std::get<std::string>(*find(back, "receiver")), "rx2");
  EXPECT_DOUBLE_EQ(real(back, "ref_level"), -20.0);
  EXPECT_DOUBLE_EQ(real(back, "display.range"), 60.0);
  EXPECT_EQ(std::get<std::string>(*find(back, "trace.window")), "hann");
  // ENBW × rate / FFT size
  double const resolved = 1.5 * real(back, "rf.sample_rate") / static_cast<double>(std::get<std::int64_t>(*find(back, "trace.fft_size")));
  EXPECT_DOUBLE_EQ(real(back, "rbw"), resolved);
  EXPECT_LT(real(back, "rf.frequency"), 197e6);
  EXPECT_GT(real(back, "rf.sample_rate"), 0.0);
  EXPECT_GT(real(back, "rf.bandwidth"), 0.0);
}

TEST_F(Soapy, ASoapyADeviceThatReadsNoRateDoesNotAcquire) {
  open();
  fake::fake().rate_reads_zero = true;
  auto const result = dev().acquire(probe);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::device_error);
}

TEST_F(Soapy, ASoapyIqBlocksHaveTheSizeAndTimestamps) {
  open();           // the derived default window: FFT 512 at 5.575 MS/s; the open writes no rate
  acquire_until(2); // the acquisition writes the rate the window derives
  auto const back0 = values();
  double const rate = real(back0, "rf.sample_rate");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back0, "trace.fft_size"));
  double const block_s = static_cast<double>(fft_size) / rate;
  auto const frames = probe.frames();
  ASSERT_GE(frames.size(), 1U);
  Frame const &iq_frame = frames[0];
  EXPECT_EQ(iq_frame.stream, "iq");
  auto const *samples = std::get_if<std::vector<std::complex<float>>>(&iq_frame.channels[0].data);
  ASSERT_NE(samples, nullptr);
  EXPECT_EQ(samples->size(), static_cast<std::size_t>(fft_size));
  auto const &grid = std::get<Grid>(iq_frame.x.points);
  EXPECT_EQ(grid.count, static_cast<std::uint32_t>(fft_size));
  EXPECT_DOUBLE_EQ(grid.start, 0.0);
  EXPECT_DOUBLE_EQ(grid.stop, block_s);
  EXPECT_EQ(iq_frame.x.unit, "s");

  acquire_until(4); // the next block continues the stream
  auto const more = probe.frames();
  ASSERT_GE(more.size(), 3U);
  EXPECT_EQ(more[2].stream, "iq");
  auto const &grid2 = std::get<Grid>(more[2].x.points);
  EXPECT_DOUBLE_EQ(grid2.start, block_s);
  EXPECT_DOUBLE_EQ(grid2.stop, 2 * block_s);

  Values const changes{{Id{"sweep.center"}, Value{200e6}}};
  (void)written(changes);
  acquire_until(6);
  auto const restarted = probe.frames();
  ASSERT_GE(restarted.size(), 5U);
  EXPECT_EQ(restarted[4].stream, "iq");
  auto const &grid3 = std::get<Grid>(restarted[4].x.points);
  EXPECT_DOUBLE_EQ(grid3.start, 0.0);
  EXPECT_DOUBLE_EQ(grid3.stop, block_s);
}

TEST_F(Soapy, ASoapyOverflowSetsGapOnTheNextFrame) {
  fake::fake().overflow_nth = 3; // reads 1 and 2 are the first block and the sample behind it
  open();
  acquire_until(4); // block 1 -> 2 frames, read 3 overflows, the next block -> 2 frames with gap
  auto const frames = probe.frames();
  ASSERT_GE(frames.size(), 3U);
  EXPECT_EQ(frames[0].stream, "iq");
  EXPECT_FALSE(frames[0].gap);
  EXPECT_EQ(frames[2].stream, "iq");
  EXPECT_TRUE(frames[2].gap);
}

// SoapyPlutoSDR drops samples without a word: the stream falling behind the host's clock gives it away.
TEST_F(Soapy, AStreamWithoutTimesThatFallsBehindTheClockSetsGap) {
  fake::fake().no_stream_time = true;
  device.reset();
  auto opened = open_soapy(fake::make(), host, probe, poll_clock, "CF32", "lime");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device = std::move(*opened);
  auto const last_iq = [this] {
    auto const frames = probe.frames();
    return *std::ranges::find(frames.rbegin(), frames.rend(), Id{"iq"}, &Frame::stream);
  };
  auto const start_of = [](Frame const &frame) { return std::get<Grid>(frame.x.points).start; };
  acquire_until(4);
  poll_clock.advance(200ms); // the buffers of the driver hold this much back
  acquire_until(probe.frames().size() + 1);
  EXPECT_FALSE(last_iq().gap);
  double const before = start_of(last_iq());
  poll_clock.advance(500ms);
  acquire_until(probe.frames().size() + 1);
  EXPECT_TRUE(last_iq().gap);
  EXPECT_NEAR(start_of(last_iq()) - before, 0.7, 0.02);
  acquire_until(probe.frames().size() + 1);
  EXPECT_FALSE(last_iq().gap); // told once
}

TEST_F(Soapy, ASoapyFramesOfAClipBlockCarryOverload) {
  open();
  acquire_trace_until(1);
  auto const frames = probe.frames();
  ASSERT_GE(frames.size(), 2U);
  EXPECT_EQ(frames.front().stream, "iq");
  EXPECT_TRUE(frames.front().overload);
  EXPECT_EQ(frames.back().stream, "trace");
  EXPECT_TRUE(frames.back().overload);
}

TEST_F(Soapy, ASoapyBlocksBelowTheClipThresholdStayClean) {
  // below the 0.99 threshold
  fake::fake().tone_amplitude = 0.5;
  open();
  acquire_trace_until(1);
  auto const frames = probe.frames();
  ASSERT_FALSE(frames.empty());
  for(auto const &frame : frames) {
    EXPECT_FALSE(frame.overload);
  }
}

// SoapyLMS7 fills a read over several packets and gives the time of the first: the next read shows the hole.
// Where the samples were lost cannot be told: the block and the one after it both say so.
TEST_F(Soapy, ASoapyAHoleBehindABlockSetsGapOnItAndOnTheNext) {
  fake::fake().time_jump_ns = 6000000;
  fake::fake().hole_read = 1; // inside the first block
  open();                     // the derived default: FFT 512 at 5.575 MS/s, one block is 91.84 µs
  acquire_until(4);           // block 0 -> iq + trace, blocks 1 and 2 -> iq
  auto const back0 = values();
  double const block_s = static_cast<double>(std::get<std::int64_t>(*find(back0, "trace.fft_size"))) / real(back0, "rf.sample_rate");
  auto const frames = probe.frames();
  ASSERT_GE(frames.size(), 4U);
  EXPECT_EQ(frames[0].stream, "iq");
  EXPECT_TRUE(frames[0].gap) << "the block with the hole went out as whole";
  EXPECT_EQ(frames[2].stream, "iq");
  EXPECT_TRUE(frames[2].gap) << "its x jumps: it does not join the block before";
  EXPECT_EQ(frames[3].stream, "iq");
  EXPECT_FALSE(frames[3].gap);
  auto const &grid = std::get<Grid>(frames[2].x.points);
  EXPECT_DOUBLE_EQ(grid.start, block_s + 0.006) << "the frame's time did not move by the real jump";
}

TEST_F(Soapy, ASoapyDeliversAtMostThirtyTraceFramesPerSecondOfStream) {
  open();           // the derived default: FFT 512 at 5.575 MS/s, so rate/fft blocks are 1 s of stream time
  acquire_until(1); // the acquisition wrote the rate
  auto const back0 = values();
  auto const blocks =
      static_cast<std::size_t>(real(back0, "rf.sample_rate") / static_cast<double>(std::get<std::int64_t>(*find(back0, "trace.fft_size"))));
  probe.idle_after_iq_frames(blocks + 1); // one frame is already in
  auto const result = dev().acquire(probe);
  ASSERT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  EXPECT_EQ(probe.iq_frames(), blocks + 1);
  EXPECT_GE(probe.trace_frames(), 29U) << "one trace frame per 1/30 s of stream time is fewer than 29";
  EXPECT_LE(probe.trace_frames(), 31U) << "the trace stream runs faster than 30 frames/s of stream time";
}

TEST_F(Soapy, ASoapyDropsTheStaleSamplesAfterAWrite) {
  open();
  acquire_until(1); // the acquisition wrote the rate; one block: iq + trace
  auto const back0 = values();
  // The fake advances its clock by the truncated block time.
  auto const block_ns =
      static_cast<long long>(static_cast<double>(std::get<std::int64_t>(*find(back0, "trace.fft_size"))) * 1e9 / real(back0, "rf.sample_rate"));
  fake::fake().time_lag_ns = 2 * block_ns;
  int const reads_before = fake::fake().read_count;
  std::size_t const iq_before = probe.iq_frames();
  (void)written({{Id{"sweep.center"}, Value{200e6}}}); // the window write moves the LO, so the samples are stale
  probe.pause_after_frames(probe.frames().size() + 2); // one iq and one trace frame
  auto const result = dev().acquire(probe);
  ASSERT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  EXPECT_EQ(probe.iq_frames(), iq_before + 1U);
  auto const settling = static_cast<int>((1'000'000 + block_ns - 1) / block_ns);                              // the blocks inside the settling time
  EXPECT_EQ(fake::fake().read_count, reads_before + 2 + settling + 2) << "the stale blocks were not dropped"; // +1 behind the block
}

TEST_F(Soapy, ASoapyAStreamClockThatStartsAtZeroIsAClock) {
  open();
  acquire_until(1);
  auto const back = values();
  auto const block_ns =
      static_cast<long long>(static_cast<double>(std::get<std::int64_t>(*find(back, "trace.fft_size"))) * 1e9 / real(back, "rf.sample_rate"));
  fake::fake().stream_time_ns = 2 * block_ns;
  fake::fake().time_lag_ns = 2 * block_ns; // the first block after the write begins at 0
  int const reads_before = fake::fake().read_count;
  (void)written({{Id{"sweep.center"}, Value{200e6}}});
  probe.pause_after_frames(probe.frames().size() + 2);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_GT(fake::fake().read_count, reads_before + 3) << "the block at 0 ended the wait for the settled ones";
}

// The samples behind a write still carry the retune: 1 ms of them is dropped too.
TEST_F(Soapy, ASoapyDropsTheSettlingTimeAfterAWrite) {
  open();
  acquire_until(1);
  (void)written({{Id{"gain"}, Value{30.0}}});
  int const reads_before = fake::fake().read_count;
  probe.pause_after_frames(probe.frames().size() + 1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  double const block_s = static_cast<double>(std::get<std::int64_t>(*find(values(), "trace.fft_size"))) / fake::fake().sample_rate;
  EXPECT_GE((fake::fake().read_count - reads_before - 1) * block_s, 1e-3 - block_s);
}

TEST_F(Soapy, ASoapyFftOfAKnownToneFindsTheBinAndLevel) {
  // 100.003 MHz once the 96–104 MHz window is written
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  acquire_until(2);
  auto const frames = probe.frames(); // the frames outlive the pointer into them
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  auto const back = values();
  double const lo_hz = real(back, "rf.frequency");
  double const rate = real(back, "rf.sample_rate");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(lo_hz, rate, fft_size, 96e6, 104e6);
  ASSERT_EQ(magnitude->size(), static_cast<std::size_t>(last - first + 1));
  auto const peak = std::ranges::max_element(*magnitude);
  // the fft-shift puts bin 414 at index (414 + fft_size/2) mod fft_size; the crop starts at the first bin in the window
  std::size_t const expected = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  EXPECT_EQ(static_cast<std::size_t>(peak - magnitude->begin()), expected);
  EXPECT_NEAR(*peak, 0.0, 0.1); // a unit-amplitude tone with a rectangular window reads 0 dBFS
}

TEST_F(Soapy, ASoapyPlacesTheLoOutsideTheWindow) {
  open_with_rectangle();
  // the guard at RBW 10 kHz is 150 kHz + 8 bins = 230 kHz
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  auto const back = values();
  double const lo_hz = real(back, "rf.frequency");
  EXPECT_LT(lo_hz, 96e6) << "the LO is not below the window's start";
  EXPECT_GE(96e6 - lo_hz, 230e3 - 1e-6) << "the LO is closer to the window than the guard";
  // span + guard ≤ 0.8 · rate / 2
  EXPECT_LE(8e6 + 230e3, (0.8 * real(back, "rf.sample_rate") / 2) + 1e-6);
  // Near the bottom of the fake's range the LO goes above the window.
  (void)written({{Id{"sweep.start"}, Value{70e6}}, {Id{"sweep.stop"}, Value{70.5e6}}});
  auto const edge = values();
  EXPECT_GT(real(edge, "rf.frequency"), 70.5e6) << "the LO did not move above the window at the range edge";
}

TEST_F(Soapy, ASoapyTraceFrameAxisIsTheWindow) {
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  acquire_until(2);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  auto const *grid = std::get_if<Grid>(&trace->x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(trace->x.unit, "Hz");
  EXPECT_DOUBLE_EQ(grid->start, 96e6);
  EXPECT_DOUBLE_EQ(grid->stop, 104e6);
  EXPECT_EQ(grid->count, static_cast<std::uint32_t>(magnitude->size()));
  auto const back = values();
  auto const [first, last] =
      crop_bins(real(back, "rf.frequency"), real(back, "rf.sample_rate"), std::get<std::int64_t>(*find(back, "trace.fft_size")), 96e6, 104e6);
  EXPECT_EQ(grid->count, static_cast<std::uint32_t>(last - first + 1));
}

TEST_F(Soapy, ASoapySpanBelowOneHertzIsZeroSpan) {
  open();
  auto const report = written({{Id{"sweep.center"}, Value{1e9}}, {Id{"sweep.span"}, Value{1e-12}}});
  EXPECT_EQ(report.results.at(1).outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values(), "sweep.span"), 0.0);
  acquire_trace_until(1);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  EXPECT_EQ(trace->x.unit, "s");
}

TEST_F(Soapy, ASoapyZeroSpanFrameCarriesATimeAxis) {
  open();
  (void)written(
      {{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.5}}, {Id{"sweep.points"}, Value{101}}});
  auto const back = values();
  double const lo_hz = real(back, "rf.frequency");
  EXPECT_LT(lo_hz, 100e6) << "the LO — where the DC spike sits — is not below the zero-span window";
  // at the bin the crop picks
  fake::fake().tone_bin = zero_span_tone_bin(lo_hz, real(back, "rf.sample_rate"), std::get<std::int64_t>(*find(back, "trace.fft_size")), 100e6);
  acquire_trace_until(1);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  EXPECT_EQ(trace->x.unit, "s");
  auto const *grid = std::get_if<Grid>(&trace->x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 0.0);
  EXPECT_DOUBLE_EQ(grid->stop, 0.5);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  EXPECT_EQ(trace->channels[0].unit, "dBFS");
  EXPECT_EQ(grid->count, static_cast<std::uint32_t>(magnitude->size()));
  EXPECT_EQ(grid->count, 101U); // the sweep holds more blocks than points
  EXPECT_TRUE(std::ranges::all_of(*magnitude, [](float level) { return std::isfinite(level); }));
  EXPECT_NEAR(*std::ranges::max_element(*magnitude), 0.0, 1.0); // a unit-amplitude tone reads 0 dBFS at its bin
  EXPECT_TRUE(trace->overload);                                 // full-scale blocks clip
  EXPECT_DOUBLE_EQ(real(trace->provenance, "sweep.span"), 0.0);
  EXPECT_DOUBLE_EQ(real(trace->provenance, "sweep_time"), 0.5);
  EXPECT_DOUBLE_EQ(real(trace->provenance, "enbw_ratio"), 1.0); // the RBW is the noise bandwidth: no correction, no warning
}

TEST_F(Soapy, ASoapyZeroSpanShowsWhatItHasWhileTheSweepRuns) {
  open();
  (void)written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{1.0}}});
  acquire_trace_until(1);
  ASSERT_GE(probe.running.size(), 8U) << "a frame every 100 ms of the sweep";
  Frame const &first = probe.running.front();
  EXPECT_EQ(first.x.unit, "s");
  EXPECT_FALSE(first.complete);
  ASSERT_TRUE(first.swept.has_value());
  auto const &levels = std::get<std::vector<float>>(first.channels.at(0).data);
  EXPECT_TRUE(std::isfinite(levels.at(*first.swept - 1)));
  EXPECT_TRUE(std::isnan(levels.back()));
  EXPECT_GT(*probe.running.at(1).swept, *first.swept);
}

TEST_F(Soapy, ASoapyZeroSpanToneWithKnownAmGivesAKnownEnvelope) {
  // 50 % at 100 Hz: the envelope spans 20·log10(1.5) − 20·log10(0.5) = 9.54 dB
  fake::fake().tone_amplitude_mod = 0.5;
  fake::fake().tone_mod_rate_hz = 100.0;
  open();
  (void)written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.1}}});
  auto const back = values();
  fake::fake().tone_bin =
      zero_span_tone_bin(real(back, "rf.frequency"), real(back, "rf.sample_rate"), std::get<std::int64_t>(*find(back, "trace.fft_size")), 100e6);
  acquire_trace_until(1);
  auto const frames = probe.frames(); // the frames outlive the pointer into them
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  // 0.1 s holds 225 blocks, below the 1001 points: the frame carries every block level
  auto const [low, high] = std::ranges::minmax(*magnitude);
  EXPECT_GT(magnitude->size(), 200U);
  EXPECT_GT(high - low, 7.0F) << "the zero-span frame shows no envelope";
  EXPECT_LT(high - low, 12.0F) << "the zero-span envelope spans more than the modulation";
}

TEST_F(Soapy, ASoapyZeroSpanBurstGivesItsOnTimeWithinOneDisplayPoint) {
  // on for the first 50 blocks of the sweep, each two reads: the block and the sample behind it
  fake::fake().burst_reads = 100;
  open();
  (void)written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{0.0}}, {Id{"sweep_time"}, Value{0.05}}});
  auto const back = values();
  fake::fake().tone_bin =
      zero_span_tone_bin(real(back, "rf.frequency"), real(back, "rf.sample_rate"), std::get<std::int64_t>(*find(back, "trace.fft_size")), 100e6);
  acquire_trace_until(1);
  auto const frames = probe.frames(); // the frames outlive the pointer into them
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  double const rate = real(back, "rf.sample_rate");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const *grid = std::get_if<Grid>(&trace->x.points);
  ASSERT_NE(grid, nullptr);
  double const point_s = grid->stop / static_cast<double>(grid->count); // one display point's width
  std::size_t on_blocks = 0;
  while(on_blocks < magnitude->size() && (*magnitude)[on_blocks] > -60.0F) {
    ++on_blocks; // the burst's levels read near 0 dBFS, the ones after it at the floor
  }
  double const measured_on_s = static_cast<double>(on_blocks) * point_s;
  double const true_on_s = 50.0 * static_cast<double>(fft_size) / rate; // 50 blocks of the stream
  EXPECT_EQ(on_blocks, 50U) << "the burst does not show in the frame's levels";
  EXPECT_NEAR(measured_on_s, true_on_s, point_s) << "the burst's on-time is off by more than one display point";
}

TEST_F(Soapy, ASoapySweepTimeWriteIsClampedAndReadsBack) {
  open();
  auto const applied = written({{Id{"sweep_time"}, Value{0.25}}});
  ASSERT_EQ(applied.results.size(), 1U);
  EXPECT_EQ(applied.results[0].outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(std::get<double>(applied.results[0].value), 0.25);
  auto const clamped = written({{Id{"sweep_time"}, Value{1e9}}});
  ASSERT_EQ(clamped.results.size(), 1U);
  EXPECT_EQ(clamped.results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(clamped.results[0].value), 600.0); // the range's highest value
  auto const low = written({{Id{"sweep_time"}, Value{-1.0}}});
  ASSERT_EQ(low.results.size(), 1U);
  EXPECT_EQ(low.results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(low.results[0].value), 0.01);
  auto const back = values({Id{"sweep_time"}});
  EXPECT_DOUBLE_EQ(real(back, "sweep_time"), 0.01);
}

TEST_F(Soapy, ASoapyTheFakeDcSpikeStaysOutsideTheFrame) {
  // the LO leakage, stronger than the tone: a frame that held it would peak on it
  fake::fake().dc_amplitude = 2.0;
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  acquire_until(2);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  auto const back = values();
  double const lo_hz = real(back, "rf.frequency");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(lo_hz, real(back, "rf.sample_rate"), fft_size, 96e6, 104e6);
  EXPECT_LT(lo_hz, 96e6) << "the LO — where the DC spike sits — is inside the window";
  auto const peak = std::ranges::max_element(*magnitude);
  std::size_t const tone_index = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  EXPECT_EQ(static_cast<std::size_t>(peak - magnitude->begin()), tone_index) << "the frame peaks on the DC spike, not the tone";
  EXPECT_NEAR(*peak, 0.0, 0.1);
  EXPECT_GT(magnitude->size(), static_cast<std::size_t>(last - first)); // the crop holds the window's bins
}

TEST_F(Soapy, ASoapyRbwSetsTheFftSizeAndReadsBackTheResolvedValue) {
  open_with_rectangle(); // the derived default: FFT 512 at 5.575 MS/s
  EXPECT_EQ(std::get<std::int64_t>(*find(values(), "trace.fft_size")), 512);
  // The window needs 5.975 MS/s, where the smallest FFT resolves only 23.3 kHz: the rate rises to 256 · rbw / ENBW = 7.68 MS/s.
  auto const report = written({{Id{"rbw"}, Value{30e3}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "rf.sample_rate"), 7.68e6);
  EXPECT_EQ(std::get<std::int64_t>(*find(back, "trace.fft_size")), 256);
  // ENBW · rate / FFT size
  EXPECT_DOUBLE_EQ(real(back, "rbw"), 30e3);
}

TEST_F(Soapy, ASoapyTheRbwItReadsBackWrittenAgainChangesNothing) {
  open();
  for(double const asked : {10e3, 7e3, 25e3}) {
    written({{Id{"rbw"}, Value{asked}}});
    auto const before = values();
    written({{Id{"rbw"}, Value{real(before, "rbw")}}});
    auto const after = values();
    EXPECT_NEAR(real(after, "rf.sample_rate"), real(before, "rf.sample_rate"), 1) << asked;
    EXPECT_NEAR(real(after, "rbw"), real(before, "rbw"), 0.01) << asked;
  }
}

// A driver that hands out what is left in its buffer returns a block in pieces.
TEST_F(Soapy, ASoapySteppedSweepJoinsShortReadsIntoOneBlock) {
  fake::fake().tone_bin = 1000;
  open_with_rectangle();
  double const capture_hz = (0.8 * 61e6 / 2) - 230e3;
  double const span = 3.5 * capture_hz;
  (void)written({{Id{"sweep.start"}, Value{200e6}}, {Id{"sweep.stop"}, Value{200e6 + span}}});
  auto const fft_size = static_cast<std::size_t>(std::get<std::int64_t>(*find(values(), "trace.fft_size")));
  fake::fake().tone_period = fft_size;
  fake::fake().max_read = (fft_size * 3) / 4;
  acquire_until(1);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  // 0 dBFS, and the bins away from it are empty
  EXPECT_NEAR(*std::ranges::max_element(*magnitude), 0.0, 0.1);
  std::vector<float> sorted = *magnitude;
  std::ranges::sort(sorted);
  EXPECT_LT(sorted[sorted.size() / 2], -80.0F) << "a step transformed a partial block";
}

TEST_F(Soapy, ASoapyAStepWithLostSamplesStartsItsBlockAgain) {
  open();
  (void)written({{Id{"sweep.start"}, Value{200e6}}, {Id{"sweep.stop"}, Value{400e6}}});
  auto const fft_size = static_cast<std::size_t>(std::get<std::int64_t>(*find(values(), "trace.fft_size")));
  fake::fake().max_read = fft_size / 2;
  fake::fake().time_jump_ns = 1000000; // after every read: no two pieces fit together
  probe.stop_after_reads(200, StopReason::pause);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  auto const frames = probe.frames();
  EXPECT_EQ(find_trace(frames), nullptr) << "a block was made of pieces with a hole between";
}

TEST_F(Soapy, ASoapyAStepWithAHoleInsideAReadStartsItsBlockAgain) {
  open();
  (void)written({{Id{"sweep.start"}, Value{200e6}}, {Id{"sweep.stop"}, Value{400e6}}});
  fake::fake().time_jump_ns = 1000000; // behind every read, each a whole block
  probe.stop_after_reads(200, StopReason::pause);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  auto const frames = probe.frames();
  EXPECT_EQ(find_trace(frames), nullptr) << "a block with a hole was transformed";
}

TEST_F(Soapy, ASoapyRewritingAHeldValueDuringTheIqRunSetsGap) {
  open();
  acquire_until(3);
  auto const before = probe.frames();
  auto const gain = real(values(), "gain");
  (void)written({{Id{"gain"}, Value{gain}}});
  acquire_until(before.size() + 2);
  auto const frames = probe.frames();
  auto const next = std::ranges::find(frames.begin() + static_cast<long>(before.size()), frames.end(), Id{"iq"}, &Frame::stream);
  ASSERT_NE(next, frames.end());
  EXPECT_EQ(next->settings_sequence, before.back().settings_sequence);
  EXPECT_TRUE(next->gap);
}

TEST_F(Soapy, ASoapyATraceStartsWhenItsSamplesDid) {
  open();
  (void)written({{Id{"sweep.start"}, Value{200e6}}, {Id{"sweep.stop"}, Value{400e6}}});
  auto const begin = std::chrono::system_clock::now();
  acquire_trace_until(1);
  auto const frames = probe.frames();
  Frame const *const trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  EXPECT_GE(trace->time_start, begin);
  EXPECT_LT(trace->time_start, trace->time);
}

TEST_F(Soapy, ASoapyReportsAReceiveStreamThatDeliversNothing) {
  open();
  fake::fake().block_reads = true;
  std::jthread const release{[](std::stop_token const &stop) {
    for(int tick = 0; tick < 500 && !stop.stop_requested(); ++tick) {
      std::this_thread::sleep_for(10ms);
    }
    fake::fake().release_reads(); // without a stall limit the acquire goes on to a frame instead of hanging
  }};
  probe.pause_after_frames(1);
  auto const result = dev().acquire(probe);
  ASSERT_FALSE(result.has_value()) << "a silent stream is an endless sweep";
  EXPECT_EQ(result.error().code, Code::timeout);
}

// An unplugged LimeSDR gives no error, only silence, and its handle stays dead when it is plugged in again.
TEST_F(Soapy, ASoapyStreamThatStaysDeadIsALostDeviceAndOneThatComesBackIsNot) {
  open();
  auto const code_of_run = [&] {
    auto const run = dev().acquire(probe);
    return run.has_value() ? std::optional<Code>{} : run.error().code;
  };
  constexpr long stream_error = -2;
  fake::fake().read_error = stream_error;
  auto const first = code_of_run();
  ASSERT_TRUE(first.has_value());
  EXPECT_NE(first, Code::disconnected) << "one failure is tried again";
  fake::fake().read_error = 0;
  acquire_until(1);
  probe.clear_stop();
  fake::fake().read_error = stream_error;
  EXPECT_EQ(code_of_run(), first) << "samples came in between";
  EXPECT_EQ(code_of_run(), Code::disconnected);
}

TEST_F(Soapy, ASoapyARefusedDerivationLeavesTheAutosAsTheyWere) {
  fake::fake().frequency_range = { {90e6, 110e6, 0} };
  open();
  // one capture holds it, but no place is left for the LO
  auto const report = written({{Id{"rf.bandwidth"}, Value{2e6}}, {Id{"sweep.start"}, Value{90e6}}, {Id{"sweep.stop"}, Value{110e6}}});
  EXPECT_EQ(report.results.front().outcome, Outcome::rejected) << report.results.front().message;
  EXPECT_TRUE(std::get<bool>(*find(values(), "rf.bandwidth.auto"))) << "a refused write turned the auto off";
}

TEST_F(Soapy, ASoapyARefusedCorrectionReadsBackUnchanged) {
  open();
  fake::fake().refuse_corrections = true;
  for(char const *id : {"rf.dc_offset.re", "rf.iq_balance.im"}) {
    double const held = real(values(), id);
    auto const report = written({{Id{id}, Value{0.625}}});
    EXPECT_EQ(report.results.front().outcome, Outcome::rejected) << id;
    EXPECT_EQ(find(report.changed, id), nullptr) << id << ": the refused value was taken over";
    EXPECT_DOUBLE_EQ(real(values(), id), held) << id;
  }
}

TEST_F(Soapy, ASoapyGfirReachesBothChannelsOfMimo) {
  open("lime");
  ASSERT_EQ(written({{Id{"receiver"}, Value{std::string{"both"}}}}).results.front().outcome, Outcome::applied);
  auto const before = fake::fake().calls().size();
  auto const report = written({{Id{"rf.gfir"}, Value{true}}});
  EXPECT_EQ(report.results.front().outcome, Outcome::applied) << report.results.front().message;
  std::set<std::size_t> channels;
  auto const calls = fake::fake().calls();
  for(auto const &call : calls | std::views::drop(before)) {
    if(call.method == "write_setting") {
      channels.insert(call.channel);
    }
  }
  EXPECT_EQ(channels, (std::set<std::size_t>{0, 1}));
}

TEST_F(Soapy, ASoapyRewritesTheGfirPassbandWithEveryNewBandwidth) {
  open();
  (void)written({{Id{"rf.gfir"}, Value{true}}});
  for(Values const &changes : {Values{{Id{"rf.bandwidth"}, Value{3e6}}}, Values{{Id{"sweep.span"}, Value{8e6}}}}) {
    fake::fake().setting_writes.clear();
    (void)written(changes);
    ASSERT_FALSE(fake::fake().setting_writes.empty()) << changes.front().first << ": the passband stayed at the old bandwidth";
    EXPECT_EQ(fake::fake().setting_writes.back().first, "ENABLE_GFIR_LPF");
    EXPECT_DOUBLE_EQ(std::stod(fake::fake().setting_writes.back().second), real(values(), "rf.bandwidth")) << changes.front().first;
  }
}

TEST_F(Soapy, ASoapySwitchingTheReceiverAndBackKeepsEachChannelsSettings) {
  open("lime");
  (void)written({{Id{"gain"}, Value{33.0}}, {Id{"antenna"}, Value{std::string{"lnaw"}}}, {Id{"rf.dc_offset.re"}, Value{0.125}}});
  (void)written({{Id{"receiver"}, Value{std::string{"rx2"}}}});
  (void)written({{Id{"gain"}, Value{11.0}}, {Id{"gain.lna"}, Value{7.0}}});
  // a driver that forgets a channel's settings on the rebuild
  fake::fake().gain = 1.0;
  fake::fake().antenna = "BX";
  fake::fake().dc_offset = {};
  auto const report = written({{Id{"receiver"}, Value{std::string{"rx1"}}}});
  EXPECT_EQ(report.results.front().message, "");
  EXPECT_DOUBLE_EQ(real(values(), "gain"), 33.0);
  EXPECT_EQ(std::get<std::string>(*find(values(), "antenna")), "lnaw");
  EXPECT_DOUBLE_EQ(real(values(), "rf.dc_offset.re"), 0.125);
  EXPECT_DOUBLE_EQ(fake::fake().second.gain, 11.0) << "the first receiver's gain reached the second";
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  EXPECT_DOUBLE_EQ(real(values(), "gain"), 33.0);
  EXPECT_DOUBLE_EQ(real(values(), "rx[2].gain"), 11.0);
  EXPECT_DOUBLE_EQ(real(values(), "rx[2].gain.lna"), 7.0);
}

TEST_F(Soapy, ASoapyAGainWriteReadsBackTheOtherGainsItMoved) {
  open("lime");
  fake::fake().element_gains["LNA"] = 7; // the driver distributes the overall gain over the elements
  (void)written({{Id{"gain"}, Value{11.0}}});
  EXPECT_DOUBLE_EQ(real(values(), "gain.lna"), 7.0);
  fake::fake().gain = 4; // and the total follows an element
  (void)written({{Id{"gain.lna"}, Value{9.0}}});
  EXPECT_DOUBLE_EQ(real(values(), "gain"), 4.0);
}

TEST_F(Soapy, ASoapyTheReceiverChoiceDoesNotWriteWhatWasNeverSet) {
  open("lime");
  auto const before = fake::fake().calls().size();
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  auto const calls = fake::fake().calls();
  EXPECT_TRUE(std::ranges::none_of(calls | std::views::drop(before), [](fake::Call const &call) {
    return call.method == "set_dc_offset" || call.method == "set_iq_balance" || call.method == "set_gain" || call.method == "set_antenna";
  })) << "the receiver choice overwrote a channel's own settings";
}

TEST_F(Soapy, ASoapyARejectedEntryCarriesTheValueTheDeviceHolds) {
  open();
  auto const report = written({{Id{"gain"}, Value{std::string{"loud"}}}, {Id{"rf.frequency"}, Value{200e6}}, {Id{"nothing"}, Value{1.0}}});
  ASSERT_EQ(report.results.size(), 3U);
  EXPECT_EQ(report.results[0].message, "a finite number is required");
  EXPECT_TRUE(same_value(report.results[0].value, Value{20.0}));
  EXPECT_EQ(report.results[1].message, "read-only");
  EXPECT_TRUE(same_value(report.results[1].value, Value{real(values(), "rf.frequency")}));
  EXPECT_EQ(report.results[2].message, "unknown parameter");
  EXPECT_TRUE(same_value(report.results[2].value, Value{}));
  auto const unknown = dev().run(Id{"no_such_action"}, {}, probe);
  ASSERT_FALSE(unknown.has_value());
  EXPECT_EQ(unknown.error().code, Code::invalid_argument);
}

TEST_F(Soapy, ASoapyKeepsTheReceiverControlsApartFromTheReadOuts) {
  open();
  Schema const schema = dev().schema();
  for(auto const &[id, group] :
      {std::pair{"gain", "amplitude"}, std::pair{"gain.lna", "amplitude"}, std::pair{"antenna", "input"}, std::pair{"rf.bandwidth", "bandwidth"},
       std::pair{"status.temperature", "status"}, std::pair{"info.serial", "status"}}) {
    auto const *param = find_param(schema, id);
    ASSERT_NE(param, nullptr) << id;
    EXPECT_EQ(param->group, group) << id;
    EXPECT_TRUE(std::ranges::any_of(schema.groups, [&](Group const &declared) { return declared.id == group; })) << group;
  }
}

// At 61 MS/s and RBW 10 kHz one capture holds 0.8 · 61 MHz / 2 − 230 kHz = 24.17 MHz. A step's LO sits 6 MHz below its
// sub-window, so a step is 18.4 MHz wide, and 3.5 captures (84.595 MHz) take 5 steps.

TEST_F(Soapy, ASoapySweepsAWindowWiderThanOneCaptureInSteps) {
  open();
  double const capture_hz = (0.8 * 61e6 / 2) - 230e3;
  double const span = 3.5 * capture_hz;
  double const start = 200e6;
  auto const report = written({{Id{"sweep.start"}, Value{start}}, {Id{"sweep.stop"}, Value{start + span}}});
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << "the wide window was not accepted as written";
  EXPECT_EQ(report.results[1].outcome, Outcome::applied);
  EXPECT_NEAR(real(values(), "sweep.span"), span, 1.0) << "the span was clamped instead of swept in steps";
  // each at least the near-LO strip below its sub-window's start
  std::size_t const writes_before = fake::fake().frequency_writes.size();
  acquire_until(1); // one stitched frame
  auto const &writes = fake::fake().frequency_writes;
  ASSERT_EQ(writes.size() - writes_before, 5U) << "the window was not swept in 5 steps";
  for(std::size_t const step : std::views::iota(std::size_t{0}, std::size_t{5})) {
    double const sub_start = start + (span * static_cast<double>(step) / 5.0);
    EXPECT_LE(writes[writes_before + step], sub_start - 6e6 + 1.0)
        << "step " << step << "'s LO is not at least the near-LO strip below its sub-window";
  }
}

TEST_F(Soapy, ASoapyTheSteppedTraceFrameAxisIsTheWindow) {
  open();
  double const capture_hz = (0.8 * 61e6 / 2) - 230e3;
  double const span = 3.5 * capture_hz;
  double const start = 200e6;
  (void)written({{Id{"sweep.start"}, Value{start}}, {Id{"sweep.stop"}, Value{start + span}}});
  // One bin per point, so that the count shows the tiling and not the detector's combining.
  (void)written({{Id{"sweep.points"}, Value{std::int64_t{32768}}}});
  acquire_until(1);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  auto const *grid = std::get_if<Grid>(&trace->x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(trace->x.unit, "Hz");
  EXPECT_TRUE(trace->overload); // full-scale blocks clip
  EXPECT_NEAR(grid->start, start, 1.0);
  EXPECT_NEAR(grid->stop, start + span, 1.0);
  EXPECT_EQ(grid->count, static_cast<std::uint32_t>(magnitude->size()));
  // the per-step crop summed over the steps
  auto const back = values();
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  EXPECT_EQ(grid->count, static_cast<std::uint32_t>(expected_stepped_points(start, span, 5, real(back, "rf.sample_rate"), fft_size, 6e6)));
}

TEST_F(Soapy, ASoapyASteppedToneLandsInTheRightBin) {
  // bin 5096 after the shift: in the 3rd sub-window at frame index 2 · (bins a step) + (5096 − the crop's first bin)
  fake::fake().tone_bin = 1000;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  double const capture_hz = (0.8 * 61e6 / 2) - 230e3;
  double const span = 3.5 * capture_hz;
  double const start = 200e6;
  (void)written({{Id{"sweep.start"}, Value{start}}, {Id{"sweep.stop"}, Value{start + span}}});
  // One bin per point.
  (void)written({{Id{"sweep.points"}, Value{std::int64_t{32768}}}});
  acquire_until(1);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  auto const back = values();
  double const rate = real(back, "rf.sample_rate");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  double const sub_width = span / 5.0;
  double const sub_start_2 = start + (2.0 * sub_width);
  auto const [k_first, k_last] = crop_bins(sub_start_2 - 6e6, rate, fft_size, sub_start_2, sub_start_2 + sub_width);
  auto const per_step = static_cast<std::size_t>(k_last - k_first + 1);
  auto const expected = (2 * per_step) + static_cast<std::size_t>(5096 - k_first);
  ASSERT_LT(expected, magnitude->size());
  EXPECT_NEAR((*magnitude)[expected], 0.0, 0.1) << "the tone in the 3rd sub-window is not at its bin";
}

TEST_F(Soapy, ASoapyTheSteppedFrameHoldsNoDcSpike) {
  // The LO sits at least the guard below its sub-window, so the spike's bin is outside every crop.
  fake::fake().dc_amplitude = 2.0;
  fake::fake().tone_bin = 1000;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  double const capture_hz = (0.8 * 61e6 / 2) - 230e3;
  double const span = 3.5 * capture_hz;
  (void)written({{Id{"sweep.start"}, Value{200e6}}, {Id{"sweep.stop"}, Value{200e6 + span}}});
  acquire_until(1);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  auto const peak = std::ranges::max_element(*magnitude);
  EXPECT_NEAR(*peak, 0.0, 0.1) << "the frame does not peak on the tone (0 dBFS)";
  EXPECT_LT(*peak, 3.0) << "a DC spike leaked into the stitched frame"; // the spike would read 20 · log10(2) = 6 dBFS
}

TEST_F(Soapy, ASoapyTheSteppedSweepReportsProgressRisingToOne) {
  open();
  double const capture_hz = (0.8 * 61e6 / 2) - 230e3;
  double const span = 3.5 * capture_hz;
  (void)written({{Id{"sweep.start"}, Value{200e6}}, {Id{"sweep.stop"}, Value{200e6 + span}}});
  acquire_until(1);
  auto const fractions = probe.reported_fractions();
  ASSERT_EQ(fractions.size(), 5U) << "the sweep did not report once per step";
  for(std::size_t const index : std::views::iota(std::size_t{0}, fractions.size())) {
    EXPECT_DOUBLE_EQ(fractions[index], static_cast<double>(index + 1) / 5.0) << "the progress fraction is not rising to 1";
  }
  EXPECT_DOUBLE_EQ(fractions.back(), 1.0);
}

TEST_F(Soapy, ASoapyALongSteppedSweepShowsTheStepsItHasDone) {
  auto opened = open_soapy(fake::make(), host, probe, poll_clock, "CF32", "lime");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device = std::move(*opened);
  probe.on_report = [this] { poll_clock.advance(100ms); }; // each step
  double const span = 3.5 * ((0.8 * 61e6 / 2) - 230e3);
  (void)written({{Id{"sweep.start"}, Value{200e6}}, {Id{"sweep.stop"}, Value{200e6 + span}}, {Id{"trace[1].mode"}, Value{std::string{"average"}}}});
  acquire_until(1);
  auto const whole = probe.last_trace_points();
  ASSERT_EQ(probe.running.size(), 4U) << "one after each step but the last";
  for(std::size_t const step : std::views::iota(std::size_t{0}, probe.running.size())) {
    Frame const &frame = probe.running[step];
    EXPECT_FALSE(frame.complete);
    auto const &points = std::get<std::vector<float>>(frame.channels[0].data);
    ASSERT_EQ(points.size(), whole.size());
    std::size_t const swept = frame.swept.value_or(0);
    EXPECT_NEAR(static_cast<double>(swept) / static_cast<double>(whole.size()), static_cast<double>(step + 1) / 5.0, 0.01);
    EXPECT_TRUE(std::ranges::none_of(points | std::views::take(swept), [](float point) { return std::isnan(point); }));
    EXPECT_TRUE(std::ranges::all_of(points | std::views::drop(swept), [](float point) { return std::isnan(point); }));
  }
}

TEST_F(Soapy, ASoapyMaxTracePointsCoercesTheRbw) {
  open_with_rectangle();
  // RBW 1 kHz would give 200e6 · 16384 / 61e6 = 53600 points, over the 32768 cap; the smallest that fits is FFT 8192, 7446.3 Hz.
  auto const report = written({{Id{"sweep.start"}, Value{200e6}}, {Id{"sweep.stop"}, Value{400e6}}, {Id{"rbw"}, Value{1e3}}});
  ASSERT_EQ(report.results.size(), 3U);
  EXPECT_EQ(report.results[2].outcome, Outcome::coerced) << "the RBW over the point cap was not coerced";
  ASSERT_TRUE(std::holds_alternative<double>(report.results[2].value));
  EXPECT_NEAR(std::get<double>(report.results[2].value), 61e6 / 8192.0, 1.0);
  acquire_until(1);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  EXPECT_LE(magnitude->size(), 32768U) << "the stitched frame exceeded max_trace_points";
}

TEST_F(Soapy, ASoapyCloseDuringASteppedSweepReturnsWithin200Ms) {
  auto opened = open_soapy(fake::make(), host, probe, clock, "CF32", "lime");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  double const capture_hz = (0.8 * 61e6 / 2) - 230e3;
  double const span = 3.5 * capture_hz;
  auto const report = (*opened)->write({{Id{"sweep.start"}, Value{200e6}}, {Id{"sweep.stop"}, Value{200e6 + span}}}, probe);
  ASSERT_TRUE(report.has_value()) << (report.has_value() ? "" : report.error().message);
  fake::fake().block_reads = true; // a step's read blocks; the close is seen within the read's timeout
  RunnerRecorder recorder;
  DeviceRunner runner{nullptr, std::move(*opened), std::make_unique<QuietHost>(), recorder, clock};
  runner.watch();
  wait_for_a_read();
  auto const start = std::chrono::steady_clock::now();
  runner.close();
  auto const elapsed = std::chrono::steady_clock::now() - start;
  EXPECT_LT(elapsed, rfbench::test_support::latency(200ms));
  fake::fake().release_reads();
}

TEST_F(Soapy, ASoapyAWriteDuringASteppedSweepDropsThePartialSweep) {
  open();
  double const capture_hz = (0.8 * 61e6 / 2) - 230e3;
  double const span = 3.5 * capture_hz;
  (void)written({{Id{"sweep.start"}, Value{200e6}}, {Id{"sweep.stop"}, Value{200e6 + span}}});
  // The runner reports a queued write as pause.
  probe.stop_after_reads(1, StopReason::pause);
  auto const dropped = dev().acquire(probe);
  EXPECT_TRUE(dropped.has_value()) << (dropped.has_value() ? "" : dropped.error().message);
  EXPECT_EQ(probe.trace_frames(), 0U) << "the partial sweep was delivered instead of dropped";
  probe.clear_stop();
  acquire_until(1);
  EXPECT_EQ(probe.trace_frames(), 1U);
}

TEST_F(Soapy, ASoapyTheSteppedSweepDeliversNoIqUntilTheWindowFitsOneCapture) {
  open();
  double const capture_hz = (0.8 * 61e6 / 2) - 230e3;
  double const span = 3.5 * capture_hz;
  (void)written({{Id{"sweep.start"}, Value{200e6}}, {Id{"sweep.stop"}, Value{200e6 + span}}});
  acquire_until(1);
  EXPECT_EQ(probe.iq_frames(), 0U) << "the stepped sweep delivered iq frames";
  EXPECT_EQ(probe.trace_frames(), 1U) << "the stepped sweep did not deliver one stitched frame";
  // A window that fits one capture resumes the iq stream.
  (void)written({{Id{"sweep.start"}, Value{200e6}}, {Id{"sweep.stop"}, Value{202e6}}});
  acquire_until(2);
  EXPECT_GT(probe.iq_frames(), 0U) << "the iq stream did not resume when the window fits one capture";
}

TEST_F(Soapy, ASoapySweepPointsAboveTheBinCountIsCoerced) {
  open();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  auto const back = values();
  auto const [first, last] =
      crop_bins(real(back, "rf.frequency"), real(back, "rf.sample_rate"), std::get<std::int64_t>(*find(back, "trace.fft_size")), 96e6, 104e6);
  std::int64_t const bins = last - first + 1;
  ASSERT_GT(bins, 101);
  // one bin per point
  auto const report = written({{Id{"sweep.points"}, Value{std::int64_t{bins + 1000}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::coerced);
  ASSERT_TRUE(std::holds_alternative<std::int64_t>(report.results[0].value));
  EXPECT_EQ(std::get<std::int64_t>(report.results[0].value), bins);
  EXPECT_EQ(std::get<std::int64_t>(*find(values(), "sweep.points")), bins);
  auto const applied = written({{Id{"sweep.points"}, Value{std::int64_t{150}}}});
  ASSERT_EQ(applied.results.size(), 1U);
  EXPECT_EQ(applied.results[0].outcome, Outcome::applied);
  acquire_trace_until(1);
  auto const points = probe.last_trace_points();
  ASSERT_EQ(points.size(), 150U);
}

TEST_F(Soapy, ASoapyTheDetectorCombinesTheBinsIntoThePoints) {
  // The tone sits between the point centres, not on the middle bin of its group of the 101 points; the floor is around −60 dBFS.
  fake::fake().noise_sigma = 0.03;
  fake::fake().tone_bin = 416;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  (void)written({{Id{"sweep.points"}, Value{std::int64_t{101}}}});
  auto const back = values();
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(real(back, "rf.frequency"), real(back, "rf.sample_rate"), fft_size, 96e6, 104e6);
  auto const bin_count = static_cast<std::size_t>(last - first + 1);
  std::size_t const tone = static_cast<std::size_t>((416 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  std::size_t const group = tone * 101 / bin_count; // the point whose group holds the tone's bin
  std::size_t const group_first = group * bin_count / 101;
  std::size_t const group_last = (group + 1) * bin_count / 101; // exclusive
  ASSERT_GT(bin_count, 101U);
  ASSERT_GE(tone, group_first);
  ASSERT_LT(tone, group_last);
  ASSERT_NE(group_first + ((group_last - group_first) / 2), tone) << "the tone sits on its group's middle bin";

  // the tone at 0 dBFS
  acquire_trace_until(1);
  auto const peak = probe.last_trace_points();
  ASSERT_EQ(peak.size(), 101U);
  EXPECT_NEAR(peak[group], 0.0, 0.1);

  // the floor
  (void)written({{Id{"detector"}, Value{std::string{"neg_peak"}}}});
  acquire_trace_until(2);
  auto const neg = probe.last_trace_points();
  ASSERT_EQ(neg.size(), 101U);
  EXPECT_LT(neg[group], -15.0F);

  // the group's middle bin misses the tone
  (void)written({{Id{"detector"}, Value{std::string{"sample"}}}});
  acquire_trace_until(3);
  auto const sample = probe.last_trace_points();
  ASSERT_EQ(sample.size(), 101U);
  EXPECT_LT(sample[group], -15.0F);

  // between the floor and the tone
  (void)written({{Id{"detector"}, Value{std::string{"rms"}}}});
  acquire_trace_until(4);
  auto const rms = probe.last_trace_points();
  ASSERT_EQ(rms.size(), 101U);
  EXPECT_GT(rms[group], -15.0F);
  EXPECT_LT(rms[group], -3.0F);
}

TEST_F(Soapy, ASoapyAWriteWhileIdleDoesNotSilenceTheNextRun) {
  open("lime");
  acquire_until_idle(1);
  fake::fake().stream_time_ns = 600'000'000'000; // ten minutes of receiving
  (void)written({{Id{"gain.tia"}, Value{3.0}}});
  std::size_t const before = probe.iq_frames();
  probe.stop_after_reads(static_cast<std::size_t>(fake::fake().read_count) + 100, StopReason::pause);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_GT(probe.iq_frames(), before);
}

TEST_F(Soapy, ASoapyARunAfterIdleStartsAnew) {
  open();
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  acquire_until_idle(2);
  auto const size = static_cast<std::size_t>(std::get<std::int64_t>(*find(values(), "trace.fft_size")));
  float const loud = std::ranges::max(probe.last_trace_points());
  fake::fake().max_read = size / 2;
  fake::fake().tone_period = size;
  probe.clear();
  probe.stop_after_reads(static_cast<std::size_t>(fake::fake().read_count) + 1, StopReason::idle); // half a block stays
  ASSERT_TRUE(dev().acquire(probe).has_value());
  probe.clear();
  fake::fake().tone_amplitude = 0.25;
  acquire_until(2);
  auto const frames = probe.frames();
  ASSERT_EQ(frames.front().stream, "iq");
  EXPECT_DOUBLE_EQ(std::get<Grid>(frames.front().x.points).start, 0.0);
  EXPECT_TRUE(std::ranges::all_of(std::get<std::vector<std::complex<float>>>(frames.front().channels.at(0).data), [](std::complex<float> sample) {
    return std::abs(std::abs(sample) - 0.25F) < 0.01F;
  })) << "the block holds samples of before the idle time";
  EXPECT_LT(std::ranges::max(probe.last_trace_points()), loud - 6) << "the max hold claims the time nobody received";
}

TEST_F(Soapy, ASoapyMaxHoldKeepsAToneThatIsGoneInLaterFrames) {
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  auto const back = values();
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(real(back, "rf.frequency"), real(back, "rf.sample_rate"), fft_size, 96e6, 104e6);
  std::size_t const tone = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  // The hold starts empty: its first frame is the raw frame.
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  acquire_trace_until(1);
  auto const held0 = probe.last_trace_points();
  ASSERT_EQ(held0.size(), static_cast<std::size_t>(last - first + 1));
  EXPECT_NEAR(held0[tone], 0.0, 0.1);
  fake::fake().tone_amplitude = 0.0;
  acquire_trace_until(2);
  auto const held = probe.last_trace_points();
  ASSERT_EQ(held.size(), held0.size());
  EXPECT_NEAR(held[tone], 0.0, 0.1) << "the max hold lost the tone";
  EXPECT_LT(held[(tone + 1) % held.size()], -20.0F) << "the held frame is not the floor away from the tone";
}

TEST_F(Soapy, ASoapyMinHoldKeepsTheLowestLevelAcrossFrames) {
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 0.0;
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  auto const back = values();
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(real(back, "rf.frequency"), real(back, "rf.sample_rate"), fft_size, 96e6, 104e6);
  std::size_t const tone = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"min_hold"}}}});
  acquire_trace_until(1);
  auto const held0 = probe.last_trace_points();
  ASSERT_EQ(held0.size(), static_cast<std::size_t>(last - first + 1));
  EXPECT_LT(held0[tone], -20.0F); // the first frame is the floor
  fake::fake().tone_amplitude = 1.0;
  acquire_trace_until(2);
  auto const held = probe.last_trace_points();
  ASSERT_EQ(held.size(), held0.size());
  EXPECT_LT(held[tone], -20.0F) << "the min hold kept the tone instead of the lower frames";
  // The tone is there: the held floor is the min hold's.
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"clear_write"}}}});
  acquire_trace_until(3);
  EXPECT_NEAR(probe.last_trace_points()[tone], 0.0, 0.1) << "the tone never appeared";
}

TEST_F(Soapy, ASoapyTheAverageLowersTheNoiseSpreadAndKeepsTheMean) {
  // Sigma 0.03 per I and Q: the bins around −60 dBFS.
  fake::fake().noise_sigma = 0.03;
  fake::fake().tone_amplitude = 0.0;
  open();
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"average"}}}});
  acquire_trace_until(1); // the first averaged frame is the raw frame
  auto const raw = probe.last_trace_points();
  ASSERT_GT(raw.size(), 100U);
  double const raw_spread = spread_db(raw);
  double const raw_mean = mean_power(raw);
  // the last one is the mean of a full window of 10
  acquire_trace_until(12);
  auto const averaged = probe.last_trace_points();
  ASSERT_EQ(averaged.size(), raw.size());
  EXPECT_LE(spread_db(averaged), raw_spread / 2.0) << "the average did not lower the floor's spread";
  EXPECT_NEAR(mean_power(averaged), raw_mean, 0.2 * raw_mean) << "the average moved the mean power";
}

TEST_F(Soapy, ASoapyAWindowWriteRestartsTheHoldAndAverage) {
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  auto const back = values();
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(real(back, "rf.frequency"), real(back, "rf.sample_rate"), fft_size, 96e6, 104e6);
  std::size_t const tone = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  // The window write raises the settings sequence, which restarts the hold.
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  acquire_trace_until(1);
  EXPECT_NEAR(probe.last_trace_points()[tone], 0.0, 0.1);
  fake::fake().tone_amplitude = 0.0;
  (void)written({{Id{"sweep.center"}, Value{101e6}}});
  acquire_trace_until(2);
  EXPECT_LT(probe.last_trace_points()[tone], -20.0F) << "the window write did not restart the max hold";
  // The same restart clears the average.
  fake::fake().tone_amplitude = 1.0;
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"average"}}}});
  acquire_trace_until(3);
  EXPECT_NEAR(probe.last_trace_points()[tone], 0.0, 0.1);
  fake::fake().tone_amplitude = 0.0;
  (void)written({{Id{"sweep.center"}, Value{102e6}}});
  acquire_trace_until(4);
  EXPECT_LT(probe.last_trace_points()[tone], -20.0F) << "the window write did not restart the average";
}

TEST_F(Soapy, ASoapyTheModeWriteRestartsTheHoldAndAverage) {
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  auto const back = values();
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(real(back, "rf.frequency"), real(back, "rf.sample_rate"), fft_size, 96e6, 104e6);
  std::size_t const tone = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  // The value does not change, so the settings sequence stays; the write itself restarts the hold.
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  acquire_trace_until(1);
  EXPECT_NEAR(probe.last_trace_points()[tone], 0.0, 0.1);
  fake::fake().tone_amplitude = 0.0;
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  acquire_trace_until(2);
  EXPECT_LT(probe.last_trace_points()[tone], -20.0F) << "the mode write did not restart the max hold";
  fake::fake().tone_amplitude = 1.0;
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"average"}}}});
  acquire_trace_until(3);
  EXPECT_NEAR(probe.last_trace_points()[tone], 0.0, 0.1);
  fake::fake().tone_amplitude = 0.0;
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"average"}}}});
  acquire_trace_until(4);
  EXPECT_LT(probe.last_trace_points()[tone], -20.0F) << "the mode write did not restart the average";
}

TEST_F(Soapy, ASoapyTheSteppedSweepWithMaxHoldKeepsTheTone) {
  fake::fake().tone_bin = 1000;
  fake::fake().tone_amplitude = 1.0;
  open_with_rectangle();
  double const capture_hz = (0.8 * 61e6 / 2) - 230e3;
  double const span = 3.5 * capture_hz;
  double const start = 200e6;
  (void)written({{Id{"sweep.start"}, Value{start}}, {Id{"sweep.stop"}, Value{start + span}}});
  // One bin per point.
  (void)written({{Id{"sweep.points"}, Value{std::int64_t{32768}}}});
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  acquire_trace_until(1); // the hold starts empty: the raw sweep
  auto const held0 = probe.last_trace_points();
  auto const back = values();
  double const rate = real(back, "rf.sample_rate");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  double const sub_width = span / 5.0;
  double const sub_start_2 = start + (2.0 * sub_width);
  auto const [k_first, k_last] = crop_bins(sub_start_2 - 6e6, rate, fft_size, sub_start_2, sub_start_2 + sub_width);
  auto const per_step = static_cast<std::size_t>(k_last - k_first + 1);
  auto const tone = (2 * per_step) + static_cast<std::size_t>(((1000 + fft_size / 2) % fft_size) - k_first);
  ASSERT_LT(tone, held0.size());
  EXPECT_NEAR(held0[tone], 0.0, 0.1);
  // the hold acts on the whole stitched frame
  fake::fake().tone_amplitude = 0.0;
  acquire_trace_until(2);
  auto const held = probe.last_trace_points();
  ASSERT_EQ(held.size(), held0.size());
  EXPECT_NEAR(held[tone], 0.0, 0.1) << "the stepped max hold lost the tone";
}

TEST_F(Soapy, ASoapyRefLevelAndDisplayRangeArePluginSideValues) {
  open();
  auto const opened = values();
  EXPECT_DOUBLE_EQ(real(opened, "ref_level"), 0.0);
  EXPECT_DOUBLE_EQ(real(opened, "display.range"), 100.0);
  acquire_until(1);
  auto const sequence = probe.frames()[0].settings_sequence;
  // not shapes_data: the settings sequence stays
  auto const report = written({{Id{"ref_level"}, Value{-30.0}}, {Id{"display.range"}, Value{80.0}}});
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id;
  }
  EXPECT_EQ(report.settings_sequence, sequence) << "a display write rose the settings sequence";
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "ref_level"), -30.0);
  EXPECT_DOUBLE_EQ(real(back, "display.range"), 80.0);
  // the stream did not restart
  acquire_until(2);
  EXPECT_EQ(probe.frames().back().settings_sequence, sequence);
}

TEST_F(Soapy, ASoapyTheFirstAcquireReportsTheSettingsItSends) {
  open();
  auto const opened = values();
  acquire_until(1);
  auto const reports = probe.changed_reports();
  ASSERT_FALSE(reports.empty());
  auto const *const rate = find(reports[0], "rf.sample_rate");
  ASSERT_NE(rate, nullptr) << "the open left the device's own rate";
  EXPECT_NE(std::get<double>(*rate), real(opened, "rf.sample_rate"));
  EXPECT_DOUBLE_EQ(std::get<double>(*rate), real(values(), "rf.sample_rate"));
}

TEST_F(Soapy, ASoapyAWideWindowNarrowsToWhatItsStepsReach) {
  open();
  auto const report = written({{Id{"sweep.center"}, Value{5.9e9}}, {Id{"sweep.span"}, Value{1e9}}});
  EXPECT_EQ(report.results[1].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[1].value), 200e6) << "up to 6 GHz, around the written center";
  EXPECT_DOUBLE_EQ(real(values(), "sweep.center"), 5.9e9);
}

TEST_F(Soapy, ASoapyTheWholeRangeLeavesTheLoItsPlace) {
  open();
  auto const report = written({{Id{"sweep.start"}, Value{70e6}}, {Id{"sweep.stop"}, Value{6e9}}});
  EXPECT_EQ(report.results[0].outcome, Outcome::coerced);
  EXPECT_NEAR(real(values(), "sweep.start"), 76e6, 1e6);
  EXPECT_NEAR(real(values(), "sweep.stop"), 5.994e9, 1e6);
}

TEST_F(Soapy, ASoapyAnEdgeOutsideTheRangeDoesNotPullTheOtherOne) {
  open();
  (void)written({{Id{"sweep.center"}, Value{70e6}}}); // one capture reaches below the lowest LO
  ASSERT_LT(real(values(), "sweep.start"), 70e6);
  (void)written({{Id{"sweep.stop"}, Value{72e6}}});
  EXPECT_DOUBLE_EQ(real(values(), "sweep.start"), 70e6);
  EXPECT_DOUBLE_EQ(real(values(), "sweep.center"), 71e6);
}

TEST_F(Soapy, ASoapyAnotherFftWindowKeepsTheRbw) {
  open();
  acquire_until(1);
  auto const before = real(values(), "rbw");
  (void)written({{Id{"trace.window"}, Value{std::string{"blackman_harris"}}}});
  auto const after = values();
  EXPECT_NEAR(real(after, "rbw"), before, before / 2);
  acquire_until_idle(1);
  acquire_until(probe.frames().size() + 1);
  EXPECT_DOUBLE_EQ(real(values(), "rf.sample_rate"), real(after, "rf.sample_rate")) << "the stream took other settings than the write";
}

// Halfway between two bins the rectangle window loses 3.9 dB.
TEST_F(Soapy, ASoapyAToneBetweenTwoBinsReadsItsLevelWithTheFlatTopWindow) {
  open();
  (void)written({{Id{"sweep.start"}, Value{99e6}}, {Id{"sweep.stop"}, Value{101e6}}});
  auto const sweep = [this] {
    auto const before = probe.frames();
    acquire_trace_until(static_cast<std::size_t>(std::ranges::count(before, Id{"trace"}, &Frame::stream)) + 1);
  };
  auto const highest = [&](char const *window) {
    (void)written({{Id{"trace.window"}, Value{std::string{window}}}});
    sweep(); // tunes
    auto const back = values();
    auto const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
    fake::fake().tone_period = static_cast<std::size_t>(2 * fft_size);
    fake::fake().tone_position = 0;
    fake::fake().tone_bin = (2 * zero_span_tone_bin(real(back, "rf.frequency"), real(back, "rf.sample_rate"), fft_size, 100e6)) + 1;
    sweep();
    auto const frames = probe.frames();
    auto const last = std::ranges::find_last(frames, Id{"trace"}, &Frame::stream);
    return *std::ranges::max_element(std::get<std::vector<float>>(last.front().channels[0].data));
  };
  EXPECT_NEAR(highest("rectangle"), -3.9, 0.2);
  EXPECT_NEAR(highest("flat_top"), 0, 0.05);
}

TEST_F(Soapy, ASoapyCenterAndSpanKeepEachOther) {
  open_with_rectangle(); // the window 99–101 MHz
  (void)written({{Id{"sweep.center"}, Value{200e6}}});
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "sweep.start"), 199e6) << "center did not keep the span";
  EXPECT_DOUBLE_EQ(real(back, "sweep.stop"), 201e6);
  (void)written({{Id{"sweep.span"}, Value{4e6}}});
  auto const wider = values();
  EXPECT_DOUBLE_EQ(real(wider, "sweep.start"), 198e6) << "span did not keep the center";
  EXPECT_DOUBLE_EQ(real(wider, "sweep.stop"), 202e6);
  (void)written({{Id{"sweep.start"}, Value{197e6}}});
  auto const moved = values();
  EXPECT_DOUBLE_EQ(real(moved, "sweep.stop"), 202e6) << "start did not keep the stop";
  EXPECT_DOUBLE_EQ(real(moved, "sweep.span"), 5e6);
  (void)written({{Id{"sweep.stop"}, Value{203e6}}});
  auto const moved2 = values();
  EXPECT_DOUBLE_EQ(real(moved2, "sweep.start"), 197e6) << "stop did not keep the start";
  EXPECT_DOUBLE_EQ(real(moved2, "sweep.span"), 6e6);
  // onto the written edge, span 0
  auto const report = written({{Id{"sweep.start"}, Value{210e6}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::coerced);
  auto const collapsed = values();
  EXPECT_DOUBLE_EQ(real(collapsed, "sweep.span"), 0.0);
  EXPECT_DOUBLE_EQ(real(collapsed, "sweep.center"), 210e6);
  // a later edge that lands as written ends the collapse
  auto const ends = written({{Id{"sweep.stop"}, Value{212e6}}});
  ASSERT_EQ(ends.results.size(), 1U);
  EXPECT_EQ(ends.results[0].outcome, Outcome::applied);
  auto const reopened = values();
  EXPECT_DOUBLE_EQ(real(reopened, "sweep.start"), 210e6);
  EXPECT_DOUBLE_EQ(real(reopened, "sweep.stop"), 212e6);
  // the LO stays where the last write placed it
  auto const rejected = write({{Id{"sweep.span"}, Value{-1.0}}});
  ASSERT_TRUE(rejected.has_value()) << rejected.error().message;
  ASSERT_EQ(rejected->results.size(), 1U);
  EXPECT_EQ(rejected->results[0].outcome, Outcome::rejected);
  EXPECT_NE(rejected->results[0].message.find("window must end above its start"), std::string::npos) << rejected->results[0].message;
  EXPECT_NEAR(fake::fake().frequency, 210e6 - 150e3 - (8 * real(reopened, "rbw")), 1e-3) << "the rejected write touched the device";
}

TEST_F(Soapy, ASoapyDerivesTheRateAboveARangeGap) {
  open_with_rectangle();
  // The range has a gap between 20 MHz and 20 MHz + 1. Span 7771875.2 Hz with 2048 points needs 2 · (7771875.2 + 228125) / 0.8 =
  // 20000000.5 Hz, inside the gap: the next range above serves.
  (void)written({{Id{"sweep.span"}, Value{7771875.2}}});
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "rf.sample_rate"), 20e6 + 1);
}

TEST_F(Soapy, ASoapyMakesNoTransmitCall) {
  open();
  Values const changes{{Id{"sweep.center"}, Value{200e6}},
                       {Id{"sweep.span"}, Value{4e6}},
                       {Id{"rbw"}, Value{20e3}},
                       {Id{"gain"}, Value{30.0}},
                       {Id{"gain.lna"}, Value{10.0}},
                       {Id{"antenna"}, Value{std::string{"lnaw"}}},
                       {Id{"receiver"}, Value{std::string{"rx2"}}}, // the receiver write rebuilds the stream
                       {Id{"trace.window"}, Value{std::string{"hann"}}},
                       {Id{"rf.sample_rate.auto"}, Value{false}},
                       {Id{"rf.bandwidth.auto"}, Value{false}},
                       {Id{"rf.sample_rate"}, Value{10e6}},
                       {Id{"rf.bandwidth"}, Value{2e6}},
                       {Id{"rf.oversampling"}, Value{std::int64_t{4}}},
                       {Id{"rf.gfir"}, Value{true}},
                       {Id{"rf.dc_offset_mode"}, Value{true}},
                       {Id{"rf.dc_offset.re"}, Value{0.1}},
                       {Id{"rf.dc_offset.im"}, Value{-0.1}},
                       {Id{"rf.iq_balance.re"}, Value{1.0}},
                       {Id{"rf.iq_balance.im"}, Value{0.0}},
                       {Id{"clock.source"}, Value{std::string{"external"}}},
                       {Id{"clock.reference_rate"}, Value{40e6}}};
  (void)written(changes);
  acquire_until(2);
  EXPECT_EQ(fake::fake().tx_writes(), std::vector<std::string>{}) << "a transmit call without the output switched on";
  EXPECT_TRUE(fake::fake().every_setup_skips_calibration()) << "a stream was set up without skipCal";
}

TEST_F(Soapy, ASoapyCoercesWindowEdgesOutsideTheFrequencyRange) {
  open();
  auto const low = write({{Id{"sweep.start"}, Value{1e6}}});
  ASSERT_TRUE(low.has_value());
  ASSERT_EQ(low->results.size(), 1U);
  EXPECT_EQ(low->results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(low->results[0].value), 70e6); // the device's lowest frequency
  // A stop alone at the top of the range would leave the LO no room outside the window and reject it.
  auto const high = write({{Id{"sweep.start"}, Value{100e6}}, {Id{"sweep.stop"}, Value{7e9}}});
  ASSERT_TRUE(high.has_value());
  ASSERT_EQ(high->results.size(), 2U);
  EXPECT_EQ(high->results[1].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(high->results[1].value), 6e9); // the device's highest frequency
  // the LO moved off the 98.77 MHz of the open's window
  EXPECT_NE(fake::fake().frequency, 98.77e6);
}

TEST_F(Soapy, ASoapyCoercesNumbersOutsideTheRanges) {
  open();
  auto const gain = write({{Id{"gain"}, Value{80.0}}});
  ASSERT_TRUE(gain.has_value());
  EXPECT_EQ(gain->results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(gain->results[0].value), 72.0); // the device's highest gain
  EXPECT_DOUBLE_EQ(real(values({"gain"}), "gain"), 72.0);

  auto const points = write({{Id{"sweep.points"}, Value{std::int64_t{0}}}});
  ASSERT_TRUE(points.has_value());
  EXPECT_EQ(points->results[0].outcome, Outcome::coerced);
  EXPECT_EQ(std::get<std::int64_t>(points->results[0].value), 1);

  auto const count = write({{Id{"trace[1].average_count"}, Value{std::int64_t{2000}}}});
  ASSERT_TRUE(count.has_value());
  EXPECT_EQ(count->results[0].outcome, Outcome::coerced);
  EXPECT_EQ(std::get<std::int64_t>(count->results[0].value), 1000);
}

TEST_F(Soapy, ASoapyRejectsWritesToReadOnlyParameters) {
  open();
  // rf.rssi: see ASoapyFrequencyCorrectionAndRssiViaLibiio.
  auto const report = write({{Id{"info.serial"}, Value{std::string{"9"}}},
                             {Id{"rf.frequency"}, Value{200e6}},
                             {Id{"trace.fft_size"}, Value{std::int64_t{2048}}},
                             {Id{"clock.master_rate"}, Value{50e6}},
                             {Id{"status.temperature"}, Value{40.0}}});
  ASSERT_TRUE(report.has_value()) << report.error().message;
  ASSERT_EQ(report->results.size(), 5U);
  for(auto const &result : report->results) {
    EXPECT_EQ(result.outcome, Outcome::rejected) << result.id;
    EXPECT_NE(result.message.find("read-only"), std::string::npos) << result.message;
  }
  EXPECT_DOUBLE_EQ(fake::fake().frequency, 100e6) << "a read-only write touched the device";
}

TEST_F(Soapy, ASoapyIdleStopsTheHardwareStream) {
  open();
  acquire_until(2);
  // idle deactivates the stream without closing it
  EXPECT_EQ(fake::fake().activate_count, 1);
  acquire_until_idle(4);
  auto const deactivated = std::ranges::count_if(fake::fake().calls(), [](fake::Call const &call) { return call.method == "deactivate_stream"; });
  EXPECT_EQ(deactivated, 1);
  // no second setup_stream
  probe.pause_after_frames(6);
  auto result = dev().acquire(probe);
  ASSERT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  EXPECT_EQ(fake::fake().activate_count, 2);
  EXPECT_EQ(fake::fake().setup_count, 1);
  EXPECT_GE(probe.frames().size(), 5U); // a frame arrived after the re-activation
}

TEST_F(Soapy, ASoapyRateWriteDoesNotRebuildTheStream) {
  open();
  acquire_until(1); // the first acquire set up and activated the stream
  // 5.575 → 10.575 MS/s; SoapyLMS7 restarts its own streams in setSampleRate, so the plugin does not rebuild
  (void)written({{Id{"sweep.span"}, Value{4e6}}});
  EXPECT_GT(real(values(), "rf.sample_rate"), 10e6) << "the window write did not move the rate";
  EXPECT_EQ(fake::fake().setup_count, 1) << "the rate write rebuilt the stream";
  EXPECT_EQ(fake::fake().activate_count, 1) << "the rate write activated a second stream";
}

TEST_F(Soapy, ASoapyReceiverWriteRebuildsTheSchemaOfTheNewChannel) {
  open();
  ASSERT_EQ(find_param(dev().schema(), "gain.vga"), nullptr) << "the first channel has no VGA element";
  auto const report = written({{Id{"receiver"}, Value{std::string{"rx2"}}}});
  EXPECT_TRUE(report.schema_changed) << "the write changed the schema and did not say so";
  Schema const schema = dev().schema();
  EXPECT_NE(find_param(schema, "gain.vga"), nullptr) << "the new channel's gain element is missing";
  auto const *antenna = find_param(schema, "antenna");
  ASSERT_NE(antenna, nullptr);
  EXPECT_EQ(antenna->choices.size(), 4U) << "the new channel's antennas are missing";
  EXPECT_EQ(std::get<std::string>(*find(values(), "receiver")), "rx2");
}

TEST_F(Soapy, ASoapyWriteWhileIdleKeepsTheStreamIdle) {
  open();
  acquire_until_idle(2); // the stream is deactivated, nobody watches
  int const activates = fake::fake().activate_count;
  (void)written({{Id{"receiver"}, Value{std::string{"rx2"}}}}); // a receiver write rebuilds the stream
  EXPECT_EQ(fake::fake().setup_count, 2) << "the rebuild did not set the stream up again";
  EXPECT_EQ(fake::fake().activate_count, activates) << "a rebuild while idle activated the stream";
  probe.pause_after_frames(probe.frames().size() + 1);
  auto const result = dev().acquire(probe);
  ASSERT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  EXPECT_EQ(fake::fake().activate_count, activates + 1) << "the next acquire did not re-activate the stream";
}

TEST_F(Soapy, ASoapyDriverRejectsABadAddress) {
  SoapyDriver driver;
  // rejected before the SoapySDR call
  EXPECT_EQ(driver.open("fsh:/dev/null", host, probe).error().code, Code::invalid_argument);
  EXPECT_EQ(driver.open("soapy:bogus=1", host, probe).error().code, Code::invalid_argument);
  EXPECT_EQ(driver.open("soapy:driver=lime?extra=1", host, probe).error().code, Code::invalid_argument);
  EXPECT_EQ(driver.open("soapy:", host, probe).error().code, Code::invalid_argument);
  // A driver the plugin does not list is rejected before any device is made.
  auto const unlisted = driver.open("soapy:driver=audio", host, probe);
  ASSERT_FALSE(unlisted.has_value());
  EXPECT_EQ(unlisted.error().code, Code::invalid_argument);
  EXPECT_NE(unlisted.error().message.find("audio"), std::string::npos) << unlisted.error().message;
}

TEST_F(Soapy, ASoapyCloseDuringAReadStreamReturnsWithin200Ms) {
  fake::fake().block_reads = true; // read_stream waits out its timeout instead of returning data
  auto opened = open_soapy(fake::make(), host, probe, clock, "CF32", "lime");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  RunnerRecorder recorder;
  DeviceRunner runner{nullptr, std::move(*opened), std::make_unique<QuietHost>(), recorder, clock};
  runner.watch();
  wait_for_a_read();
  auto const start = std::chrono::steady_clock::now();
  runner.close();
  auto const elapsed = std::chrono::steady_clock::now() - start;
  EXPECT_LT(elapsed, rfbench::test_support::latency(200ms));
  fake::fake().release_reads();
}

TEST_F(Soapy, ASoapyFixedSampleRateConstrainsTheSpan) {
  open_with_rectangle();
  fake::fake().frequency_writes.clear();
  (void)written({{Id{"rf.sample_rate.auto"}, Value{false}}, {Id{"rf.sample_rate"}, Value{10e6}}});
  ASSERT_DOUBLE_EQ(real(values(), "rf.sample_rate"), 10e6);
  // clamped, never stepped: 0.4 · rate − guard around the same center; the guard is 150 kHz and 8 bins of 10 MHz / 1024
  auto const report = written({{Id{"sweep.center"}, Value{200e6}}, {Id{"sweep.span"}, Value{30e6}}});
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_EQ(report.results[1].outcome, Outcome::coerced) << report.results[1].message;
  constexpr double widest = (0.4 * 10e6) - 228125;
  EXPECT_DOUBLE_EQ(real(values(), "sweep.span"), widest);
  EXPECT_DOUBLE_EQ(real(values(), "sweep.center"), 200e6);  // the center stays
  EXPECT_DOUBLE_EQ(real(values(), "rf.sample_rate"), 10e6); // the fixed rate, not a derived one
  // two setFrequency calls, not a sweep's steps
  acquire_trace_until(1);
  EXPECT_EQ(fake::fake().frequency_writes.size(), 2U);
  auto const frames = probe.frames();
  auto const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  auto const *grid = std::get_if<Grid>(&trace->x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_DOUBLE_EQ(grid->start, 200e6 - (widest / 2)); // the clamped window
  EXPECT_DOUBLE_EQ(grid->stop, 200e6 + (widest / 2));
}

TEST_F(Soapy, ASoapySampleRateWriteTurnsTheAutoOffAndApplies) {
  open();
  auto const report = written({{Id{"rf.sample_rate"}, Value{10e6}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[0].value), 10e6);
  EXPECT_DOUBLE_EQ(real(values(), "rf.sample_rate"), 10e6);
  EXPECT_EQ(std::get<bool>(*find(values(), "rf.sample_rate.auto")), false);
  EXPECT_DOUBLE_EQ(real(values(), "sweep.span"), 2e6);
}

TEST_F(Soapy, ASoapySampleRateOutsideTheRangeIsCoerced) {
  open();
  auto const high = written({{Id{"rf.sample_rate"}, Value{100e6}}});
  ASSERT_EQ(high.results.size(), 1U);
  EXPECT_EQ(high.results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(high.results[0].value), 61e6); // the device's highest rate
  auto const low = written({{Id{"rf.sample_rate"}, Value{0.5}}});
  EXPECT_EQ(low.results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(low.results[0].value), 1.0); // the device's lowest rate
}

// The LMS7002M now and then cannot tune its filter at one bandwidth: the next wider one serves; a device that takes neither rejects
// the write.
TEST_F(Soapy, AReceiveFilterThatDoesNotTuneGetsTheNextWiderOne) {
  open();
  (void)written({{Id{"rf.bandwidth.auto"}, Value{false}}});
  fake::fake().untunable = { 5e6 };
  auto const report = written({{Id{"rf.bandwidth"}, Value{5e6}}});
  EXPECT_EQ(report.results.at(0).outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values(), "rf.bandwidth"), 6e6);
  fake::fake().untunable = { 7e6, 7e6 * 1.2 };
  EXPECT_EQ(written({{Id{"rf.bandwidth"}, Value{7e6}}}).results.at(0).outcome, Outcome::rejected);
}

TEST_F(Soapy, ASoapyFixedBandwidthIsWrittenAndReadBack) {
  open();
  (void)written({{Id{"rf.bandwidth.auto"}, Value{false}}, {Id{"rf.bandwidth"}, Value{5e6}}});
  ASSERT_DOUBLE_EQ(real(values(), "rf.bandwidth"), 5e6);
  EXPECT_DOUBLE_EQ(fake::fake().bandwidth, 5e6); // the device holds it
  auto const report = written({{Id{"rf.bandwidth"}, Value{50e6}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(std::get<double>(report.results[0].value), 28e6); // the device's highest bandwidth
  // The fixed bandwidth constrains neither the window nor the rate.
  EXPECT_DOUBLE_EQ(real(values(), "sweep.span"), 2e6);
}

TEST_F(Soapy, ASoapyOversamplingWritesReadsBackAndRejectsOtherValues) {
  open();
  auto const report = written({{Id{"rf.oversampling"}, Value{std::int64_t{4}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(std::get<std::int64_t>(report.results[0].value), 4);
  EXPECT_EQ(std::get<std::int64_t>(*find(values(), "rf.oversampling")), 4);
  ASSERT_EQ(fake::fake().setting_writes.size(), 1U);
  EXPECT_EQ(fake::fake().setting_writes[0].first, "OVERSAMPLING");
  EXPECT_EQ(fake::fake().setting_writes[0].second, "4");
  auto const bad = write({{Id{"rf.oversampling"}, Value{std::int64_t{3}}}});
  ASSERT_TRUE(bad.has_value());
  EXPECT_EQ(bad->results[0].outcome, Outcome::rejected);
}

TEST_F(Soapy, ASoapyGfirWriteReadsBack) {
  open();
  auto const on_report = written({{Id{"rf.gfir"}, Value{true}}});
  ASSERT_EQ(on_report.results.size(), 1U);
  EXPECT_EQ(on_report.results[0].outcome, Outcome::applied) << on_report.results[0].message;
  EXPECT_TRUE(std::get<bool>(*find(values(), "rf.gfir")));
  ASSERT_FALSE(fake::fake().setting_writes.empty());
  EXPECT_EQ(fake::fake().setting_writes.back().first, "ENABLE_GFIR_LPF");
  EXPECT_EQ(fake::fake().setting_writes.back().second, std::to_string(real(values(), "rf.bandwidth")));
  auto const off = written({{Id{"rf.gfir"}, Value{false}}});
  EXPECT_EQ(off.results[0].outcome, Outcome::applied);
  EXPECT_FALSE(std::get<bool>(*find(values(), "rf.gfir")));
  EXPECT_EQ(fake::fake().setting_writes.back().first, "DISABLE_GFIR_LPF");
}

TEST_F(Soapy, ASoapyDcOffsetModeWriteReadsBack) {
  open("plutosdr");
  auto const report = written({{Id{"rf.dc_offset_mode"}, Value{true}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_TRUE(std::get<bool>(*find(values(), "rf.dc_offset_mode")));
  EXPECT_TRUE(fake::fake().dc_offset_mode_auto);
  // The Pluto over ip: bb_dc_offset_tracking_en and rf_dc_offset_tracking_en together.
  fake::fake().set_pluto();
  fake::fake().iio_present = true;
  fake::fake().iio_attrs["ad9361-phy.bb_dc_offset_tracking_en"] = "false";
  fake::fake().iio_attrs["ad9361-phy.rf_dc_offset_tracking_en"] = "false";
  open("plutosdr");
  auto const pluto = written({{Id{"rf.dc_offset_mode"}, Value{true}}});
  ASSERT_EQ(pluto.results.size(), 1U);
  EXPECT_EQ(pluto.results[0].outcome, Outcome::applied) << pluto.results[0].message;
  EXPECT_TRUE(std::get<bool>(*find(values(), "rf.dc_offset_mode")));
  EXPECT_EQ(fake::fake().iio_attrs["ad9361-phy.bb_dc_offset_tracking_en"], "true");
  EXPECT_EQ(fake::fake().iio_attrs["ad9361-phy.rf_dc_offset_tracking_en"], "true");
}

TEST_F(Soapy, ASoapyManualDcOffsetAndIqBalanceRoundTrip) {
  open();
  auto const dc_report = written({{Id{"rf.dc_offset.re"}, Value{0.3}}, {Id{"rf.dc_offset.im"}, Value{-0.4}}});
  ASSERT_EQ(dc_report.results.size(), 2U);
  EXPECT_EQ(dc_report.results[0].outcome, Outcome::applied);
  EXPECT_EQ(dc_report.results[1].outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(real(values(), "rf.dc_offset.re"), 0.3);
  EXPECT_DOUBLE_EQ(real(values(), "rf.dc_offset.im"), -0.4);
  EXPECT_DOUBLE_EQ(fake::fake().dc_offset.real(), 0.3);
  EXPECT_DOUBLE_EQ(fake::fake().dc_offset.imag(), -0.4);
  auto const iq_report = written({{Id{"rf.iq_balance.re"}, Value{1.2}}, {Id{"rf.iq_balance.im"}, Value{0.5}}});
  EXPECT_EQ(iq_report.results[0].outcome, Outcome::applied);
  EXPECT_EQ(iq_report.results[1].outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(fake::fake().iq_balance.real(), 1.2);
  EXPECT_DOUBLE_EQ(fake::fake().iq_balance.imag(), 0.5);
}

TEST_F(Soapy, ASoapyAgcModeOnThePluto) {
  // Over usb: manual and slow_attack only.
  fake::fake().set_pluto();
  open("plutosdr");
  Schema const usb_schema = dev().schema();
  auto const *agc = find_param(usb_schema, "agc.mode");
  ASSERT_NE(agc, nullptr);
  ASSERT_EQ(agc->choices.size(), 2U);
  EXPECT_EQ(agc->choices[0].id, "manual");
  EXPECT_EQ(agc->choices[1].id, "slow_attack");
  auto const report = written({{Id{"agc.mode"}, Value{std::string{"slow_attack"}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(std::get<std::string>(*find(values(), "agc.mode")), "slow_attack");
  EXPECT_TRUE(fake::fake().gain_mode_auto);
  // Over ip: all four choices.
  fake::fake().set_pluto();
  fake::fake().iio_present = true;
  fake::fake().iio_attrs["ad9361-phy.voltage0.gain_control_mode"] = "manual";
  open("plutosdr");
  Schema const ip_schema = dev().schema();
  agc = find_param(ip_schema, "agc.mode");
  ASSERT_NE(agc, nullptr);
  ASSERT_EQ(agc->choices.size(), 4U);
  auto const fast = written({{Id{"agc.mode"}, Value{std::string{"fast_attack"}}}});
  EXPECT_EQ(fast.results[0].outcome, Outcome::applied) << fast.results[0].message;
  EXPECT_EQ(fake::fake().iio_attrs["ad9361-phy.voltage0.gain_control_mode"], "fast_attack");
  EXPECT_EQ(std::get<std::string>(*find(values(), "agc.mode")), "fast_attack");
}

TEST_F(Soapy, ASoapyClockSourceAndReferenceRate) {
  open("plutosdr");
  auto const source = written({{Id{"clock.source"}, Value{std::string{"external"}}}});
  ASSERT_EQ(source.results.size(), 1U);
  EXPECT_EQ(source.results[0].outcome, Outcome::applied) << source.results[0].message;
  EXPECT_EQ(std::get<std::string>(*find(values(), "clock.source")), "external");
  EXPECT_EQ(fake::fake().clock_source, "external");
  auto const rate = written({{Id{"clock.reference_rate"}, Value{40e6}}});
  EXPECT_EQ(rate.results[0].outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(fake::fake().reference_clock_rate, 40e6);
  auto const master = write({{Id{"clock.master_rate"}, Value{50e6}}});
  ASSERT_TRUE(master.has_value());
  EXPECT_EQ(master->results[0].outcome, Outcome::rejected);
  // The Pluto's module has no clocking.
  fake::fake().set_pluto();
  open("plutosdr");
  Schema const pluto_schema = dev().schema();
  EXPECT_EQ(find_param(pluto_schema, "clock.source"), nullptr);
  EXPECT_EQ(find_param(pluto_schema, "clock.reference_rate"), nullptr);
  EXPECT_EQ(find_param(pluto_schema, "clock.master_rate"), nullptr);
}

TEST_F(Soapy, ASoapyFrequencyCorrectionAndRssiViaLibiio) {
  fake::fake().set_pluto();
  fake::fake().iio_present = true;
  fake::fake().iio_attrs["ad9361-phy.xo_correction"] = "0";
  fake::fake().iio_attrs["ad9361-phy.quadrature_tracking_en"] = "false";
  fake::fake().iio_attrs["ad9361-phy.voltage0.rssi"] = "-50";
  open("plutosdr");
  auto const correction = written({{Id{"rf.freq_correction"}, Value{12.5}}});
  ASSERT_EQ(correction.results.size(), 1U);
  EXPECT_EQ(correction.results[0].outcome, Outcome::applied) << correction.results[0].message;
  EXPECT_DOUBLE_EQ(real(values(), "rf.freq_correction"), 12.5);
  EXPECT_EQ(fake::fake().iio_attrs["ad9361-phy.xo_correction"], std::to_string(12.5));
  auto const tracking = written({{Id{"rf.iq_tracking"}, Value{true}}});
  EXPECT_EQ(tracking.results[0].outcome, Outcome::applied);
  EXPECT_TRUE(std::get<bool>(*find(values(), "rf.iq_tracking")));
  EXPECT_EQ(fake::fake().iio_attrs["ad9361-phy.quadrature_tracking_en"], "true");
  // The rssi of ad9361-phy voltage0.
  EXPECT_DOUBLE_EQ(real(values(), "rf.rssi"), -50.0);
  auto const rssi = write({{Id{"rf.rssi"}, Value{-40.0}}});
  ASSERT_TRUE(rssi.has_value());
  EXPECT_EQ(rssi->results[0].outcome, Outcome::rejected);
  EXPECT_NE(rssi->results[0].message.find("read-only"), std::string::npos);
}

TEST_F(Soapy, ASoapyLibiioParametersAreAbsentOverUsb) {
  // the usb transport: no libiio context
  fake::fake().set_pluto();
  open("plutosdr");
  Schema const schema = dev().schema();
  EXPECT_EQ(find_param(schema, "rf.freq_correction"), nullptr);
  EXPECT_EQ(find_param(schema, "rf.rssi"), nullptr);
  EXPECT_EQ(find_param(schema, "rf.iq_tracking"), nullptr);
  EXPECT_EQ(find_param(schema, "rf.dc_offset_mode"), nullptr);
  auto const *agc = find_param(schema, "agc.mode");
  ASSERT_NE(agc, nullptr);
  EXPECT_EQ(agc->choices.size(), 2U) << "the module carries manual and slow_attack on both transports";
}

TEST_F(Soapy, ASoapyStatusSensorsAreReadAndPoll) {
  open("plutosdr");
  Schema const schema = dev().schema();
  auto const *temperature = find_param(schema, "status.temperature");
  ASSERT_NE(temperature, nullptr);
  EXPECT_EQ(temperature->type, Type::real);
  EXPECT_EQ(temperature->unit, "°C"); // the device's "C" mapped
  auto const *clock_locked = find_param(schema, "status.clock_locked");
  ASSERT_NE(clock_locked, nullptr);
  EXPECT_EQ(clock_locked->type, Type::boolean);
  EXPECT_NE(find_param(schema, "status.lo_locked"), nullptr);
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "status.temperature"), 35.0);
  EXPECT_EQ(std::get<bool>(*find(back, "status.clock_locked")), true);
  EXPECT_EQ(std::get<bool>(*find(back, "status.lo_locked")), true);
  // The settings sequence does not rise.
  device.reset();
  auto opened = open_soapy(fake::make(), host, probe, poll_clock, "CF32", "plutosdr");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device = std::move(*opened);
  probe.pause_after_frames(1);
  auto result = dev().acquire(probe);
  ASSERT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  auto const reports = probe.changed_reports();
  ASSERT_EQ(reports.size(), 2U); // the settings the stream starts with, then every sensor
  EXPECT_EQ(reports[1].size(), 3U);
  fake::fake().sensor_values["lms7_temp"] = "36.5";
  poll_clock.advance(std::chrono::duration_cast<std::chrono::nanoseconds>(1100ms));
  probe.pause_after_frames(probe.frames().size() + 1); // one more frame, so the loop runs and polls
  result = dev().acquire(probe);
  ASSERT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  auto const after = probe.changed_reports();
  ASSERT_EQ(after.size(), 3U);
  ASSERT_EQ(after[2].size(), 1U);
  EXPECT_EQ(after[2][0].first, Id{"status.temperature"});
  EXPECT_DOUBLE_EQ(std::get<double>(after[2][0].second), 36.5);
  auto const frames = probe.frames();
  ASSERT_FALSE(frames.empty());
  EXPECT_EQ(probe.changed_sequences(), (std::vector<std::uint64_t>(3, frames[0].settings_sequence)));
  device.reset();
  probe.clear_stop(); // the pause script of the poll acquires would cancel the open
  fake::fake().set_pluto();
  open("plutosdr");
  auto const pluto_schema = dev().schema();
  EXPECT_NE(find_param(pluto_schema, "status.temperature"), nullptr);
  EXPECT_NE(find_param(pluto_schema, "status.board_temperature"), nullptr);
  EXPECT_NE(find_param(pluto_schema, "status.xadc_voltage0"), nullptr);
  EXPECT_NE(find_param(pluto_schema, "status.adm1177_current0"), nullptr);
  EXPECT_NE(find_param(pluto_schema, "status.ad9361_phy_voltage2"), nullptr);
  EXPECT_DOUBLE_EQ(real(values(), "status.temperature"), 0.0);
}

TEST_F(Soapy, ASoapyCalibrateRxAction) {
  open("plutosdr");
  // the bandwidth is clamped to 2.5–120 MHz
  auto const run = dev().run("calibrate_rx", {}, probe);
  ASSERT_TRUE(run.has_value()) << (run.has_value() ? "" : run.error().message);
  ASSERT_EQ(fake::fake().setting_writes.size(), 1U);
  EXPECT_EQ(fake::fake().setting_writes[0].first, "CALIBRATE_RX");
  EXPECT_DOUBLE_EQ(std::stod(fake::fake().setting_writes[0].second), 2.5e6); // the fake's 1 MHz clamped to the floor
  // The real Lime module's getDriverKey answers its connection module's name (e.g. "FX3"), not "lime".
  fake::fake().driver_key = "FX3";
  open("plutosdr");
  EXPECT_EQ(dev().schema().actions.size(), 2U);
  fake::fake().set_pluto();
  open("plutosdr");
  EXPECT_TRUE(dev().schema().actions.empty());
  auto const pluto_run = dev().run("calibrate_rx", {}, probe);
  EXPECT_FALSE(pluto_run.has_value());
}

TEST_F(Soapy, ASoapyACalibrationInARunLeavesAGapAndReportsTheCorrectionsItChanged) {
  open("lime");
  (void)written({{Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  acquire_until(2);
  std::uint64_t const sequence = probe.frames().back().settings_sequence;
  auto const calibrated = dev().run("calibrate_rx", {}, probe);
  ASSERT_TRUE(calibrated.has_value()) << calibrated.error().message;
  probe.clear();
  acquire_until(1);
  EXPECT_GT(probe.frames().front().settings_sequence, sequence) << "the corrections moved";
  auto const reports = probe.changed_reports();
  ASSERT_FALSE(reports.empty());
  EXPECT_DOUBLE_EQ(real(reports.back(), "rf.dc_offset.re"), 0.01);
  EXPECT_DOUBLE_EQ(real(values({"rf.dc_offset.re"}), "rf.dc_offset.re"), 0.01);
  // one that finds what was there: the run goes on, over a gap
  ASSERT_TRUE(dev().run("calibrate_rx", {}, probe).has_value());
  probe.clear();
  acquire_until(1);
  EXPECT_TRUE(probe.frames().front().gap) << "what the calibration's tones left was not marked";
}

TEST_F(Soapy, ALimeTransmitsOnTheChosenChannelAndCalibratesIt) {
  fake::fake().tx_channels = 2;
  open("lime");
  EXPECT_EQ(find_param(dev().schema(), "generator.channel")->choices.size(), 2U);
  auto const early = dev().run("calibrate_tx", {}, probe);
  ASSERT_FALSE(early.has_value());
  EXPECT_EQ(early.error().code, Code::busy);
  EXPECT_TRUE(fake::fake().setting_writes.empty());

  auto const chosen = written({{Id{"generator.channel"}, Value{std::string{"tx2"}}}, {Id{"generator.output"}, Value{true}}});
  EXPECT_EQ(chosen.results[1].outcome, Outcome::applied) << chosen.results[1].message;
  EXPECT_EQ(fake::fake().tx_setup_channels, (std::vector<std::size_t>{1}));
  EXPECT_EQ(fake::fake().tx_gain_channels, (std::set<std::size_t>{1}));
  auto const run = dev().run("calibrate_tx", {}, probe);
  ASSERT_TRUE(run.has_value()) << run.error().message;
  EXPECT_EQ(fake::fake().setting_writes.back().first, "CALIBRATE_TX");
  EXPECT_TRUE(std::get<bool>(*find(values(), "generator.output")));

  // A running output does not jump to the other connector.
  auto const back = written({{Id{"generator.channel"}, Value{std::string{"tx1"}}}});
  EXPECT_EQ(std::get<std::string>(*find(back.changed, "generator.channel")), "tx1");
  EXPECT_FALSE(std::get<bool>(*find(back.changed, "generator.output")));
}

TEST_F(Soapy, APlutoOpensWithEveryTransmitterAtItsLowestGain) {
  fake::fake().set_pluto();
  fake::fake().tx_channels = 2;
  open("plutosdr");
  EXPECT_EQ(fake::fake().tx_gain_channels, (std::set<std::size_t>{0, 1}));
}

// +10 dBm for the lime, +2.5 dBm for the plutosdr.
TEST_F(Soapy, ASoapyReportsTheMaximumInputOfItsDriver) {
  struct Case {
    char const *driver = nullptr;
    std::optional<double> expected_dbm;
  };
  for(auto const &[driver, expected_dbm] : {Case{.driver = "lime", .expected_dbm = 10.0}, Case{.driver = "plutosdr", .expected_dbm = 2.5},
                                            Case{.driver = "other", .expected_dbm = std::nullopt}}) {
    fake::fake().reset();
    auto opened = open_soapy(fake::make(), host, probe, clock, "CF32", driver);
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    auto const schema = (*opened)->schema();
    auto const found = std::ranges::find(schema.parameters, Id{"max_input_level"}, &Parameter::id);
    ASSERT_EQ(found != schema.parameters.end(), expected_dbm.has_value()) << driver;
    if(!expected_dbm.has_value()) {
      continue;
    }
    EXPECT_EQ(found->tag, "device.max_input_level");
    EXPECT_EQ(found->access, Access::read);
    EXPECT_FALSE(found->shapes_data);
    auto const read = (*opened)->read({Id{"max_input_level"}}, probe);
    ASSERT_TRUE(read.has_value()) << read.error().message;
    EXPECT_DOUBLE_EQ(std::get<double>(read->at(0).second), *expected_dbm) << driver;
  }
}

TEST_F(Soapy, ASoapyInfoHwSerialAndFwVersion) {
  // From hardware_info.
  fake::fake().set_pluto();
  open("plutosdr");
  auto const back = values();
  EXPECT_EQ(std::get<std::string>(*find(back, "info.hw_serial")), "10:00:00:00");
  EXPECT_EQ(std::get<std::string>(*find(back, "info.fw_version")), "ad9363-0.36");
  fake::fake().reset();
  open("plutosdr");
  EXPECT_EQ(find(values(), "info.hw_serial"), nullptr);
  EXPECT_EQ(find(values(), "info.fw_version"), nullptr);
}

std::size_t calls_on(char const *method, std::size_t channel) {
  return static_cast<std::size_t>(
      std::ranges::count_if(fake::fake().calls(), [&](fake::Call const &call) { return call.method == method && call.channel == channel; }));
}

// Both at once on the Lime only.
TEST_F(Soapy, ASoapyOffersTheReceiverChoiceItsDeviceHas) {
  struct Case {
    char const *driver = nullptr;
    bool pluto = false;
    std::size_t num_channels = 2;
    std::vector<std::string> expected;
  };
  for(auto const &[driver, pluto, num_channels, expected] :
      {Case{.driver = "lime", .expected = {"rx1", "rx2", "both"}}, Case{.driver = "lime", .num_channels = 1, .expected = {}},
       Case{.driver = "other", .expected = {"rx1", "rx2"}}, Case{.driver = "plutosdr", .pluto = true, .expected = {}}}) {
    fake::fake().reset();
    if(pluto) {
      fake::fake().set_pluto();
    } else {
      fake::fake().num_channels = num_channels;
    }
    open(driver);
    auto const schema = dev().schema(); // param points into it
    auto const *param = find_param(schema, "receiver");
    std::vector<std::string> choices;
    if(param != nullptr) {
      EXPECT_EQ(param->group, "input");
      for(auto const &choice : param->choices) {
        choices.push_back(choice.id);
      }
    }
    EXPECT_EQ(choices, expected) << driver << " " << num_channels;
  }
}

// The LibreSDR over ip:, whose second channels libiio reaches.
TEST_F(Soapy, APlutoWithTwoReceiversControlsEachOnItsOwn) {
  fake::fake().set_pluto();
  fake::fake().num_channels = 2;
  fake::fake().other_gain_elements = { "PGA" };
  fake::fake().other_antennas = { "A_BALANCED" };
  fake::fake().iio_present = true;
  auto &attrs = fake::fake().iio_attrs;
  for(std::string const channel : {"voltage0", "voltage1"}) {
    attrs["ad9361-phy." + channel + ".gain_control_mode"] = "manual";
    attrs["ad9361-phy." + channel + ".rssi"] = channel == "voltage0" ? "91.75 dB" : "126.00 dB";
  }
  open("plutosdr");
  EXPECT_EQ(find_param(dev().schema(), "receiver")->choices.size(), 3U);
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  EXPECT_EQ(fake::fake().setup_calls().back().channels, (std::vector<std::size_t>{0, 1}));
  EXPECT_DOUBLE_EQ(real(values(), "rf.rssi"), 91.75);
  EXPECT_DOUBLE_EQ(real(values(), "rx[2].rf.rssi"), 126.0);
  auto const agc = written({{Id{"rx[2].agc.mode"}, Value{std::string{"fast_attack"}}}});
  EXPECT_EQ(agc.results[0].outcome, Outcome::applied) << agc.results[0].message;
  EXPECT_EQ(attrs["ad9361-phy.voltage1.gain_control_mode"], "fast_attack");
  EXPECT_EQ(attrs["ad9361-phy.voltage0.gain_control_mode"], "manual");
  EXPECT_EQ(std::get<std::string>(*find(values(), "agc.mode")), "manual");
  // Both share the link.
  (void)written({{Id{"sweep.start"}, Value{100e6}}, {Id{"sweep.stop"}, Value{200e6}}});
  EXPECT_DOUBLE_EQ(real(values(), "rf.sample_rate"), 8e6);
}

TEST_F(Soapy, ASoapyNamesTheStreamChannelsByReceiverAndAntenna) {
  open("lime");
  auto const labels = [this](char const *stream_id) {
    auto const schema = dev().schema();
    return std::ranges::find(schema.streams, Id{stream_id}, &Stream::id)->channel_labels;
  };
  EXPECT_EQ(labels("trace"), (std::vector<std::string>{"RX1 · LNAP"}));
  auto const report = written({{Id{"receiver"}, Value{std::string{"both"}}}, {Id{"rx[2].antenna"}, Value{std::string{"lnaw"}}}});
  EXPECT_TRUE(report.schema_changed);
  EXPECT_EQ(labels("trace"), (std::vector<std::string>{"RX1 · LNAP", "RX2 · LNAW"}));
  EXPECT_EQ(labels("iq"), labels("trace"));
  auto const renamed = written({{Id{"antenna"}, Value{std::string{"bx"}}}});
  EXPECT_TRUE(renamed.schema_changed) << "the antenna write renamed a channel and did not say so";
  EXPECT_EQ(labels("trace"), (std::vector<std::string>{"RX1 · BX", "RX2 · LNAW"}));
  // one receiver: nothing to tell apart
  fake::fake().reset();
  fake::fake().num_channels = 1;
  open("lime");
  EXPECT_TRUE(labels("trace").empty());
}

TEST_F(Soapy, ASoapyShowsTheSharedTraceSettingsOnTheSecondTrace) {
  open("lime");
  ASSERT_EQ(find_param(dev().schema(), "trace[2].mode"), nullptr);
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}, {Id{"trace[1].mode"}, Value{std::string{"max_hold"}}}});
  auto const schema = dev().schema();
  for(char const *id : {"trace[2].mode", "trace[2].detector", "trace[2].average_count"}) {
    auto const *param = find_param(schema, id);
    ASSERT_NE(param, nullptr) << id;
    EXPECT_EQ(param->access, Access::read) << id;
  }
  EXPECT_EQ(std::get<std::string>(*find(values(), "trace[2].mode")), "max_hold");
}

TEST_F(Soapy, ASoapyMimoWriteSetsTheStreamUpOnBothChannels) {
  open("lime");
  auto const report = written({{Id{"receiver"}, Value{std::string{"both"}}}});
  ASSERT_EQ(report.results.size(), 1U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied);
  EXPECT_TRUE(report.schema_changed) << "the toggle changed the schema and did not say so";
  auto const setups = fake::fake().setup_calls();
  ASSERT_FALSE(setups.empty());
  EXPECT_EQ(setups.back().channels, (std::vector<std::size_t>{0, 1}));
  EXPECT_EQ(setups.back().format, "CF32");
  EXPECT_TRUE(fake::fake().every_setup_skips_calibration());
  Schema const schema = dev().schema();
  auto const iq_stream = std::ranges::find_if(schema.streams, [](Stream const &stream) { return stream.id == "iq"; });
  ASSERT_NE(iq_stream, schema.streams.end());
  EXPECT_EQ(iq_stream->channels, (std::vector<Id>{Id{"rx[1]"}, Id{"rx[2]"}}));
  auto const trace = std::ranges::find_if(schema.streams, [](Stream const &stream) { return stream.id == "trace"; });
  ASSERT_NE(trace, schema.streams.end());
  EXPECT_EQ(trace->channels, (std::vector<Id>{Id{"trace[1]"}, Id{"trace[2]"}}));
  EXPECT_EQ(std::get<std::string>(*find(values(), "receiver")), "both");
}

TEST_F(Soapy, ASoapyMimoFramesCarryBothChannelTones) {
  // In the 96–104 MHz window bin 414 is 99.93 MHz and bin 600 is 101.8 MHz.
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  fake::fake().second_tone_bin = 600;
  fake::fake().second_tone_amplitude = 0.5;
  open_with_rectangle("lime");
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  (void)written({{Id{"sweep.start"}, Value{96e6}}, {Id{"sweep.stop"}, Value{104e6}}});
  acquire_until(2); // one iq and one trace frame
  auto const back = values();
  double const lo_hz = real(back, "rf.frequency");
  double const rate = real(back, "rf.sample_rate");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(lo_hz, rate, fft_size, 96e6, 104e6);
  auto const frames = probe.frames();
  ASSERT_GE(frames.size(), 2U);
  Frame const *iq_frame = nullptr;
  for(Frame const &frame : frames) {
    if(frame.stream == "iq") {
      iq_frame = &frame;
      break;
    }
  }
  ASSERT_NE(iq_frame, nullptr);
  ASSERT_EQ(iq_frame->channels.size(), 2U);
  EXPECT_EQ(iq_frame->channels[0].id, "rx[1]");
  EXPECT_EQ(iq_frame->channels[1].id, "rx[2]");
  auto const *samples = std::get_if<std::vector<std::complex<float>>>(&iq_frame->channels[0].data);
  auto const *samples2 = std::get_if<std::vector<std::complex<float>>>(&iq_frame->channels[1].data);
  ASSERT_NE(samples, nullptr);
  ASSERT_NE(samples2, nullptr);
  ASSERT_EQ(samples->size(), static_cast<std::size_t>(fft_size));
  ASSERT_EQ(samples2->size(), samples->size());
  // A·(cos, sin) at the block's bin
  constexpr double two_pi = 6.283185307179586;
  std::size_t const count = samples->size();
  for(std::size_t const index : std::views::iota(std::size_t{0}, count)) {
    double const phase = two_pi * 414.0 * static_cast<double>(index) / static_cast<double>(count);
    EXPECT_NEAR(samples->at(index).real(), std::cos(phase), 1e-4) << "rx[1] sample " << index;
    EXPECT_NEAR(samples->at(index).imag(), std::sin(phase), 1e-4) << "rx[1] sample " << index;
    double const phase2 = two_pi * 600.0 * static_cast<double>(index) / static_cast<double>(count);
    EXPECT_NEAR(samples2->at(index).real(), 0.5 * std::cos(phase2), 1e-4) << "rx[2] sample " << index;
    EXPECT_NEAR(samples2->at(index).imag(), 0.5 * std::sin(phase2), 1e-4) << "rx[2] sample " << index;
  }
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  ASSERT_EQ(trace->channels.size(), 2U);
  EXPECT_EQ(trace->channels[0].id, "trace[1]");
  EXPECT_EQ(trace->channels[1].id, "trace[2]");
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  auto const *magnitude2 = std::get_if<std::vector<float>>(&trace->channels[1].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_NE(magnitude2, nullptr);
  ASSERT_EQ(magnitude->size(), static_cast<std::size_t>(last - first + 1));
  EXPECT_EQ(magnitude2->size(), magnitude->size());
  // the fft-shift puts bin b at index (b + fft_size/2) mod fft_size; the crop starts at the first bin in the window
  std::size_t const peak0 = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  std::size_t const peak1 = static_cast<std::size_t>((600 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  ASSERT_LT(peak0, magnitude->size());
  ASSERT_LT(peak1, magnitude2->size());
  auto const peak = std::ranges::max_element(*magnitude);
  auto const peak2 = std::ranges::max_element(*magnitude2);
  EXPECT_EQ(static_cast<std::size_t>(peak - magnitude->begin()), peak0);
  EXPECT_NEAR(*peak, 0.0, 0.1); // a unit-amplitude tone with a rectangular window reads 0 dBFS
  EXPECT_EQ(static_cast<std::size_t>(peak2 - magnitude2->begin()), peak1);
  EXPECT_NEAR(*peak2, 20.0 * std::log10(0.5), 0.1); // the half-amplitude tone reads −6 dBFS
}

TEST_F(Soapy, ASoapyWritesEachReceiversControlsToItsOwnChannel) {
  open("lime");
  ASSERT_EQ(find_param(dev().schema(), "rx[2].gain"), nullptr);
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  auto const schema = dev().schema();
  for(std::string const base : {"gain", "gain.lna", "antenna", "rf.dc_offset_mode", "rf.dc_offset.re", "rf.iq_balance.im"}) {
    auto const *first = find_param(schema, base);
    auto const *second = find_param(schema, "rx[2]." + base);
    ASSERT_NE(first, nullptr) << base;
    ASSERT_NE(second, nullptr) << base;
    EXPECT_TRUE(first->label.starts_with("RX1 ")) << first->label;
    EXPECT_TRUE(second->label.starts_with("RX2 ")) << second->label;
    EXPECT_EQ(second->group, first->group) << base;
  }
  Values const changes{{Id{"rx[2].gain"}, Value{30.0}},
                       {Id{"rx[2].gain.lna"}, Value{10.0}},
                       {Id{"rx[2].antenna"}, Value{std::string{"lnaw"}}},
                       {Id{"rx[2].rf.dc_offset_mode"}, Value{true}},
                       {Id{"rx[2].rf.dc_offset.re"}, Value{0.3}},
                       {Id{"rx[2].rf.iq_balance.im"}, Value{-0.25}}};
  fake::fake().clear_calls(); // the stream's switch tuned both receivers' filters
  auto const report = written(changes);
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << ": " << result.message;
  }
  for(char const *method : {"set_gain", "set_gain_element", "set_antenna", "set_dc_offset_mode", "set_dc_offset", "set_iq_balance"}) {
    EXPECT_EQ(calls_on(method, 0), 0U) << method;
    EXPECT_EQ(calls_on(method, 1), 1U) << method;
  }
  EXPECT_DOUBLE_EQ(real(values(), "rx[2].gain"), 30.0);
  EXPECT_DOUBLE_EQ(real(values(), "gain"), 20.0) << "the second receiver's gain moved the first";
  EXPECT_EQ(std::get<std::string>(*find(values(), "rx[2].antenna")), "lnaw");
  EXPECT_EQ(std::get<std::string>(*find(values(), "antenna")), "lnap");
  (void)written({{Id{"gain"}, Value{12.0}}});
  EXPECT_DOUBLE_EQ(real(values(), "rx[2].gain"), 30.0) << "the first receiver's gain moved the second";
  (void)written({{Id{"receiver"}, Value{std::string{"rx1"}}}});
  EXPECT_EQ(find_param(dev().schema(), "rx[2].gain"), nullptr);
}

TEST_F(Soapy, ASoapyMimoToggleRebuildsTheStream) {
  open("lime");
  acquire_until(2); // the first acquire set up and activated the stream
  ASSERT_EQ(fake::fake().setup_count, 1);
  auto const on_report = written({{Id{"receiver"}, Value{std::string{"both"}}}});
  EXPECT_TRUE(on_report.schema_changed);
  EXPECT_EQ(fake::fake().setup_count, 2) << "the toggle did not set the stream up again";
  EXPECT_EQ(fake::fake().activate_count, 2) << "the toggle did not re-activate the running stream";
  EXPECT_EQ(fake::fake().stream_channels, (std::vector<std::size_t>{0, 1}));
  acquire_until(4); // the frames after the toggle carry both channels
  auto const frames = probe.frames();
  ASSERT_GE(frames.size(), 3U);
  EXPECT_EQ(frames.back().channels.size(), 2U);
  auto const off_report = written({{Id{"receiver"}, Value{std::string{"rx1"}}}});
  EXPECT_TRUE(off_report.schema_changed);
  EXPECT_EQ(fake::fake().setup_count, 3);
  EXPECT_EQ(fake::fake().activate_count, 3);
  EXPECT_EQ(fake::fake().stream_channels, (std::vector<std::size_t>{0}));
  acquire_until(6);
  EXPECT_EQ(probe.frames().back().channels.size(), 1U);
}

TEST_F(Soapy, ASoapyAFailedStreamRebuildKeepsThePreviousChannelSet) {
  open("lime");
  for(auto const &wanted : {std::string{"both"}, std::string{"rx2"}}) {
    Id const id{"receiver"};
    Value const value{wanted};
    fake::fake().fail_setups = 1;
    auto const report = write({{id, value}});
    ASSERT_FALSE(report.has_value()) << id;
    EXPECT_EQ(std::get<std::string>(*find(values(), "receiver")), "rx1") << wanted;
    EXPECT_EQ(fake::fake().setup_calls().back().channels, std::vector<std::size_t>{0}) << id;
    Probe probe;
    probe.pause_after_frames(1);
    ASSERT_TRUE(dev().acquire(probe).has_value());
    EXPECT_EQ(probe.frames().front().channels.size(), 1U) << id;
  }
}

TEST_F(Soapy, ASoapyAFailedRebuildAndRestoreRecoverAtTheNextAcquire) {
  open("lime");
  fake::fake().fail_setups = 2;
  auto const report = write({{Id{"receiver"}, Value{std::string{"both"}}}});
  ASSERT_FALSE(report.has_value());
  EXPECT_NE(report.error().message.find("restoring"), std::string::npos) << report.error().message;
  EXPECT_EQ(std::get<std::string>(*find(values(), "receiver")), "rx1");
  Probe probe;
  probe.pause_after_frames(1);
  ASSERT_TRUE(dev().acquire(probe).has_value());
  EXPECT_EQ(fake::fake().setup_calls().back().channels, std::vector<std::size_t>{0});
  EXPECT_EQ(probe.frames().front().channels.size(), 1U);
}

TEST_F(Soapy, ASoapyMimoConvertsBothChannelsOfACs16Stream) {
  auto opened = open_soapy(fake::make(), host, probe, clock, "CS16", "lime");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  Device &device = **opened;
  ASSERT_TRUE(device.write({{Id{"receiver"}, Value{std::string{"both"}}}}, probe).has_value());
  fake::fake().full_scale = 2048;
  Probe continuous;
  continuous.pause_after_frames(1);
  ASSERT_TRUE(device.acquire(continuous).has_value());
  auto const frame = continuous.frames().front();
  ASSERT_EQ(frame.channels.size(), 2U);
  EXPECT_NEAR(std::abs(std::get<std::vector<std::complex<float>>>(frame.channels[0].data)[1]), 1.0F, 0.01F);
  EXPECT_NEAR(std::abs(std::get<std::vector<std::complex<float>>>(frame.channels[1].data)[1]), 0.5F, 0.01F);
  ASSERT_TRUE(device.write({{Id{"sweep.start"}, Value{100e6}}, {Id{"sweep.stop"}, Value{200e6}}}, probe).has_value());
  // inside every step's sub-window: the tone at the LO is cropped out
  auto const size = device.read(std::vector<Id>{"trace.fft_size"}, probe);
  ASSERT_TRUE(size.has_value());
  fake::fake().tone_bin = std::get<std::int64_t>(size->front().second) / 4;
  fake::fake().second_tone_bin = fake::fake().tone_bin;
  Probe wide;
  wide.pause_after_trace_frames(1);
  ASSERT_TRUE(device.acquire(wide).has_value());
  auto const trace = wide.frames().back();
  ASSERT_EQ(trace.channels.size(), 2U);
  EXPECT_GT(std::ranges::max(std::get<std::vector<float>>(trace.channels[0].data)), -1.0F);
  EXPECT_NEAR(std::ranges::max(std::get<std::vector<float>>(trace.channels[1].data)), -6.0F, 0.5F);
}

TEST_F(Soapy, ASoapyARefusedOversamplingRatioLeavesThePreviousOneSet) {
  open();
  (void)written({{Id{"rf.oversampling"}, Value{std::int64_t{8}}}});
  fake::fake().refused_setting = "32";
  auto const report = written({{Id{"rf.oversampling"}, Value{std::int64_t{32}}}});
  EXPECT_EQ(report.results[0].outcome, Outcome::rejected);
  EXPECT_EQ(fake::fake().device_settings["OVERSAMPLING"], "8");
}

TEST_F(Soapy, ASoapyMimoSteppedSweepDeliversBothChannels) {
  fake::fake().tone_bin = 1000;
  fake::fake().tone_amplitude = 1.0;
  fake::fake().second_tone_bin = 1400;
  fake::fake().second_tone_amplitude = 0.5;
  open_with_rectangle("lime");
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  double const step_hz = (0.8 * 30.72e6 / 2) - 6e6; // the link carries two channels at half the highest rate
  double const span = 4.5 * step_hz;
  double const start = 200e6;
  (void)written({{Id{"sweep.start"}, Value{start}}, {Id{"sweep.stop"}, Value{start + span}}});
  // One bin per point.
  (void)written({{Id{"sweep.points"}, Value{std::int64_t{32768}}}});
  acquire_until(1); // one stitched frame
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  ASSERT_EQ(trace->channels.size(), 2U);
  EXPECT_EQ(trace->channels[0].id, "trace[1]");
  EXPECT_EQ(trace->channels[1].id, "trace[2]");
  auto const back = values();
  double const rate = real(back, "rf.sample_rate");
  EXPECT_DOUBLE_EQ(rate, 30.72e6);
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  // the per-step crop summed over the 5 steps
  std::size_t const expected = expected_stepped_points(start, span, 5, rate, fft_size, 6e6);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  auto const *magnitude2 = std::get_if<std::vector<float>>(&trace->channels[1].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_NE(magnitude2, nullptr);
  EXPECT_EQ(magnitude->size(), expected);
  EXPECT_EQ(magnitude2->size(), expected);
  double const sub_width = span / 5.0;
  double const sub_start_2 = start + (2.0 * sub_width);
  auto const [k_first, k_last] = crop_bins(sub_start_2 - 6e6, rate, fft_size, sub_start_2, sub_start_2 + sub_width);
  auto const per_step = static_cast<std::size_t>(k_last - k_first + 1);
  auto const post0 = static_cast<std::size_t>((1000 + fft_size / 2) % fft_size);
  auto const post1 = static_cast<std::size_t>((1400 + fft_size / 2) % fft_size);
  std::size_t const index0 = (2 * per_step) + (post0 - static_cast<std::size_t>(k_first));
  std::size_t const index1 = (2 * per_step) + (post1 - static_cast<std::size_t>(k_first));
  ASSERT_LT(index0, magnitude->size());
  ASSERT_LT(index1, magnitude2->size());
  EXPECT_NEAR((*magnitude)[index0], 0.0, 0.1);
  EXPECT_NEAR((*magnitude2)[index1], 20.0 * std::log10(0.5), 0.1);
}

TEST_F(Soapy, ASoapyMimoZeroSpanFrameCarriesBothChannels) {
  open("lime");
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}},
                 {Id{"sweep.center"}, Value{100e6}},
                 {Id{"sweep.span"}, Value{0.0}},
                 {Id{"sweep_time"}, Value{0.1}}});
  auto const back = values();
  // amplitude 1.0 reads 0 dBFS, 0.5 reads −6 dBFS
  fake::fake().tone_bin =
      zero_span_tone_bin(real(back, "rf.frequency"), real(back, "rf.sample_rate"), std::get<std::int64_t>(*find(back, "trace.fft_size")), 100e6);
  fake::fake().second_tone_bin = fake::fake().tone_bin;
  fake::fake().second_tone_amplitude = 0.5;
  acquire_trace_until(1);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  ASSERT_EQ(trace->channels.size(), 2U);
  EXPECT_EQ(trace->channels[0].id, "trace[1]");
  EXPECT_EQ(trace->channels[1].id, "trace[2]");
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  auto const *magnitude2 = std::get_if<std::vector<float>>(&trace->channels[1].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_NE(magnitude2, nullptr);
  ASSERT_EQ(magnitude->size(), magnitude2->size());
  auto const *grid = std::get_if<Grid>(&trace->x.points);
  ASSERT_NE(grid, nullptr);
  EXPECT_EQ(trace->x.unit, "s");
  EXPECT_DOUBLE_EQ(grid->start, 0.0);
  EXPECT_DOUBLE_EQ(grid->stop, 0.1);
  EXPECT_EQ(grid->count, static_cast<std::uint32_t>(magnitude->size()));
  EXPECT_NEAR(*std::ranges::max_element(*magnitude), 0.0, 0.1);
  EXPECT_NEAR(*std::ranges::max_element(*magnitude2), 20.0 * std::log10(0.5), 0.1);
}

TEST_F(Soapy, ASoapyMimoHoldsEachChannelSeparately) {
  fake::fake().tone_bin = 414;
  fake::fake().tone_amplitude = 1.0;
  fake::fake().second_tone_bin = 600;
  fake::fake().second_tone_amplitude = 0.5;
  open_with_rectangle("lime");
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}},
                 {Id{"trace[1].mode"}, Value{std::string{"max_hold"}}},
                 {Id{"sweep.start"}, Value{96e6}},
                 {Id{"sweep.stop"}, Value{104e6}}});
  acquire_trace_until(1);
  auto const frames = probe.frames();
  Frame const *trace = find_trace(frames);
  ASSERT_NE(trace, nullptr);
  ASSERT_EQ(trace->channels.size(), 2U);
  auto const back = values();
  double const lo_hz = real(back, "rf.frequency");
  double const rate = real(back, "rf.sample_rate");
  std::int64_t const fft_size = std::get<std::int64_t>(*find(back, "trace.fft_size"));
  auto const [first, last] = crop_bins(lo_hz, rate, fft_size, 96e6, 104e6);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  auto const *magnitude2 = std::get_if<std::vector<float>>(&trace->channels[1].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_NE(magnitude2, nullptr);
  ASSERT_EQ(magnitude->size(), static_cast<std::size_t>(last - first + 1));
  ASSERT_EQ(magnitude2->size(), magnitude->size());
  std::size_t const peak0 = static_cast<std::size_t>((414 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  std::size_t const peak1 = static_cast<std::size_t>((600 + fft_size / 2) % fft_size) - static_cast<std::size_t>(first);
  ASSERT_LT(peak0, magnitude->size());
  ASSERT_LT(peak1, magnitude2->size());
  EXPECT_NEAR((*magnitude)[peak0], 0.0, 0.1);                     // the first channel holds its tone
  EXPECT_NEAR((*magnitude2)[peak1], 20.0 * std::log10(0.5), 0.1); // the second holds its own
  EXPECT_LT((*magnitude2)[peak0], -20.0) << "the second channel's frame holds the first channel's peak";
  EXPECT_LT((*magnitude)[peak1], -20.0) << "the first channel's frame holds the second channel's peak";
}

TEST_F(Soapy, ASoapyMimoCalibrateRxWritesBothChannels) {
  open("lime");
  (void)written({{Id{"receiver"}, Value{std::string{"both"}}}});
  auto const run = dev().run("calibrate_rx", {}, probe);
  ASSERT_TRUE(run.has_value()) << (run.has_value() ? "" : run.error().message);
  ASSERT_EQ(fake::fake().setting_writes.size(), 2U);
  EXPECT_EQ(fake::fake().setting_writes[0].first, "CALIBRATE_RX");
  EXPECT_EQ(fake::fake().setting_writes[1].first, "CALIBRATE_RX");
  EXPECT_EQ(calls_on("write_setting", 0), 1U);
  EXPECT_EQ(calls_on("write_setting", 1), 1U);
}

TEST_F(Soapy, ASoapyPlutoDiscoversTheUsbAndIpAddresses) {
  SoapyDriver driver(fake::pluto_enumerate);
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 2U);
  EXPECT_EQ(found[0].address, "soapy:driver=plutosdr,uri=usb:3.45.5");
  EXPECT_EQ(found[0].label, "PlutoSDR #0 usb:3.45.5"); // the module's label shows the transport
  EXPECT_TRUE(found[0].serial.empty());
  EXPECT_FALSE(found[0].in_use);
  EXPECT_EQ(found[1].address, "soapy:driver=plutosdr,uri=ip:libre.local");
  EXPECT_EQ(found[1].label, "PlutoSDR #0 ip:libre.local");
  EXPECT_TRUE(found[1].serial.empty());
  EXPECT_FALSE(found[1].in_use);
}

TEST_F(Soapy, ASoapyPlutoDiscoveryMakesNoDevice) {
  SoapyDriver driver(fake::pluto_enumerate);
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 2U);
  // Discovery never makes a device.
  EXPECT_EQ(fake::pluto_enumerated(), (std::vector<std::string>{"lime", "plutosdr", "rtlsdr", "hackrf", "airspy", "airspyhf", "bladerf", "uhd"}))
      << "discovery did not walk the list";
  EXPECT_TRUE(fake::fake().calls().empty()) << "discovery touched a device";
  EXPECT_EQ(fake::fake().setup_count, 0);
}

std::vector<std::map<std::string, std::string>> enumerate_others(std::string const &driver) {
  if(driver == "lime") {
    return {{{"addr", "1d50:6108"}, {"name", "LimeSDR-USB"}, {"serial", "0009070602503135"}}};
  }
  if(driver == "rtlsdr") {
    return {{{"label", "Generic RTL2832U OEM :: 00000001"}, {"serial", "00000001"}, {"tuner", "Rafael Micro R820T"}}};
  }
  if(driver == "uhd") {
    return {{{"addr", "192.168.10.2"}, {"label", "x300 F5CE88"}, {"name", ""}, {"serial", "F5CE88"}, {"type", "x300"}}};
  }
  return {};
}

TEST_F(Soapy, ASoapyNamesTheUnitsOfOtherDrivers) {
  SoapyDriver driver(enumerate_others);
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 3U);
  EXPECT_EQ(found[0].address, "soapy:driver=lime,serial=0009070602503135");
  EXPECT_EQ(found[1].address, "soapy:driver=rtlsdr,serial=00000001");
  EXPECT_EQ(found[1].label, "Generic RTL2832U OEM :: 00000001") << "the serial once";
  EXPECT_EQ(found[2].address, "soapy:driver=uhd,serial=F5CE88,addr=192.168.10.2");
  EXPECT_EQ(found[2].label, "x300 F5CE88") << "an empty name is none";
}

// SoapyRTLSDR and the others read gains and a frequency that the device was never given.
TEST_F(Soapy, ASoapyReceiverThatRemembersIsToldItsSettingsOnceBeforeTheFirstStream) {
  fake::fake().set_receiver("hackrf");
  Device &unit = open("hackrf");
  auto const writes = [] {
    std::map<std::string, int> count;
    for(auto const &call : fake::fake().calls()) {
      ++count[call.method];
    }
    return std::pair{count["set_frequency"], count["set_gain_element"]};
  };
  EXPECT_EQ(writes(), (std::pair{0, 0})) << "the open wrote something";
  auto const promised = values({Id{"rf.frequency"}, Id{"rf.sample_rate"}, Id{"rbw"}});
  EXPECT_GT(real(promised, "rbw"), 0) << "the module starts without a rate";
  acquire_trace_until(1);
  EXPECT_EQ(writes(), (std::pair{1, 3}));
  EXPECT_DOUBLE_EQ(real(promised, "rf.frequency"), fake::fake().frequency);
  EXPECT_DOUBLE_EQ(real(promised, "rf.sample_rate"), fake::fake().sample_rate);
  acquire_until_idle(probe.frames().size() + 1);
  acquire_trace_until(probe.trace_frames() + 1);
  EXPECT_EQ(writes(), (std::pair{1, 3})) << "told again";
  EXPECT_EQ(find_param(unit.schema(), "generator.output"), nullptr) << "a transmitter that would stop the receiver";
}

// The module reads back what it was asked, whatever step the device took.
TEST_F(Soapy, ASoapyGainThatIsOnlyRememberedGoesOutOnTheStepsOfTheElement) {
  fake::fake().set_receiver("hackrf");
  open("hackrf");
  auto const lna = written({{Id{"gain.lna"}, Value{21.0}}}).results.front();
  EXPECT_EQ(lna.outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(as_number(lna.value).value_or(-1), 24);
  EXPECT_DOUBLE_EQ(as_number(written({{Id{"gain.amp"}, Value{6.0}}}).results.front().value).value_or(-1), 0);
  fake::fake().reset();
  fake::fake().set_receiver("rtlsdr");
  open("rtlsdr");
  EXPECT_DOUBLE_EQ(as_number(written({{Id{"gain.tuner"}, Value{49.6}}}).results.front().value).value_or(-1), 49);
}

TEST_F(Soapy, ASoapyGainWriteLeavesTheAutomaticGainOn) {
  fake::fake().set_receiver("rtlsdr");
  open("rtlsdr");
  EXPECT_EQ(written({{Id{"agc.mode"}, Value{std::string{"automatic"}}}}).results.front().outcome, Outcome::applied);
  fake::fake().clear_calls();
  (void)written({{Id{"gain.tuner"}, Value{20.0}}});
  auto const calls = fake::fake().calls();
  auto const sent = [&](char const *method) { return std::ranges::count(calls, std::string{method}, &fake::Call::method); };
  EXPECT_EQ(sent("set_gain_mode"), 1) << "librtlsdr went over to manual gain";
}

// Nothing marks the samples that a module without a stream time took before a retune.
TEST_F(Soapy, ASoapySweepDropsWhatWasReceivedBeforeTheRetune) {
  struct Case {
    char const *driver = nullptr;
    std::size_t queue = 0;
    std::size_t flight = 0;
  };
  for(Case const &one : {Case{.driver = "rtlsdr", .flight = 8192}, Case{.driver = "hackrf", .queue = 400000, .flight = 131072},
                         Case{.driver = "airspy", .queue = 100000, .flight = 131072}, Case{.driver = "airspyhf", .queue = 20000, .flight = 8192}}) {
    SCOPED_TRACE(one.driver);
    fake::fake().reset();
    fake::fake().set_receiver(one.driver);
    fake::fake().tone_amplitude = 0;
    fake::fake().noise_sigma = 1e-4;
    fake::fake().stale_queue = one.queue;
    fake::fake().stale_flight = one.flight;
    fake::fake().max_read = 1000; // in pieces too
    probe.clear();
    open(one.driver);
    double const rate = one.driver == std::string_view{"rtlsdr"} ? 2.4e6 : fake::fake().sample_rate_range.back().max;
    (void)written({{Id{"sweep.start"}, Value{100e6}}, {Id{"sweep.stop"}, Value{100e6 + (1.5 * rate)}}, {Id{"rbw"}, Value{rate / 2048}}});
    acquire_trace_until(1);
    EXPECT_DOUBLE_EQ(real(values(), "rf.sample_rate"), rate);
    auto const swept = probe.last_trace_points();
    ASSERT_FALSE(swept.empty());
    EXPECT_LT(*std::ranges::max_element(swept), -60.0F) << "a step kept samples of the one before";
    // and a retune while one capture holds the window
    (void)written({{Id{"sweep.span"}, Value{rate / 8}}});
    acquire_trace_until(probe.trace_frames() + 1);
    (void)written({{Id{"sweep.center"}, Value{110e6}}});
    acquire_trace_until(probe.trace_frames() + 1);
    auto const moved = probe.last_trace_points();
    EXPECT_LT(*std::ranges::max_element(moved), -60.0F) << "the first frame after a retune";
  }
}

// The module's own buffers, four queued and one in hand, still hold the old LO and gain.
TEST_F(Soapy, ASoapyAPlutoWriteInARunDropsWhatItsOwnBuffersHold) {
  fake::fake().set_pluto();
  fake::fake().no_stream_time = true;
  fake::fake().tone_amplitude = 0;
  fake::fake().noise_sigma = 1e-4;
  open("plutosdr");
  acquire_trace_until(1);
  double const rate = real(values(), "rf.sample_rate");
  fake::fake().stale_flight = 5 * std::bit_ceil(static_cast<std::size_t>(rate / 60));
  (void)written({{Id{"sweep.center"}, Value{110e6}}});
  EXPECT_DOUBLE_EQ(real(values(), "rf.sample_rate"), rate);
  acquire_trace_until(probe.trace_frames() + 1);
  EXPECT_LT(std::ranges::max(probe.last_trace_points()), -60.0F) << "the first frame after a retune";
}

TEST_F(Soapy, ASoapyReadInPiecesMakesWholeBlocks) {
  open_with_rectangle();
  fake::fake().tone_period = 512;
  fake::fake().max_read = 200;
  acquire_trace_until(1);
  EXPECT_LE(probe.iq_frames() * 512, static_cast<std::size_t>(fake::fake().read_count) * 200) << "more samples than came in";
  for(Frame const &frame : probe.frames()) {
    if(frame.stream == "iq") {
      EXPECT_EQ(std::get<Grid>(frame.x.points).count, 512U);
      EXPECT_FALSE(frame.gap);
    }
  }
}

// The Airspy HF+ tunes to 31 MHz and from 60 MHz on.
TEST_F(Soapy, ASoapyDoesNotTuneIntoAGapOfItsRange) {
  fake::fake().set_receiver("airspyhf");
  open("airspyhf");
  auto const window = [&](double start, double stop) {
    return written({{Id{"sweep.start"}, Value{start}}, {Id{"sweep.stop"}, Value{stop}}}).results.back().outcome;
  };
  EXPECT_EQ(window(20e6, 21e6), Outcome::applied);
  EXPECT_EQ(window(40e6, 41e6), Outcome::rejected);
  EXPECT_EQ(window(25e6, 70e6), Outcome::rejected) << "some steps of the sweep lie in the gap";
  EXPECT_EQ(window(60e6, 61e6), Outcome::applied);
  EXPECT_EQ(std::ranges::count_if(fake::fake().frequency_writes, [](double tuned) { return tuned > 31e6 && tuned < 60e6; }), 0);
}

TEST_F(Soapy, ASoapyRateAndBandwidthLandOnWhatTheDeviceHas) {
  fake::fake().set_receiver("rtlsdr");
  open("rtlsdr");
  auto const rate_of = [&](double asked) { return as_number(written({{Id{"rf.sample_rate"}, Value{asked}}}).results.front().value).value_or(0); };
  EXPECT_DOUBLE_EQ(rate_of(400e3), 300000);
  EXPECT_DOUBLE_EQ(rate_of(800e3), 900001);
  EXPECT_DOUBLE_EQ(rate_of(3.2e6), 3.2e6) << "above what the plugin takes by itself, but the user asked";
  fake::fake().reset();
  fake::fake().set_receiver("hackrf");
  open("hackrf");
  auto const bandwidth = written({{Id{"rf.bandwidth"}, Value{3e6}}}).results.front();
  EXPECT_DOUBLE_EQ(as_number(bandwidth.value).value_or(0), 2.5e6);
}

TEST_F(Soapy, ASoapyOffersOnlyWhatTheReceiverHas) {
  fake::fake().set_receiver("airspyhf");
  open("airspyhf");
  for(char const *const absent : {"gain", "agc.mode", "rf.bandwidth", "rf.bandwidth.auto", "rf.ppm", "rf.bias_tee", "generator.output"}) {
    EXPECT_EQ(find_param(dev().schema(), absent), nullptr) << absent;
  }
  fake::fake().reset();
  fake::fake().set_receiver("rtlsdr");
  open("rtlsdr");
  EXPECT_EQ(dev().schema().device_label, "RTL-SDR R820T 00000001");
  auto const report = written({{Id{"rf.ppm"}, Value{12.0}}, {Id{"rf.bias_tee"}, Value{true}}, {Id{"rf.digital_agc"}, Value{true}}});
  for(WriteResult const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id;
  }
  EXPECT_DOUBLE_EQ(fake::fake().ppm, 12);
  EXPECT_EQ(fake::fake().device_settings["biastee"], "true");
  EXPECT_EQ(fake::fake().device_settings["digital_agc"], "true");
}

TEST_F(Soapy, ASoapyPlutoBuildsTheSchemaFromItsRanges) {
  fake::fake().set_pluto();
  open("plutosdr");
  Schema const schema = dev().schema();
  EXPECT_EQ(schema.device_label, "ADALM-PLUTO"); // no "name" key and no serial, so the hardware key stands
  auto const *rate = find_param(schema, "rf.sample_rate");
  ASSERT_NE(rate, nullptr);
  ASSERT_EQ(rate->ranges.size(), 1U);
  EXPECT_DOUBLE_EQ(rate->ranges[0].min, 521000); // not the module's 25e6 / 384: below it the FPGA would divide
  EXPECT_DOUBLE_EQ(rate->ranges[0].max, 61440000);
  auto const *bandwidth = find_param(schema, "rf.bandwidth");
  ASSERT_NE(bandwidth, nullptr);
  EXPECT_EQ(bandwidth->ranges.size(), 11U) << "the module's discrete bandwidth list is not the schema's ranges";
  EXPECT_DOUBLE_EQ(bandwidth->ranges.front().min, 0.2e6);
  EXPECT_DOUBLE_EQ(bandwidth->ranges.back().max, 10e6);
  auto const *gain = find_param(schema, "gain");
  ASSERT_NE(gain, nullptr);
  EXPECT_DOUBLE_EQ(gain->ranges[0].min, 0);
  EXPECT_DOUBLE_EQ(gain->ranges[0].max, 73);
  EXPECT_NE(find_param(schema, "gain.pga"), nullptr) << "the single PGA element is missing";
  auto const *antenna = find_param(schema, "antenna");
  ASSERT_NE(antenna, nullptr);
  ASSERT_EQ(antenna->choices.size(), 1U);
  EXPECT_EQ(antenna->choices[0].id, "a_balanced");
  EXPECT_EQ(antenna->choices[0].label, "A_BALANCED");
  EXPECT_EQ(find_param(schema, "receiver"), nullptr) << "the module exposes one channel";
}

// The plutosdr's link sustains 8 MS/s.
TEST_F(Soapy, ASoapyPlutoKeepsAWideRbwWithinItsSustainedRate) {
  fake::fake().set_pluto();
  open("plutosdr");
  auto const report = written({{Id{"sweep.span"}, Value{0.0}}, {Id{"rbw"}, Value{300e3}}});
  auto const rbw = std::ranges::find_if(report.results, [](WriteResult const &result) { return result.id == "rbw"; });
  ASSERT_NE(rbw, report.results.end());
  EXPECT_EQ(rbw->outcome, Outcome::coerced);
  EXPECT_LE(real(values(), "rf.sample_rate"), 8e6);
}

TEST_F(Soapy, ASoapyPlutoMakesNoTransmitCall) {
  fake::fake().set_pluto();
  open("plutosdr");
  Values const changes{{Id{"sweep.center"}, Value{200e6}},
                       {Id{"sweep.span"}, Value{4e6}},
                       {Id{"rbw"}, Value{20e3}},
                       {Id{"gain"}, Value{30.0}},
                       {Id{"gain.pga"}, Value{25.0}},
                       {Id{"antenna"}, Value{std::string{"a_balanced"}}},
                       {Id{"trace.window"}, Value{std::string{"hann"}}}};
  (void)written(changes);
  acquire_until(2);
  EXPECT_EQ(fake::fake().tx_writes(), (std::vector<std::string>{"set_gain_element", "setup_stream", "close_stream"}))
      << "a transmit call without the output switched on";
  EXPECT_TRUE(fake::fake().every_setup_skips_calibration()) << "a stream was set up without skipCal";
}

TEST_F(Soapy, ASoapyPlutoConvertsCs16BlocksToFullScaleComplexFloats) {
  fake::fake().set_pluto();
  auto opened = open_soapy(fake::make(), host, probe, clock, "CS16", "plutosdr");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device = std::move(*opened);
  std::int64_t const fft_size = std::get<std::int64_t>(*find(values(), "trace.fft_size"));
  acquire_until(2); // the first acquire set up the stream
  EXPECT_EQ(fake::fake().last_setup_format, "CS16");
  auto const frames = probe.frames();
  ASSERT_GE(frames.size(), 1U);
  auto const *samples = std::get_if<std::vector<std::complex<float>>>(&frames[0].channels[0].data);
  ASSERT_NE(samples, nullptr);
  ASSERT_EQ(samples->size(), static_cast<std::size_t>(fft_size));
  // the plugin divides by the 2048 full scale
  for(std::complex<float> const &sample : *samples) {
    EXPECT_NEAR(std::abs(sample), 1.0F, 0.01F) << "a CS16 block was not converted to full-scale complex floats";
  }
}

TEST_F(Soapy, ACs16BlockAtTheModuleFullScaleCarriesOverload) {
  // 1.0 reaches the 0.99 clip threshold.
  fake::fake().set_pluto();
  auto opened = open_soapy(fake::make(), host, probe, clock, "CS16", "plutosdr");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device = std::move(*opened);
  acquire_until(2);
  auto const frames = probe.frames();
  ASSERT_GE(frames.size(), 1U);
  EXPECT_TRUE(frames[0].overload);
}

} // namespace

namespace {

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

} // namespace

TEST_F(Generator, ASoapyOpensWithTheOutputOffAndSettingsWriteNothingWhileItIsOff) {
  open_pluto();
  auto const schema = dev().schema();
  ASSERT_NE(find_param(schema, "generator.output"), nullptr);
  EXPECT_EQ(find_param(schema, "generator.output")->tag, "generator.output");
  EXPECT_EQ(find_param(schema, "generator.frequency")->tag, "generator.frequency");
  EXPECT_EQ(find_param(schema, "generator.level"), nullptr);
  EXPECT_EQ(find_param(schema, "generator.antenna"), nullptr) << "one antenna is no choice";
  auto const before = values();
  EXPECT_FALSE(output_is_on());
  EXPECT_DOUBLE_EQ(real(before, "generator.gain.pga"), 0.0) << "the lowest gain, not the device's leftover";
  auto const report = written({{Id{"generator.frequency"}, Value{433e6}},
                               {Id{"generator.gain.pga"}, Value{40.0}},
                               {Id{"generator.waveform"}, Value{std::string{"am"}}},
                               {Id{"generator.bandwidth"}, Value{2e6}},
                               {Id{"generator.output"}, Value{false}}});
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << " " << result.message;
  }
  EXPECT_DOUBLE_EQ(real(values(), "generator.gain.pga"), 40.0);
  acquire_until(2);
  device.reset();
  EXPECT_EQ(fake::fake().tx_writes(), std::vector<std::string>{});
}

// A killed process leaves the Pluto's TX LO and gain as they were; a LimeSDR is never written at open.
TEST_F(Generator, ASoapyOpenBringsAPlutoRadioBackToFdd) {
  fake::fake().set_pluto();
  fake::fake().iio_present = true;
  fake::fake().iio_attrs["ad9361-phy.ensm_mode"] = "alert";
  open("plutosdr");
  EXPECT_EQ(fake::fake().iio_attrs["ad9361-phy.ensm_mode"], "fdd");
  ASSERT_EQ(host.warnings.size(), 1U);
  EXPECT_NE(host.warnings.front().find("alert"), std::string::npos) << host.warnings.front();
}

TEST_F(Generator, ASoapyAPlutoReceiverThatRepeatsOneValueIsReportedUntilItDeliversAgain) {
  open_pluto();
  auto const fault = [this] { return std::get<std::string>(*find(values({Id{"status.receiver_fault"}}), "status.receiver_fault")); };
  fake::fake().tone_bin = 8; // the default tone stands at DC: one repeated value
  acquire_until(probe.frames().size() + 2000);
  EXPECT_EQ(fault(), "");
  fake::fake().tone_amplitude = 0;
  acquire_until(probe.frames().size() + 2000);
  EXPECT_NE(fault().find("constant data"), std::string::npos) << fault();
  EXPECT_EQ(host.warnings.size(), 1U);
  auto const reports = probe.changed_reports();
  EXPECT_TRUE(std::ranges::any_of(reports, [](Values const &report) { return find(report, "status.receiver_fault") != nullptr; }));
  fake::fake().tone_amplitude = 1;
  acquire_until(probe.frames().size() + 20);
  EXPECT_EQ(fault(), "");
}

TEST_F(Generator, ASoapyOpenSwitchesAPlutoTransmitterOffAndLeavesALimeAlone) {
  fake::fake().set_pluto(); // the script holds a leftover gain of 79 dB
  open("plutosdr");
  EXPECT_EQ(fake::fake().tx_writes(), (std::vector<std::string>{"set_gain_element", "setup_stream", "close_stream"}));
  EXPECT_DOUBLE_EQ(fake::fake().tx_gains.at("PGA"), 0.0);
  device.reset();
  fake::fake().reset();
  fake::fake().tx_channels = 1;
  open("lime");
  EXPECT_EQ(fake::fake().tx_writes(), std::vector<std::string>{});
}

// Below 25/48 MS/s the module hands a factor 8 to the FPGA, which the LibreSDR does not apply.
TEST_F(Generator, ASoapyNeverRunsAPlutoBelowTheRateItsFpgaWouldHaveToDivide) {
  open_pluto();
  written({{Id{"sweep.span"}, Value{0.0}}, {Id{"rbw"}, Value{1e3}}, {Id{"generator.output"}, Value{true}}});
  EXPECT_GE(fake::fake().sample_rate, 521000);
}

TEST_F(Generator, ASoapyWithoutATransmitChannelHasNoGenerator) {
  fake::fake().tx_channels = 0;
  open();
  EXPECT_EQ(find_param(dev().schema(), "generator.output"), nullptr);
  EXPECT_EQ(output(true).outcome, Outcome::rejected);
  EXPECT_EQ(fake::fake().tx_writes(), std::vector<std::string>{});
}

TEST_F(Generator, ASoapySwitchesOnWithTheGainSetBeforeTheStreamAndTheReceiversRate) {
  open_pluto();
  auto const report = written({{Id{"generator.output"}, Value{true}}, // applied last, whatever its place
                               {Id{"generator.frequency"}, Value{433e6}},
                               {Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(report.results.front().outcome, Outcome::applied) << report.results.front().message;
  auto const writes = fake::fake().tx_writes();
  auto const gain_at = std::ranges::find(writes, std::string{"set_gain_element"});
  auto const setup_at = std::ranges::find(writes, std::string{"setup_stream"});
  ASSERT_NE(gain_at, writes.end());
  ASSERT_NE(setup_at, writes.end());
  EXPECT_LT(gain_at, setup_at);
  EXPECT_EQ(std::ranges::count(writes, std::string{"set_gain_element"}), 1);
  EXPECT_TRUE(fake::fake().tx_stream_active);
  EXPECT_DOUBLE_EQ(tx_gain(), 40.0);
  EXPECT_DOUBLE_EQ(fake::fake().tx_frequency, 433e6 - 100e3);
  EXPECT_DOUBLE_EQ(fake::fake().tx_sample_rate, fake::fake().sample_rate);
  EXPECT_EQ(fake::fake().tx_setup_kwargs.at("skipCal"), "true");
  EXPECT_TRUE(output_is_on());
}

TEST_F(Generator, ASoapySwitchesOffWithTheGainLowestAndTheStreamClosed) {
  open_pluto();
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  EXPECT_EQ(output(false).outcome, Outcome::applied);
  expect_off_on_the_device();
  EXPECT_FALSE(output_is_on());
  EXPECT_DOUBLE_EQ(real(values(), "generator.gain.pga"), 40.0) << "the setting stays for the next time";
  auto const writes = fake::fake().tx_writes().size();
  EXPECT_EQ(output(false).outcome, Outcome::applied);
  device.reset();
  EXPECT_EQ(fake::fake().tx_writes().size(), writes) << "an output that is off takes no second off";
}

TEST_F(Generator, ASoapyCloseSwitchesTheOutputOff) {
  open_pluto();
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  device.reset();
  expect_off_on_the_device();
}

TEST_F(Generator, ASoapyAFailedSwitchOnLeavesTheOutputOff) {
  for(char const *failing : {"set_sample_rate", "set_frequency", "set_bandwidth", "set_gain_element", "setup_stream", "activate_stream"}) {
    SCOPED_TRACE(failing);
    device.reset();
    fake::fake().reset();
    open_pluto();
    (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
    fake::fake().tx_fail(failing);
    auto const result = output(true);
    EXPECT_EQ(result.outcome, Outcome::rejected);
    EXPECT_NE(result.message.find("refused"), std::string::npos) << result.message;
    EXPECT_FALSE(fake::fake().tx_stream_open);
    // A gain that cannot be written fails the off too.
    EXPECT_EQ(output_is_on(), std::string{failing} == "set_gain_element");
    if(std::string{failing} != "set_gain_element") {
      EXPECT_DOUBLE_EQ(tx_gain(), 0.0);
    }
  }
}

TEST_F(Generator, ASoapyDoesNotSwitchOnWhenTheGainReadsBackHigher) {
  open_pluto();
  fake::fake().tx_gain_surplus = 20;
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  EXPECT_EQ(output(true).outcome, Outcome::rejected);
  EXPECT_EQ(std::ranges::count(fake::fake().tx_writes(), std::string{"setup_stream"}), 0);
  EXPECT_DOUBLE_EQ(tx_gain(), 0.0);
}

TEST_F(Generator, ASoapyAFailedStreamStopStillMutesAndClosesAndTheNextOffRetries) {
  open_pluto();
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().tx_fail("deactivate_stream");
  EXPECT_EQ(output(false).outcome, Outcome::rejected);
  EXPECT_FALSE(fake::fake().tx_stream_open);
  EXPECT_DOUBLE_EQ(tx_gain(), 0.0);
  EXPECT_TRUE(output_is_on()) << "an off that fails is not off";
  fake::fake().tx_fail("");
  auto const gains = std::ranges::count(fake::fake().tx_writes(), std::string{"set_gain_element"});
  EXPECT_EQ(output(false).outcome, Outcome::applied);
  EXPECT_EQ(std::ranges::count(fake::fake().tx_writes(), std::string{"set_gain_element"}), gains + 1);
}

TEST_F(Generator, ASoapyAFailedOffKeepsTheOutputOnUntilAnOffSucceeds) {
  std::string const why = "switching off failed: set_gain_element refused; the output may still be on";
  open_pluto();
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().tx_fail("set_gain_element");
  auto const failed = output(false);
  EXPECT_EQ(failed.outcome, Outcome::rejected);
  EXPECT_EQ(failed.message, why);
  EXPECT_TRUE(output_is_on());
  EXPECT_EQ(std::get<std::string>(*find(values({Id{"generator.fault"}}), "generator.fault")), why);
  for(auto const &[id, value] : {std::pair{Id{"generator.output"}, Value{true}}, std::pair{Id{"generator.frequency"}, Value{433e6}},
                                 std::pair{Id{"generator.gain.pga"}, Value{10.0}}}) {
    auto const refused = written({{id, value}}).results.front();
    EXPECT_EQ(refused.outcome, Outcome::rejected) << id;
    EXPECT_EQ(refused.message, why) << id;
  }
  EXPECT_EQ(output(false).outcome, Outcome::rejected) << "asked again";
  EXPECT_DOUBLE_EQ(tx_gain(), 40.0);
  fake::fake().tx_fail("");
  EXPECT_EQ(output(false).outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(tx_gain(), 0.0);
  EXPECT_FALSE(output_is_on());
  EXPECT_TRUE(std::get<std::string>(*find(values({Id{"generator.fault"}}), "generator.fault")).empty());
  EXPECT_EQ(output(true).outcome, Outcome::applied);
}

TEST_F(Generator, ASoapyTheTransmitThreadSaysThatItsOffFailedAndTheCloseTriesAgain) {
  open_pluto();
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().tx_fail("set_gain_element");
  {
    std::scoped_lock const lock{fake::fake().mutex};
    fake::fake().tx_write_result = -2;
  }
  auto const fault = [this] { return std::get<std::string>(*find(values({Id{"generator.fault"}}), "generator.fault")); };
  ASSERT_TRUE(wait_for([&] { return !fault().empty(); }));
  EXPECT_EQ(fault(), "switching off failed: set_gain_element refused; the output may still be on");
  EXPECT_TRUE(output_is_on());
  acquire_until(probe.frames().size() + 2);
  bool reported = false;
  for(auto const &changed : probe.changed_reports()) {
    reported = reported || find(changed, "generator.fault") != nullptr;
  }
  EXPECT_TRUE(reported) << "the output stays on, the fault alone is news";
  fake::fake().tx_fail("");
  device.reset();
  expect_off_on_the_device();
}

TEST_F(Generator, ASoapyRefusesAnLoThatReadsBackElsewhere) {
  open_pluto();
  (void)written({{Id{"generator.frequency"}, Value{433e6}}});
  fake::fake().tx_drop_frequency = true;
  auto const refused = output(true);
  EXPECT_EQ(refused.outcome, Outcome::rejected);
  EXPECT_NE(refused.message.find("TX LO reads"), std::string::npos) << refused.message;
  EXPECT_FALSE(output_is_on());
  EXPECT_EQ(std::ranges::count(fake::fake().tx_writes(), std::string{"setup_stream"}), 0);
}

TEST_F(Generator, ASoapyADeadTransmitStreamSwitchesTheOutputOffByItself) {
  for(long const code : {-2L, -1L}) { // a stream error at once, a stream that takes nothing after its time limit
    SCOPED_TRACE(code);
    device.reset();
    fake::fake().reset();
    probe.clear_stop();
    open_pluto();
    (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
    ASSERT_EQ(output(true).outcome, Outcome::applied);
    {
      std::scoped_lock const lock{fake::fake().mutex};
      fake::fake().tx_write_result = code;
    }
    // The output reads off once the thread is done with the device; only then is the fake looked at.
    ASSERT_TRUE(wait_for([this] { return !output_is_on(); })) << "no call was made, the thread alone switches off";
    expect_off_on_the_device();
    acquire_until(probe.frames().size() + 2);
    EXPECT_FALSE(output_is_on());
    bool reported = false;
    for(auto const &changed : probe.changed_reports()) {
      reported = reported || find(changed, "generator.output") != nullptr;
    }
    EXPECT_TRUE(reported);
    auto const back = values({Id{"generator.fault"}});
    EXPECT_FALSE(std::get<std::string>(*find(back, "generator.fault")).empty());
  }
}

TEST_F(Generator, ASoapyALostReceiverSwitchesTheOutputOff) {
  open_pluto();
  (void)written({{Id{"generator.gain.pga"}, Value{40.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().read_error = -2;
  EXPECT_FALSE(dev().acquire(probe).has_value());
  expect_off_on_the_device();
}

TEST_F(Generator, ASoapyAFailedWriteSwitchesTheOutputOff) {
  open("lime");
  (void)written({{Id{"generator.gain.pad"}, Value{10.0}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().fail_setups = 2; // the rebuild and the restore
  EXPECT_FALSE(write({{Id{"receiver"}, Value{std::string{"both"}}}}).has_value());
  EXPECT_FALSE(fake::fake().tx_stream_open);
  EXPECT_DOUBLE_EQ(fake::fake().tx_gains.at("PAD"), 0.0);
  EXPECT_DOUBLE_EQ(fake::fake().tx_gains.at("IAMP"), -12.0);
}

TEST_F(Generator, ASoapyKeepsTheCwAtItsFrequencyAcrossAReceiveRateChange) {
  open_pluto();
  (void)written({{Id{"sweep.span"}, Value{700e3}}, {Id{"rbw"}, Value{1e3}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  double const first_rate = fake::fake().tx_sample_rate;
  auto [low, high] = frequencies(next_samples(8192), first_rate);
  EXPECT_NEAR(low, 100e3, 2e3);
  EXPECT_NEAR(high, 100e3, 2e3);
  (void)written({{Id{"sweep.span"}, Value{200e3}}});
  double const rate = fake::fake().tx_sample_rate;
  EXPECT_LT(rate, first_rate / 2);
  EXPECT_DOUBLE_EQ(rate, fake::fake().sample_rate);
  std::tie(low, high) = frequencies(next_samples(8192), rate);
  EXPECT_NEAR(low, 100e3, 1e3);
  EXPECT_NEAR(high, 100e3, 1e3);
  EXPECT_TRUE(output_is_on());
}

TEST_F(Generator, ASoapyRefusesARateThatCannotHoldTheWaveform) {
  open_pluto();
  (void)written({{Id{"sweep.span"}, Value{500e3}}, {Id{"rbw"}, Value{1e3}}, {Id{"generator.offset"}, Value{0.9e6}}});
  auto const refused = output(true);
  EXPECT_EQ(refused.outcome, Outcome::rejected) << "the rate of a 500 kHz window holds no 900 kHz offset";
  EXPECT_NE(refused.message.find("sample rate"), std::string::npos) << refused.message;
  EXPECT_EQ(std::ranges::count(fake::fake().tx_writes(), std::string{"setup_stream"}), 0);

  (void)written({{Id{"sweep.span"}, Value{4e6}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  double const rate = fake::fake().sample_rate;
  auto const report = written({{Id{"rf.sample_rate"}, Value{1e6}}});
  EXPECT_EQ(report.results.front().outcome, Outcome::rejected);
  EXPECT_NE(report.results.front().message.find("output is on"), std::string::npos) << report.results.front().message;
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, rate);
  EXPECT_TRUE(std::get<bool>(*find(values(), "rf.sample_rate.auto"))) << "a refused write leaves the auto on";
  EXPECT_TRUE(output_is_on());
  auto const offset = written({{Id{"generator.offset"}, Value{10e6}}});
  EXPECT_EQ(offset.results.front().outcome, Outcome::rejected);
  EXPECT_DOUBLE_EQ(real(values(), "generator.offset"), 0.9e6);
}

TEST_F(Generator, ASoapyWaveformsHaveTheirSidebandsAndLevel) {
  open_pluto();
  (void)written({{Id{"generator.digital_level"}, Value{-6.0206}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  double const rate = fake::fake().tx_sample_rate;
  std::size_t const count = 65536;
  EXPECT_NEAR(amplitude_at(next_samples(count), 100e3, rate), 0.5, 0.01);

  (void)written(
      {{Id{"generator.waveform"}, Value{std::string{"am"}}}, {Id{"generator.mod_rate"}, Value{20e3}}, {Id{"generator.depth"}, Value{50.0}}});
  auto samples = next_samples(count);
  double const carrier = 0.5 / 1.5; // the level is the envelope's peak
  EXPECT_NEAR(amplitude_at(samples, 100e3, rate), carrier, 0.01);
  EXPECT_NEAR(amplitude_at(samples, 120e3, rate), carrier / 4, 0.01);
  EXPECT_NEAR(amplitude_at(samples, 80e3, rate), carrier / 4, 0.01);
  EXPECT_NEAR(std::abs(*std::ranges::max_element(samples, {}, [](auto sample) { return std::abs(sample); })), 0.5, 0.01);

  (void)written({{Id{"generator.waveform"}, Value{std::string{"fm"}}}, {Id{"generator.deviation"}, Value{40e3}}});
  auto const [low, high] = frequencies(next_samples(count), rate);
  EXPECT_NEAR(low, 60e3, 3e3);
  EXPECT_NEAR(high, 140e3, 3e3);

  (void)written({{Id{"generator.waveform"}, Value{std::string{"two_tone"}}}, {Id{"generator.spacing"}, Value{60e3}}});
  samples = next_samples(count);
  EXPECT_NEAR(amplitude_at(samples, 70e3, rate), 0.25, 0.01);
  EXPECT_NEAR(amplitude_at(samples, 130e3, rate), 0.25, 0.01);
  EXPECT_NEAR(amplitude_at(samples, 100e3, rate), 0.0, 0.01);
}

TEST_F(Generator, ASoapyChangesTheOutputWhileItIsOn) {
  open_pluto();
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const report = written({{Id{"generator.frequency"}, Value{915e6}}, {Id{"generator.gain.pga"}, Value{45.0}}});
  for(auto const &result : report.results) {
    EXPECT_EQ(result.outcome, Outcome::applied) << result.id << " " << result.message;
  }
  EXPECT_DOUBLE_EQ(fake::fake().tx_frequency, 915e6 - 100e3);
  EXPECT_DOUBLE_EQ(tx_gain(), 45.0);
  EXPECT_FALSE(next_samples(100).empty()) << "the transmitter goes on writing";
  EXPECT_EQ(written({{Id{"generator.gain.pga"}, Value{200.0}}}).results.front().outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(tx_gain(), 89.0);
  fake::fake().tx_fail("set_frequency");
  EXPECT_EQ(written({{Id{"generator.frequency"}, Value{433e6}}}).results.front().outcome, Outcome::rejected);
  EXPECT_FALSE(output_is_on()) << "a setting the device refuses switches the output off";
  expect_off_on_the_device();
}

TEST_F(Generator, ASoapyCountsUnderrunsAndReportsThem) {
  open_pluto();
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  (void)next_samples(100);
  {
    std::scoped_lock const lock{fake::fake().mutex};
    fake::fake().tx_stall_once = 100ms;
  }
  ASSERT_TRUE(wait_for([this] {
    auto const back = values({Id{"generator.underruns"}});
    return std::get<std::int64_t>(*find(back, "generator.underruns")) > 0;
  }));
  acquire_until(2);
  bool reported = false;
  for(auto const &changed : probe.changed_reports()) {
    reported = reported || find(changed, "generator.underruns") != nullptr;
  }
  EXPECT_TRUE(reported);
  EXPECT_TRUE(output_is_on()) << "an underrun is counted, not a fault";
}

TEST_F(Generator, ASoapyRefusesTheRxCalibrationWhileTheOutputIsOn) {
  open("lime");
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const result = dev().run("calibrate_rx", {}, probe);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, Code::busy);
  auto const report = written({{Id{"rf.oversampling"}, Value{std::int64_t{4}}}});
  EXPECT_EQ(report.results.front().outcome, Outcome::applied);
  EXPECT_FALSE(next_samples(100).empty());
}

TEST_F(Generator, ASoapyWritesTheLimeReceiversLoAgainAfterTheTransmitters) {
  open("lime");
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  double const receiver_lo = fake::fake().frequency;
  auto const writes = fake::fake().frequency_writes.size();
  (void)written({{Id{"generator.frequency"}, Value{433e6}}});
  ASSERT_GT(fake::fake().frequency_writes.size(), writes) << "the receiver keeps the stale LO";
  EXPECT_DOUBLE_EQ(fake::fake().frequency_writes.back(), receiver_lo);
}

TEST_F(Generator, ASoapyLeavesThePlutoReceiversLoAloneWhenTheTransmitterMoves) {
  open_pluto();
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const writes = fake::fake().frequency_writes.size();
  (void)written({{Id{"generator.frequency"}, Value{433e6}}});
  EXPECT_EQ(fake::fake().frequency_writes.size(), writes);
}

TEST_F(Generator, ASoapyNeverSetsUpTheLimeTransmitStreamWhileTheReceiverRuns) {
  open("lime");
  acquire_until(1);
  ASSERT_TRUE(fake::fake().rx_active);
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  EXPECT_EQ(fake::fake().tx_setups_while_receiving, 0);
  EXPECT_TRUE(fake::fake().rx_active) << "the receiver runs again";
}

// SoapyLMS7 mixes the channels of a receiver set up under a running transmitter until a rate write restarts the streams.
TEST_F(Generator, ASoapyWritesTheRateAfterRebuildingTheReceiverUnderTheOutput) {
  open("lime");
  acquire_until(1);
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().clear_calls();
  auto const report = written({{Id{"receiver"}, Value{std::string{"both"}}}});
  ASSERT_EQ(report.results.front().outcome, Outcome::applied) << report.results.front().message;
  auto const calls = fake::fake().calls();
  auto const activated = std::ranges::find(calls, std::string{"activate_stream"}, &fake::Call::method);
  ASSERT_NE(activated, calls.end());
  EXPECT_NE(std::ranges::find(activated, calls.end(), std::string{"set_sample_rate"}, &fake::Call::method), calls.end());
  EXPECT_TRUE(output_is_on());
}

TEST_F(Generator, ASoapyKeepsTheLimeReceiversRateAfterAnOversamplingWrite) {
  open("lime");
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  ASSERT_EQ(output(false).outcome, Outcome::applied);
  fake::fake().clear_calls();
  (void)written({{Id{"rf.oversampling"}, Value{std::int64_t{4}}}});
  auto const calls = fake::fake().calls();
  auto const setting = std::ranges::find(calls, std::string{"write_device_setting"}, &fake::Call::method);
  ASSERT_NE(setting, calls.end());
  EXPECT_NE(std::ranges::find_if(setting, calls.end(),
                                 [](fake::Call const &call) { return call.method == "set_sample_rate" && call.direction == soapysdr_rx; }),
            calls.end());
}

TEST_F(Generator, ASoapyTheOffsetAndTheCarrierStayInTheirRanges) {
  open_pluto();
  auto const wide = written({{Id{"generator.offset"}, Value{-1e18}}});
  EXPECT_EQ(wide.results.front().outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(real(values(), "generator.offset"), -10e6);
  (void)written({{Id{"generator.frequency"}, Value{0.0}}});
  EXPECT_DOUBLE_EQ(real(values(), "generator.frequency"), 70e6);
}

TEST_F(Generator, ASoapyAnotherReceiverAndAnUnfitRateInOneWriteAreAnswered) {
  open("lime");
  (void)written({{Id{"generator.offset"}, Value{4e6}}, {Id{"rf.sample_rate"}, Value{20e6}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const report = written({{Id{"rf.sample_rate"}, Value{5e6}}, {Id{"receiver"}, Value{std::string{"rx2"}}}});
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_EQ(report.results[0].outcome, Outcome::rejected);
  EXPECT_EQ(report.results[1].outcome, Outcome::applied);
}

TEST_F(Generator, ASoapyBothReceiversAreRefusedWhileTheWaveformNeedsMoreThanTheirRate) {
  open("lime");
  (void)written({{Id{"sweep.span"}, Value{100e6}},
                 {Id{"generator.waveform"}, Value{"fm"}},
                 {Id{"generator.offset"}, Value{10e6}},
                 {Id{"generator.deviation"}, Value{5e6}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const report = written({{Id{"receiver"}, Value{std::string{"both"}}}});
  EXPECT_EQ(report.results.front().outcome, Outcome::rejected);
  EXPECT_NE(std::get<std::string>(*find(values(), "receiver")), "both");
  EXPECT_TRUE(std::get<bool>(*find(values(), "generator.output")));
}

TEST_F(Generator, ASoapyDoesNotSwitchOnTheOutputWhoseTrackingWasRefused) {
  open("lime");
  (void)written({{Id{"sweep.span"}, Value{0.0}}});
  fake::fake().clear_calls();
  auto const report = written({{Id{"generator.tracking"}, Value{true}}, {Id{"generator.output"}, Value{true}}});
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_EQ(report.results[0].outcome, Outcome::rejected);
  EXPECT_EQ(report.results[1].outcome, Outcome::rejected);
  EXPECT_FALSE(output_is_on());
  EXPECT_EQ(std::ranges::count(fake::fake().tx_writes(), std::string{"setup_stream"}), 0);
}

TEST_F(Generator, ASoapySwitchesOffBeforeTheRestOfTheWriteMovesTheCarrier) {
  open("lime");
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  fake::fake().clear_calls();
  (void)written({{Id{"generator.frequency"}, Value{900e6}}, {Id{"generator.output"}, Value{false}}});
  auto const writes = fake::fake().tx_writes();
  EXPECT_LT(std::ranges::find(writes, std::string{"close_stream"}), std::ranges::find(writes, std::string{"set_frequency"}));
  EXPECT_FALSE(output_is_on());
}

TEST_F(Generator, ASoapySwitchesOffBeforeTheReceiverThatTheOutputWouldRefuse) {
  open("lime");
  (void)written({{Id{"sweep.span"}, Value{100e6}},
                 {Id{"generator.waveform"}, Value{"fm"}},
                 {Id{"generator.offset"}, Value{10e6}},
                 {Id{"generator.deviation"}, Value{5e6}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const report = written({{Id{"receiver"}, Value{std::string{"both"}}}, {Id{"generator.output"}, Value{false}}});
  ASSERT_EQ(report.results.size(), 2U);
  EXPECT_EQ(report.results[0].outcome, Outcome::applied) << report.results[0].message;
  EXPECT_EQ(report.results[1].outcome, Outcome::applied);
}

TEST_F(Generator, ASoapyAnFftWindowWhoseRateTheWaveformDoesNotFitIsRefused) {
  open("lime");
  (void)written({{Id{"trace.window"}, Value{"rectangle"}}, {Id{"sweep.span"}, Value{1e3}}, {Id{"rbw"}, Value{60e3}}});
  double const one = real(values(), "rf.sample_rate");
  (void)written({{Id{"trace.window"}, Value{"blackman_harris"}}});
  double const other = real(values(), "rf.sample_rate");
  ASSERT_GT(one, other);
  (void)written({{Id{"trace.window"}, Value{"rectangle"}}, {Id{"generator.offset"}, Value{0.2 * (one + other)}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  auto const report = written({{Id{"trace.window"}, Value{"blackman_harris"}}});
  EXPECT_EQ(report.results.front().outcome, Outcome::rejected);
  EXPECT_EQ(std::get<std::string>(*find(values(), "trace.window")), "rectangle");
  probe.pause_after_frames(1);
  EXPECT_TRUE(dev().acquire(probe).has_value());
}

TEST_F(Generator, ASoapyALowFixedRateNarrowsATrackingSweepToABoundedNumberOfSteps) {
  open("unlisted"); // no rate floor of a driver
  (void)written({{Id{"generator.tracking"}, Value{true}}, {Id{"sweep.center"}, Value{1.9e9}}, {Id{"sweep.span"}, Value{3e9}}});
  (void)written({{Id{"rbw"}, Value{1e3}}, {Id{"rf.sample_rate"}, Value{400e3}}});
  EXPECT_LE(real(values(), "sweep.span"), 10'000 * 0.4 * real(values(), "rf.sample_rate"));
  EXPECT_LT(real(values(), "sweep.span"), 200e6);
}

TEST_F(Generator, ASoapyTakesAPadGainTheLimeRoundsUpByLessThanAStep) {
  open("lime");
  fake::fake().tx_gain_surplus = 1.5;
  (void)written({{Id{"generator.gain.pad"}, Value{4.5}}});
  EXPECT_EQ(output(true).outcome, Outcome::applied);
}

TEST_F(Generator, ASoapyShowsNoLimeRxBandwidthUntilOneWasSet) {
  fake::fake().bandwidth = -1;
  open("lime");
  auto const back = values();
  auto const *value = find(back, "rf.bandwidth");
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(value->index(), 0U) << "-1 Hz is not a bandwidth";
}

TEST_F(Generator, ASoapyShowsNoLimeTxBandwidthUntilOneWasSet) {
  fake::fake().tx_bandwidth = -1;
  open("lime");
  auto const back = values({Id{"generator.bandwidth"}});
  auto const *value = find(back, "generator.bandwidth");
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(value->index(), 0U) << "-1 Hz is not a bandwidth";
}

TEST_F(Generator, ASoapySwitchesOnWhenTheLimeIampCannotGoAsLowAsAsked) {
  fake::fake().tx_gain_floor["IAMP"] = -6.02;
  open("lime");
  (void)written({{Id{"generator.gain.iamp"}, Value{-12.0}}});
  auto const result = output(true);
  EXPECT_EQ(result.outcome, Outcome::applied) << result.message;
  EXPECT_DOUBLE_EQ(real(values(), "generator.gain.iamp"), -6.02);
}

TEST_F(Generator, ASoapyRefusesAnIampFarAboveANegativeGain) {
  fake::fake().tx_gain_floor["IAMP"] = 0;
  open("lime");
  (void)written({{Id{"generator.gain.iamp"}, Value{-12.0}}});
  EXPECT_EQ(output(true).outcome, Outcome::rejected);
}

TEST_F(Generator, ASoapyReportsTheRateTheOutputLeaves) {
  open_pluto();
  auto const report = written({{Id{"rf.sample_rate.auto"}, Value{false}}, {Id{"rf.sample_rate"}, Value{8e6}}, {Id{"generator.output"}, Value{true}}});
  ASSERT_EQ(report.results.at(2).outcome, Outcome::applied) << report.results.at(2).message;
  EXPECT_EQ(report.results.at(1).outcome, Outcome::coerced);
  EXPECT_DOUBLE_EQ(as_number(report.results.at(1).value).value_or(0), real(values(), "rf.sample_rate"));
}

namespace {

class Tracking : public Generator {
protected:
  Device &open_tracking() {
    Device &opened = open_pluto();
    (void)written({{Id{"sweep.span"}, Value{2e6}}, {Id{"sweep.center"}, Value{433e6}}, {Id{"generator.tracking"}, Value{true}}});
    return opened;
  }
  // Counted like the shifted spectrum.
  static std::pair<std::size_t, std::size_t> toned_bins(std::vector<std::complex<float>> const &samples, std::size_t size) {
    std::size_t first = size;
    std::size_t last = 0;
    std::vector<std::complex<float>> const period(samples.begin(), samples.begin() + static_cast<long>(size));
    for(std::size_t bin = 0; bin < size; ++bin) {
      double const tone_hz = static_cast<double>(bin) - (static_cast<double>(size) / 2);
      if(amplitude_at(period, tone_hz, static_cast<double>(size)) > 1e-3) {
        first = std::min(first, bin);
        last = std::max(last, bin);
      }
    }
    return {first, last};
  }
  // The TX LO stands some bins off the RX LO.
  static std::pair<double, double> received_hz(std::pair<std::size_t, std::size_t> bins, std::size_t size) {
    double const bin_hz = fake::fake().tx_sample_rate / static_cast<double>(size);
    double const offset = fake::fake().tx_frequency - fake::fake().frequency;
    return {offset + ((static_cast<double>(bins.first) - (static_cast<double>(size) / 2)) * bin_hz),
            offset + ((static_cast<double>(bins.second) - (static_cast<double>(size) / 2)) * bin_hz)};
  }
  std::size_t fft_size() { return static_cast<std::size_t>(std::get<std::int64_t>(*find(values(), "trace.fft_size"))); }
  Frame sweep() {
    std::size_t const before = probe.frames().size();
    acquire_until(before + 1);
    return probe.frames().back();
  }
};

// LimeSuite reaches a frequency below 30 MHz only with a sample rate near 2 MS/s or higher.
TEST_F(Soapy, ALimeHoldsARateThatTunesBelow30MHz) {
  fake::fake().frequency_range = { {100e3, 3.8e9, 0} };
  open("lime");
  static_cast<void>(written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{100e3}}}));
  EXPECT_LT(fake::fake().sample_rate, 2e6);
  static_cast<void>(written({{Id{"sweep.center"}, Value{7e6}}}));
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 2e6);
  static_cast<void>(written({{Id{"rf.sample_rate"}, Value{1e6}}}));
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 2e6);
  static_cast<void>(written({{Id{"sweep.center"}, Value{100e6}}}));
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 1e6);
}

TEST_F(Generator, ALimeOutputBringsTheRateThatTunesBelow30MHz) {
  open("lime");
  (void)written({{Id{"sweep.center"}, Value{100e6}}, {Id{"sweep.span"}, Value{100e3}}});
  EXPECT_LT(fake::fake().sample_rate, 2e6);
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 2e6);
  EXPECT_DOUBLE_EQ(fake::fake().tx_sample_rate, 2e6);
  ASSERT_EQ(output(false).outcome, Outcome::applied);
  EXPECT_LT(fake::fake().sample_rate, 2e6);
}

// The floor is for an LO below 30 MHz of the window that is taken: not for one above it, nor for the asked span that the fixed rate narrows.
TEST_F(Soapy, ALimeKeepsAFixedLowRateWhereItsLoStaysAbove30MHz) {
  fake::fake().frequency_range = { {100e3, 3.8e9, 0} };
  open("lime");
  static_cast<void>(written({{Id{"rf.sample_rate"}, Value{1e6}}}));
  static_cast<void>(written({{Id{"sweep.start"}, Value{33e6}}, {Id{"sweep.stop"}, Value{33.1e6}}}));
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 1e6);
  static_cast<void>(written({{Id{"sweep.center"}, Value{60e6}}, {Id{"sweep.span"}, Value{100e6}}}));
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 1e6);
}

// LimeSuite tunes the receive filter for the TIA gain in force and keeps it there when the gain changes.
TEST_F(Soapy, ALimeTunesItsReceiveFilterWithTheTiaAtItsTop) {
  fake::fake().frequency_range = { {100e3, 3.8e9, 0} };
  open("lime");
  static_cast<void>(written({{Id{"gain.tia"}, Value{3.0}}}));
  fake::fake().tia_at_filter_tunes.clear();
  static_cast<void>(written({{Id{"sweep.center"}, Value{10e6}}, {Id{"sweep.span"}, Value{1e6}}})); // below 30 MHz
  static_cast<void>(written({{Id{"sweep.center"}, Value{200e6}}}));                                // and back
  EXPECT_FALSE(fake::fake().tia_at_filter_tunes.empty());
  EXPECT_TRUE(std::ranges::all_of(fake::fake().tia_at_filter_tunes, [](double tia) { return tia == 20; }));
  EXPECT_DOUBLE_EQ(real(values({"gain.tia"}), "gain.tia"), 3);
  EXPECT_DOUBLE_EQ(fake::fake().element_gains["TIA"], 3);
}

TEST_F(Soapy, ASoapyAReadBetweenSteppedSweepsKeepsTheLoFrequency) {
  open("lime");
  (void)written({{Id{"sweep.center"}, Value{500e6}}, {Id{"sweep.span"}, Value{200e6}}});
  double const before = real(values({"rf.frequency"}), "rf.frequency");
  acquire_trace_until(1);
  ASSERT_NE(fake::fake().frequency, before) << "the sweep ends on another LO";
  EXPECT_DOUBLE_EQ(real(values({"rf.frequency"}), "rf.frequency"), before);
}

} // namespace

TEST_F(Tracking, ASoapyTrackingSweepsAtTheRateTheTransmitterHoldsWithoutSwitchingTheOutputOn) {
  open_tracking();
  auto const back = values();
  EXPECT_TRUE(std::get<bool>(*find(back, "generator.tracking")));
  EXPECT_FALSE(output_is_on());
  EXPECT_LE(fake::fake().sample_rate, 2.5e6);
  EXPECT_EQ(std::ranges::count(fake::fake().tx_writes(), std::string{"setup_stream"}), 0);
  Frame const frame = sweep();
  EXPECT_EQ(frame.stream, "trace");
  auto const &grid = std::get<Grid>(frame.x.points);
  EXPECT_DOUBLE_EQ(grid.start, 432e6);
  EXPECT_DOUBLE_EQ(grid.stop, 434e6);
  // the window of a tracking sweep is rectangular: the resolution is one bin
  EXPECT_DOUBLE_EQ(real(values(), "rbw"), fake::fake().sample_rate / static_cast<double>(fft_size()));
  // also a window one capture would hold sweeps in steps at that rate
  (void)written({{Id{"sweep.span"}, Value{200e3}}, {Id{"rbw"}, Value{1e3}}});
  (void)sweep();
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, 2.5e6);
  auto const zero = written({{Id{"sweep.span"}, Value{0.0}}});
  EXPECT_EQ(zero.results.front().outcome, Outcome::rejected);
  EXPECT_NE(zero.results.front().message.find("span"), std::string::npos) << zero.results.front().message;
}

// The axis of a stepped sweep, held by a tone at a frequency and not at a bin: in the middle of a step and on both sides of each seam.
class SweepAxis : public Tracking, public testing::WithParamInterface<bool> {};
INSTANTIATE_TEST_SUITE_P(Sweeps, SweepAxis, testing::Bool(), [](auto const &info) { return info.param ? "tracking" : "plain"; });

TEST_P(SweepAxis, ASoapySteppedSweepShowsAToneAtItsFrequency) {
  open("lime");
  double const span = GetParam() ? 20e6 : 100e6;
  double const start = 433e6 - (span / 2);
  (void)written({{Id{"sweep.start"}, Value{start}},
                 {Id{"sweep.stop"}, Value{start + span}},
                 {Id{"rbw"}, Value{20e3}},
                 {Id{"sweep.points"}, Value{std::int64_t{32768}}},
                 {Id{"generator.tracking"}, Value{GetParam()}}});
  if(GetParam()) {
    ASSERT_EQ(output(true).outcome, Outcome::applied);
  }
  (void)sweep();
  fake::fake().frequency_writes.clear();
  (void)sweep();
  std::vector<double> los = fake::fake().frequency_writes;
  std::ranges::sort(los);
  los.erase(std::ranges::unique(los).begin(), los.end());
  std::size_t const steps = los.size();
  ASSERT_GT(steps, 2U);
  double const bin_hz = real(values(), "rf.sample_rate") / static_cast<double>(fft_size());
  double const width = span / static_cast<double>(steps);
  std::vector<double> tones{start + (width / 2)};
  for(std::size_t step = 1; step < steps; ++step) {
    double const seam = start + (width * static_cast<double>(step));
    tones.insert(tones.end(), {seam - (0.6 * bin_hz), seam + (0.6 * bin_hz)});
  }
  for(double const tone : tones) {
    fake::fake().tone_hz = tone;
    Frame const frame = sweep();
    auto const &levels = std::get<std::vector<float>>(frame.channels.at(0).data);
    auto const &grid = std::get<Grid>(frame.x.points);
    auto const top = std::ranges::max_element(levels);
    double const point_hz = (grid.stop - grid.start) / static_cast<double>(grid.count - 1);
    EXPECT_GT(*top, -12.0F) << "no tone at " << tone;
    EXPECT_NEAR(grid.start + (point_hz * static_cast<double>(top - levels.begin())), tone, bin_hz + point_hz);
  }
}

TEST_F(Tracking, ASoapyTrackingPutsTheTransmitLoOnEachStepAndATonePerReadBin) {
  open_tracking();
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  (void)sweep(); // the first step's LO of the next sweep then differs from the one held
  fake::fake().clear_calls();
  fake::fake().frequency_writes.clear();
  (void)sweep();
  auto const calls = fake::fake().calls();
  std::vector<std::string> order;
  for(fake::Call const &call : calls) {
    if(call.method == "read_stream") {
      order.emplace_back("read");
    } else if(call.method == "set_frequency") {
      order.emplace_back(call.direction == rfbench::plugins::soapy::soapysdr_tx ? "tx" : "rx");
    }
  }
  order.erase(std::ranges::unique(order).begin(), order.end()); // a block comes in several reads
  std::size_t const steps = fake::fake().frequency_writes.size();
  ASSERT_GT(steps, 1U) << "2 MHz at the tracking rate is more than one step";
  std::vector<std::string> expected;
  for(std::size_t step = 0; step < steps; ++step) {
    expected.insert(expected.end(), {"rx", "tx", "read"});
  }
  EXPECT_EQ(order, expected) << "each step: the receiver's LO, the transmitter's, then the block";
  // inside the window, above the LO's guard, over a whole step
  double const rate = fake::fake().tx_sample_rate;
  std::size_t const size = fft_size();
  auto const bins = toned_bins(next_samples(size), size);
  auto const [low_hz, high_hz] = received_hz(bins, size);
  double const bin_hz = rate / static_cast<double>(size);
  EXPECT_GE(low_hz, 150e3);
  EXPECT_LE(high_hz, 0.4 * rate);
  EXPECT_NEAR(high_hz - low_hz, 2e6 / static_cast<double>(steps), 3 * bin_hz);
  // on the other side of its own LO, so nothing of its baseband falls on a bin read
  EXPECT_LT(bins.second, size / 2);
  EXPECT_GE(static_cast<double>(bins.first) - (static_cast<double>(size) / 2), -0.4 * static_cast<double>(size));
  // the peak is the digital level
  auto const samples = next_samples(size);
  EXPECT_NEAR(std::abs(*std::ranges::max_element(samples, {}, [](auto sample) { return std::abs(sample); })), std::pow(10.0, -6.0 / 20), 0.01);
}

TEST_F(Tracking, ASoapyTrackingPutsTheTonesBelowTheLoWhereTheWindowStartsAtTheBandEdge) {
  open_tracking();
  (void)written({{Id{"sweep.start"}, Value{70e6}}, {Id{"sweep.stop"}, Value{70.5e6}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  (void)sweep();
  EXPECT_GT(fake::fake().frequency, 70.5e6) << "no LO below the band";
  EXPECT_LT(fake::fake().tx_frequency, fake::fake().frequency);
  std::size_t const size = fft_size();
  auto const bins = toned_bins(next_samples(size), size);
  EXPECT_GT(bins.first, size / 2);
  auto const [low_hz, high_hz] = received_hz(bins, size);
  EXPECT_LT(high_hz, -150e3);
  EXPECT_LT(low_hz, high_hz);
}

TEST_F(Tracking, ASoapyTrackingFollowsAChangedSpanWithTheOutputOn) {
  open_tracking();
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  (void)sweep();
  std::size_t const size = fft_size();
  auto const wide = toned_bins(next_samples(size), size);
  (void)written({{Id{"sweep.span"}, Value{200e3}}});
  Frame const frame = sweep();
  EXPECT_TRUE(output_is_on());
  EXPECT_DOUBLE_EQ(std::get<Grid>(frame.x.points).start, 432.9e6);
  std::size_t const narrow_size = fft_size();
  auto const narrow = toned_bins(next_samples(narrow_size), narrow_size);
  EXPECT_LT(narrow.second - narrow.first, wide.second - wide.first);
}

TEST_F(Tracking, ASoapyTrackingOutputGoesOffWhenTheSweepStopsAndWhenTheModeChanges) {
  open_tracking();
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  acquire_until_idle(1);
  EXPECT_FALSE(output_is_on());
  expect_off_on_the_device();

  ASSERT_EQ(output(true).outcome, Outcome::applied);
  (void)written({{Id{"generator.tracking"}, Value{false}}});
  EXPECT_FALSE(output_is_on());
  expect_off_on_the_device();

  // the fixed carrier stays on when the sweep stops
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  acquire_until_idle(probe.frames().size() + 1);
  EXPECT_TRUE(output_is_on());
}

// A gap in what the transmitter sends takes away part of a step's signal while the rest stays.
class LostStep : public Tracking, public testing::WithParamInterface<std::string> {};
INSTANTIATE_TEST_SUITE_P(Receivers, LostStep, testing::Values("rx1", "both"), [](auto const &info) { return info.param; });

TEST_P(LostStep, ASoapyTrackingCapturesAStepThatLostItsSignalOnceMore) {
  fake::fake().set_pluto();
  fake::fake().num_channels = 2;
  fake::fake().second_tone_amplitude = 0; // nothing is cabled to the second receiver
  open("plutosdr");
  (void)written({{Id{"receiver"}, Value{GetParam()}}});
  (void)written({{Id{"sweep.span"}, Value{2e6}}, {Id{"sweep.center"}, Value{433e6}}, {Id{"generator.tracking"}, Value{true}}});
  fake::fake().no_stream_time = true; // as the plutosdr, whose stale samples are dropped by count
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  // 300 kHz above the LO, inside the part of every step that is read
  fake::fake().tone_bin = std::llround(300e3 / fake::fake().sample_rate * static_cast<double>(fft_size()));
  // and a stronger one beside it that no gap takes away
  fake::fake().steady_bin = std::llround(600e3 / fake::fake().sample_rate * static_cast<double>(fft_size()));
  fake::fake().steady_amplitude = 1.0;
  fake::fake().tone_amplitude = 0.5;
  (void)sweep(); // the next sweep has one to compare with
  struct Taken {
    int reads = 0;
    std::ptrdiff_t strong = 0; // the points that carry the tone
  };
  auto const take = [&] {
    int const before = fake::fake().read_count;
    Frame const frame = sweep();
    auto const &levels = std::get<std::vector<float>>(frame.channels.at(0).data);
    return Taken{.reads = fake::fake().read_count - before, .strong = std::ranges::count_if(levels, [](float level) { return level > -20; })};
  };
  fake::fake().frequency_writes.clear();
  Taken const whole = take();
  // every receiver is tuned at every step
  auto const steps = static_cast<int>(fake::fake().frequency_writes.size()) / (GetParam() == "both" ? 2 : 1);
  ASSERT_GT(steps, 1);
  ASSERT_GT(whole.strong, 0);
  int const per_step = whole.reads / steps;
  // the first `captures` captures of the second step of the next sweep carry no tone
  auto const silence_second_step = [&](int captures) {
    fake::fake().silent_reads.clear();
    for(int read = per_step + 1; read <= per_step * (1 + captures); ++read) {
      fake::fake().silent_reads.insert(fake::fake().read_count + read);
    }
  };
  silence_second_step(1);
  Taken const recovered = take();
  EXPECT_EQ(recovered.reads, whole.reads + per_step) << "one more capture, past the blocks queued before it";
  EXPECT_EQ(recovered.strong, whole.strong);
  silence_second_step(2);
  Taken const lost = take();
  EXPECT_EQ(lost.reads, whole.reads + per_step) << "the second capture stands";
  EXPECT_LT(lost.strong, whole.strong);
}

TEST_F(Tracking, ASoapyACarrierHoldsThePlutoRateDownAndGivesItBack) {
  open_pluto();
  (void)written({{Id{"sweep.span"}, Value{4e6}}});
  double const free_rate = fake::fake().sample_rate;
  ASSERT_GT(free_rate, 2.5e6);
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  EXPECT_LE(fake::fake().sample_rate, 2.5e6);
  EXPECT_LE(fake::fake().tx_sample_rate, 2.5e6);
  ASSERT_EQ(output(false).outcome, Outcome::applied);
  EXPECT_DOUBLE_EQ(fake::fake().sample_rate, free_rate);
}

TEST_F(Tracking, ASoapyAPlutoStepDropsWhatTheReceiveBuffersStillHold) {
  fake::fake().set_pluto();
  fake::fake().no_stream_time = true;
  open("plutosdr");
  (void)written({{Id{"sweep.span"}, Value{40e6}}});
  fake::fake().clear_calls();
  (void)sweep();
  auto const setups = fake::fake().setup_calls();
  ASSERT_FALSE(setups.empty());
  ASSERT_TRUE(setups.back().kwargs.contains("bufflen"));
  std::size_t const buffer = std::stoul(setups.back().kwargs.at("bufflen"));
  auto const calls = fake::fake().calls();
  auto const reads = static_cast<std::size_t>(std::ranges::count(calls, std::string{"read_stream"}, &fake::Call::method));
  std::size_t const steps = static_cast<std::size_t>(std::ranges::count(calls, std::string{"set_frequency"}, &fake::Call::method));
  EXPECT_GE(reads * fft_size(), steps * 5 * buffer);
}

// The LimeSDR's receiver is written again after the transmitter: at the LO of the step, not of the sweep's first.
TEST_F(Tracking, ASoapyLimeTrackingKeepsTheReceiverOnEachStepsLo) {
  open("lime");
  (void)written({{Id{"sweep.span"}, Value{20e6}}, {Id{"sweep.center"}, Value{433e6}}, {Id{"generator.tracking"}, Value{true}}});
  ASSERT_EQ(output(true).outcome, Outcome::applied);
  (void)sweep();
  fake::fake().frequency_writes.clear();
  (void)sweep();
  std::vector<double> const writes = fake::fake().frequency_writes;
  ASSERT_GE(writes.size(), 4U) << "more than one step";
  ASSERT_EQ(writes.size() % 2, 0U);
  for(std::size_t step = 0; step < writes.size(); step += 2) {
    EXPECT_DOUBLE_EQ(writes[step + 1], writes[step]) << "step " << step / 2;
  }
}
