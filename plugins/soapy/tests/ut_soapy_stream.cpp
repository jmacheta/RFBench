#include <algorithm>
#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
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

} // namespace
