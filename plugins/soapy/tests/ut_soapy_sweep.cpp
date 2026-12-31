#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "fake_soapy.hpp"
#include "soapy_fixture.hpp"

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/plugins/soapy/soapy_device.hpp"
#include "rfbench/test_support/latency.hpp"

namespace {

using namespace soapy_test;
using soapy_test::Soapy;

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

TEST_F(Soapy, ASoapyAReadBetweenSteppedSweepsKeepsTheLoFrequency) {
  open("lime");
  (void)written({{Id{"sweep.center"}, Value{500e6}}, {Id{"sweep.span"}, Value{200e6}}});
  double const before = real(values({"rf.frequency"}), "rf.frequency");
  acquire_trace_until(1);
  ASSERT_NE(fake::fake().frequency, before) << "the sweep ends on another LO";
  EXPECT_DOUBLE_EQ(real(values({"rf.frequency"}), "rf.frequency"), before);
}

} // namespace
