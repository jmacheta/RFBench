// The soapy plugin on the fake of the Soapy interface (doc/plugins/soapy.md §5): ranges, settings and stream samples are
// scripted and every call is logged with its direction. No test needs SoapySDR or hardware, except the module-load test,
// whose discover runs the real enumeration of the drivers in the list and only checks it does not fail.

#include <algorithm>
#include <chrono>
#include <complex>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/device/runner.hpp"

#include "fake_soapy.hpp"
#include "soapy_device.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::soapy;
using namespace std::chrono_literals;
using steady_time = std::chrono::steady_clock::time_point;
namespace fake = rfbench::plugins::soapy::fake;

// Records the frames and the busy states of a direct acquire; stop_requested follows a script.
class Probe final : public Sink {
public:
  void report(double, std::string_view) override {}
  void busy_until(steady_time, std::string_view) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override {
    std::function<StopReason()> script;
    {
      std::scoped_lock const lock{mutex_};
      script = script_;
    }
    return script ? script() : StopReason::none;
  }
  void frame(Frame frame) override {
    std::scoped_lock const lock{mutex_};
    frames_.push_back(std::move(frame));
  }
  void changed(Values, std::uint64_t) override {}
  void schema_changed() override {}

  void pause_after_frames(std::size_t n) {
    std::scoped_lock const lock{mutex_};
    script_ = [this, n] { return frames_.size() >= n ? StopReason::pause : StopReason::none; };
  }
  void idle_after_frames(std::size_t n) {
    std::scoped_lock const lock{mutex_};
    script_ = [this, n] { return frames_.size() >= n ? StopReason::idle : StopReason::none; };
  }
  void idle_after_iq_frames(std::size_t n) {
    std::scoped_lock const lock{mutex_};
    script_ = [this, n] { return iq_frames() >= n ? StopReason::idle : StopReason::none; };
  }
  [[nodiscard]] std::vector<Frame> frames() const {
    std::scoped_lock const lock{mutex_};
    return frames_;
  }
  [[nodiscard]] std::size_t iq_frames() const {
    std::scoped_lock const lock{mutex_};
    return std::ranges::count_if(frames_, [](Frame const &f) { return f.stream == "iq"; });
  }
  [[nodiscard]] std::size_t trace_frames() const {
    std::scoped_lock const lock{mutex_};
    return std::ranges::count_if(frames_, [](Frame const &f) { return f.stream == "trace"; });
  }

private:
  mutable std::mutex mutex_;
  std::function<StopReason()> script_;
  std::vector<Frame> frames_;
};

class QuietHost final : public Host {
public:
  void log(Level, std::string) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

// The runner events of the close test; it only has to not block.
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

class Soapy : public testing::Test {
protected:
  void SetUp() override {
    fake::fake().reset();
    fake::pluto_enumerated().clear();
  }
  void TearDown() override {
    device_.reset();
    fake::fake().release_reads();
    fake::fake().reset();
  }

  Device &open() {
    auto opened = open_soapy(fake::make(), host_, probe_, clock_);
    EXPECT_TRUE(opened.has_value()) << (opened ? "" : opened.error().message);
    device_ = std::move(*opened);
    return *device_;
  }
  Device &dev() { return *device_; }
  Result<WriteReport> write(Values changes) { return dev().write(changes, probe_); }
  WriteReport written(Values changes) {
    auto report = write(std::move(changes));
    EXPECT_TRUE(report.has_value()) << (report ? "" : report.error().message);
    return report ? *report : WriteReport{};
  }
  Values values(std::vector<Id> ids = {}) {
    auto out = dev().read(ids, probe_);
    EXPECT_TRUE(out.has_value()) << (out ? "" : out.error().message);
    return out ? *out : Values{};
  }
  // runs acquire until n more frames have arrived in total
  void acquire_until(std::size_t frames) {
    probe_.pause_after_frames(frames);
    auto result = dev().acquire(probe_);
    EXPECT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  }
  // runs acquire until n more frames have arrived, then returns on idle (the stream is deactivated, §3)
  void acquire_until_idle(std::size_t frames) {
    probe_.idle_after_frames(frames);
    auto result = dev().acquire(probe_);
    EXPECT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  }

  SteadyClock clock_;
  QuietHost host_;
  Probe probe_;
  std::unique_ptr<Device> device_;
};

TEST_F(Soapy, TheSoapyModuleLoads) {
  auto library = PluginLibrary::load(RFBENCH_UT_MODULE_SOAPY);
  ASSERT_TRUE(library.has_value()) << library.error().message;
  EXPECT_EQ(library.value()->driver().name(), "soapy");
  // discover runs the real enumeration of the drivers in the list; it returns with or without a device attached
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = library.value()->driver().discover(context);
  SUCCEED() << "discovery returned " << found.size() << " device(s)";
}

TEST_F(Soapy, ASoapyBuildsTheSchemaFromTheFakeRanges) {
  open();
  Schema const schema = dev().schema();
  EXPECT_EQ(schema.device_label, "LimeSDR-USB 0009070602503135");
  auto const *rate = find_param(schema, "rf.sample_rate");
  ASSERT_NE(rate, nullptr);
  // the fake's sample rate range has a gap, so the schema carries both ranges (device model §3)
  ASSERT_EQ(rate->ranges.size(), 2u);
  EXPECT_DOUBLE_EQ(rate->ranges[0].min, 1);
  EXPECT_DOUBLE_EQ(rate->ranges[0].max, 20e6);
  EXPECT_DOUBLE_EQ(rate->ranges[1].min, 20e6 + 1);
  EXPECT_DOUBLE_EQ(rate->ranges[1].max, 61e6);

  auto const *freq = find_param(schema, "rf.frequency");
  ASSERT_NE(freq, nullptr);
  ASSERT_EQ(freq->ranges.size(), 1u);
  EXPECT_DOUBLE_EQ(freq->ranges[0].min, 70e6);
  EXPECT_DOUBLE_EQ(freq->ranges[0].max, 6e9);

  auto const *gain = find_param(schema, "gain");
  ASSERT_NE(gain, nullptr);
  EXPECT_DOUBLE_EQ(gain->ranges[0].min, 0);
  EXPECT_DOUBLE_EQ(gain->ranges[0].max, 72);

  auto const *bandwidth = find_param(schema, "rf.bandwidth");
  ASSERT_NE(bandwidth, nullptr);
  ASSERT_EQ(bandwidth->ranges.size(), 1u);
  EXPECT_DOUBLE_EQ(bandwidth->ranges[0].min, 200e3);
  EXPECT_DOUBLE_EQ(bandwidth->ranges[0].max, 28e6);

  // the info parameters are read-only in the schema (the document says access r)
  for (char const *id : {"info.driver", "info.hardware", "info.serial", "info.name"}) {
    auto const *p = find_param(schema, id);
    ASSERT_NE(p, nullptr) << id;
    EXPECT_EQ(p->access, Access::read) << id;
  }

  // one gain parameter per listGains element, and the antenna choices
  EXPECT_NE(find_param(schema, "gain.lna"), nullptr);
  EXPECT_NE(find_param(schema, "gain.tia"), nullptr);
  auto const *antenna = find_param(schema, "antenna");
  ASSERT_NE(antenna, nullptr);
  ASSERT_EQ(antenna->choices.size(), 3u);
  EXPECT_EQ(antenna->choices[0].id, "lnap");
  EXPECT_EQ(antenna->choices[0].label, "LNAP");

  auto const *fft = find_param(schema, "trace.fft_size");
  ASSERT_NE(fft, nullptr);
  EXPECT_EQ(fft->tag, "spectrum.points");
  EXPECT_FALSE(fft->allowed.empty());

  ASSERT_EQ(schema.streams.size(), 2u);
  EXPECT_EQ(schema.streams[0].id, "iq");
  EXPECT_EQ(schema.streams[0].kind, StreamKind::iq);
  EXPECT_EQ(schema.streams[1].id, "trace");
  EXPECT_EQ(schema.streams[1].kind, StreamKind::trace);
}

TEST_F(Soapy, ASoapyReadsBackEverySetting) {
  open();
  auto const report = written({{Id{"rf.frequency"}, Value{200e6}},
                               {Id{"rf.sample_rate"}, Value{4e6}},
                               {Id{"rf.bandwidth"}, Value{2e6}},
                               {Id{"gain"}, Value{30.0}},
                               {Id{"gain.lna"}, Value{25.0}},
                               {Id{"antenna"}, Value{std::string{"lnaw"}}},
                               {Id{"channel"}, Value{std::int64_t{1}}},
                               {Id{"trace.fft_size"}, Value{std::int64_t{2048}}},
                               {Id{"trace.window"}, Value{std::string{"hann"}}}});
  for (auto const &result : report.results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << result.id << ": " << result.message;
  }
  auto const back = values();
  EXPECT_DOUBLE_EQ(real(back, "rf.frequency"), 200e6);
  EXPECT_DOUBLE_EQ(real(back, "rf.sample_rate"), 4e6);
  EXPECT_DOUBLE_EQ(real(back, "rf.bandwidth"), 2e6);
  EXPECT_DOUBLE_EQ(real(back, "gain"), 30.0);
  EXPECT_DOUBLE_EQ(real(back, "gain.lna"), 25.0);
  EXPECT_EQ(std::get<std::string>(*find(back, "antenna")), "lnaw");
  EXPECT_EQ(std::get<std::int64_t>(*find(back, "channel")), 1);
  EXPECT_EQ(std::get<std::int64_t>(*find(back, "trace.fft_size")), 2048);
  EXPECT_EQ(std::get<std::string>(*find(back, "trace.window")), "hann");
}

TEST_F(Soapy, ASoapyIqBlocksHaveTheSizeAndTimestamps) {
  open(); // default fft_size 4096, sample_rate 2e6
  acquire_until(2);
  auto const frames = probe_.frames();
  ASSERT_GE(frames.size(), 1u);
  Frame const &iq = frames[0];
  EXPECT_EQ(iq.stream, "iq");
  auto const *samples = std::get_if<std::vector<std::complex<float>>>(&iq.channels[0].data);
  ASSERT_NE(samples, nullptr);
  EXPECT_EQ(samples->size(), 4096u);
  auto const &grid = std::get<Grid>(iq.x.points);
  EXPECT_EQ(grid.count, 4096u);
  EXPECT_DOUBLE_EQ(grid.start, 0.0);
  EXPECT_DOUBLE_EQ(grid.stop, 4096.0 / 2e6);
  EXPECT_EQ(iq.x.unit, "s");

  acquire_until(4); // the next block continues the stream
  auto const more = probe_.frames();
  ASSERT_GE(more.size(), 3u);
  EXPECT_EQ(more[2].stream, "iq");
  auto const &grid2 = std::get<Grid>(more[2].x.points);
  EXPECT_DOUBLE_EQ(grid2.start, 4096.0 / 2e6);
  EXPECT_DOUBLE_EQ(grid2.stop, 2 * 4096.0 / 2e6);

  // a settings-sequence change restarts the iq stream: x starts again at 0 (device model §6.3)
  Values const changes{{Id{"rf.frequency"}, Value{200e6}}};
  (void)written(changes);
  acquire_until(6);
  auto const restarted = probe_.frames();
  ASSERT_GE(restarted.size(), 5u);
  EXPECT_EQ(restarted[4].stream, "iq");
  auto const &grid3 = std::get<Grid>(restarted[4].x.points);
  EXPECT_DOUBLE_EQ(grid3.start, 0.0);
  EXPECT_DOUBLE_EQ(grid3.stop, 4096.0 / 2e6);
}

TEST_F(Soapy, ASoapyOverflowSetsGapOnTheNextFrame) {
  fake::fake().overflow_nth = 2; // the second read_stream call overflows
  open();
  acquire_until(4); // read 1 -> 2 frames, read 2 overflows, read 3 -> 2 frames with gap
  auto const frames = probe_.frames();
  ASSERT_GE(frames.size(), 3u);
  EXPECT_EQ(frames[0].stream, "iq");
  EXPECT_FALSE(frames[0].gap);
  EXPECT_EQ(frames[2].stream, "iq");
  EXPECT_TRUE(frames[2].gap); // the frame after the overflow carries the gap
}

TEST_F(Soapy, ASoapyTimestampJumpSetsGapAndMovesTheTime) {
  // SoapyLMS7's readStream never reports the drop: only the stream time shows it (doc/plugins/soapy.md §3).
  fake::fake().time_jump_ns = 6000000; // one read's timestamp jumps 6 ms ahead of the next block
  open();                              // 2 MS/s, FFT 4096: one block is 2.048 ms
  acquire_until(3);                    // block 0 -> iq + trace, block 1 -> the jumped iq frame
  auto const frames = probe_.frames();
  ASSERT_GE(frames.size(), 3u);
  EXPECT_EQ(frames[0].stream, "iq");
  EXPECT_FALSE(frames[0].gap);
  EXPECT_EQ(frames[2].stream, "iq");
  EXPECT_TRUE(frames[2].gap) << "the timestamp jump set no gap";
  auto const &grid = std::get<Grid>(frames[2].x.points);
  EXPECT_DOUBLE_EQ(grid.start, 0.008048) << "the frame's time did not move by the real jump"; // 2.048 ms + the 6 ms jump
}

TEST_F(Soapy, ASoapyDeliversAtMostThirtyTraceFramesPerSecondOfStream) {
  open(); // 2 MS/s, FFT 4096: one block is 2.048 ms, so 488 blocks are 1 s of stream time
  probe_.idle_after_iq_frames(488);
  auto const result = dev().acquire(probe_);
  ASSERT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  EXPECT_EQ(probe_.iq_frames(), 488u);
  EXPECT_GE(probe_.trace_frames(), 29u) << "one trace frame per 1/30 s of stream time is fewer than 29";
  EXPECT_LE(probe_.trace_frames(), 31u) << "the trace stream runs faster than 30 frames/s of stream time";
}

TEST_F(Soapy, ASoapyDropsTheStaleSamplesAfterAWrite) {
  // the first two blocks after the write carry the stream time before it, so they are dropped (§3)
  fake::fake().time_lag_ns = 2 * 2048000;
  open();
  acquire_until(2); // one block: iq + trace; the fake's clock is now one block ahead of the start
  int const reads_before = fake::fake().read_count;
  std::size_t const iq_before = probe_.iq_frames();
  (void)written({{Id{"rf.frequency"}, Value{200e6}}});
  probe_.pause_after_frames(probe_.frames().size() + 2); // the next run delivers one iq and one trace frame
  auto const result = dev().acquire(probe_);
  ASSERT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  EXPECT_EQ(probe_.iq_frames(), iq_before + 1u);
  EXPECT_EQ(fake::fake().read_count, reads_before + 3) << "the stale blocks were not dropped";
}

TEST_F(Soapy, ASoapyFftOfAKnownToneFindsTheBinAndLevel) {
  fake::fake().tone_bin = 256; // a tone at FFT bin 256 of the 4096-point block, amplitude 1.0
  fake::fake().tone_amplitude = 1.0;
  open();
  acquire_until(2);
  auto const frames = probe_.frames();
  Frame const *trace = nullptr;
  for (Frame const &frame : frames) {
    if (frame.stream == "trace") {
      trace = &frame;
      break;
    }
  }
  ASSERT_NE(trace, nullptr);
  auto const *magnitude = std::get_if<std::vector<float>>(&trace->channels[0].data);
  ASSERT_NE(magnitude, nullptr);
  ASSERT_EQ(magnitude->size(), 4096u);
  auto const peak = std::max_element(magnitude->begin(), magnitude->end());
  // fft-shift puts bin 256 at index (256 + 4096/2) mod 4096 = 2304
  EXPECT_EQ(static_cast<std::size_t>(peak - magnitude->begin()), 2304u);
  EXPECT_NEAR(*peak, 0.0, 0.1); // a unit-amplitude tone with a rectangular window reads 0 dBFS
}

TEST_F(Soapy, ASoapyMakesNoTransmitCall) {
  open();
  Values const changes{{Id{"rf.frequency"}, Value{200e6}},
                       {Id{"rf.sample_rate"}, Value{4e6}},
                       {Id{"rf.bandwidth"}, Value{2e6}},
                       {Id{"gain"}, Value{30.0}},
                       {Id{"gain.lna"}, Value{10.0}},
                       {Id{"antenna"}, Value{std::string{"lnaw"}}},
                       {Id{"channel"}, Value{std::int64_t{1}}}, // the channel write rebuilds the stream (§4)
                       {Id{"trace.fft_size"}, Value{std::int64_t{1024}}},
                       {Id{"trace.window"}, Value{std::string{"hann"}}}};
  (void)written(changes);
  acquire_until(2);
  EXPECT_FALSE(fake::fake().saw_tx()) << "the plugin made a call with SOAPY_SDR_TX";
  EXPECT_TRUE(fake::fake().every_setup_skips_calibration()) << "a stream was set up without skipCal (§2b)";
}

TEST_F(Soapy, ASoapyRejectsWritesOutsideTheRanges) {
  open();
  // the fake's sample rate range has a gap between 20 MHz and 20 MHz + 1: a value inside it is rejected without a device call
  auto const gap = write({{Id{"rf.sample_rate"}, Value{20e6 + 0.5}}});
  ASSERT_TRUE(gap.has_value());
  ASSERT_EQ(gap->results.size(), 1u);
  EXPECT_EQ(gap->results[0].outcome, Outcome::rejected);
  EXPECT_EQ(fake::fake().sample_rate, 2e6); // the rejected write did not touch the device
  auto const low = write({{Id{"rf.frequency"}, Value{1e6}}});
  ASSERT_TRUE(low.has_value());
  ASSERT_EQ(low->results.size(), 1u);
  EXPECT_EQ(low->results[0].outcome, Outcome::rejected);
}

TEST_F(Soapy, ASoapyRejectsWritesToReadOnlyParameters) {
  open();
  auto const report = write({{Id{"info.serial"}, Value{std::string{"9"}}}});
  ASSERT_TRUE(report.has_value()) << report.error().message;
  ASSERT_EQ(report->results.size(), 1u);
  EXPECT_EQ(report->results[0].outcome, Outcome::rejected);
  EXPECT_NE(report->results[0].message.find("read-only"), std::string::npos) << report->results[0].message;
}

TEST_F(Soapy, ASoapyIdleStopsTheHardwareStream) {
  open();
  acquire_until(2);
  // the open already activated the stream; idle deactivates it (device model §4.5) without closing it
  EXPECT_EQ(fake::fake().activate_count, 1);
  acquire_until_idle(4);
  auto const deactivated = std::ranges::count_if(fake::fake().calls(),
                                                 [](fake::Call const &call) { return call.method == "deactivate_stream"; });
  EXPECT_EQ(deactivated, 1);
  // the next acquire re-activates the same handle (no second setup_stream) and delivers again
  probe_.pause_after_frames(6);
  auto result = dev().acquire(probe_);
  ASSERT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  EXPECT_EQ(fake::fake().activate_count, 2);
  EXPECT_EQ(fake::fake().setup_count, 1);
  EXPECT_GE(probe_.frames().size(), 5u); // a frame arrived after the re-activation
}

TEST_F(Soapy, ASoapyRateWriteDoesNotRebuildTheStream) {
  open();
  // SoapyLMS7 deactivates and re-activates its own streams in setSampleRate, so the plugin does not rebuild (§3)
  (void)written({{Id{"rf.sample_rate"}, Value{4e6}}});
  EXPECT_EQ(fake::fake().setup_count, 1) << "the rate write rebuilt the stream";
  EXPECT_EQ(fake::fake().activate_count, 1) << "the rate write activated a second stream";
}

TEST_F(Soapy, ASoapyChannelWriteRebuildsTheSchemaOfTheNewChannel) {
  open();
  ASSERT_EQ(find_param(dev().schema(), "gain.vga"), nullptr) << "the first channel has no VGA element";
  auto const report = written({{Id{"channel"}, Value{std::int64_t{1}}}});
  EXPECT_TRUE(report.schema_changed) << "the write changed the schema and did not say so";
  Schema const schema = dev().schema();
  EXPECT_NE(find_param(schema, "gain.vga"), nullptr) << "the new channel's gain element is missing";
  auto const *antenna = find_param(schema, "antenna");
  ASSERT_NE(antenna, nullptr);
  EXPECT_EQ(antenna->choices.size(), 4u) << "the new channel's antennas are missing";
  EXPECT_EQ(std::get<std::int64_t>(*find(values(), "channel")), 1);
}

TEST_F(Soapy, ASoapyWriteWhileIdleKeepsTheStreamIdle) {
  open();
  acquire_until_idle(2); // the stream is deactivated, nobody watches
  int const activates = fake::fake().activate_count;
  (void)written({{Id{"channel"}, Value{std::int64_t{1}}}}); // a channel write rebuilds the stream (§4)
  EXPECT_EQ(fake::fake().setup_count, 2) << "the rebuild did not set the stream up again";
  EXPECT_EQ(fake::fake().activate_count, activates) << "a rebuild while idle activated the stream";
  probe_.pause_after_frames(probe_.frames().size() + 1);
  auto const result = dev().acquire(probe_);
  ASSERT_TRUE(result.has_value()) << (result ? "" : result.error().message);
  EXPECT_EQ(fake::fake().activate_count, activates + 1) << "the next acquire did not re-activate the stream";
}

TEST_F(Soapy, ASoapyDriverRejectsABadAddress) {
  SoapyDriver driver;
  // none of these makes a device: the rejection comes before the SoapySDR call
  EXPECT_EQ(driver.open("fsh:/dev/null", host_, probe_).error().code, Code::invalid_argument);
  EXPECT_EQ(driver.open("soapy:bogus=1", host_, probe_).error().code, Code::invalid_argument);
  EXPECT_EQ(driver.open("soapy:driver=lime?extra=1", host_, probe_).error().code, Code::invalid_argument);
  EXPECT_EQ(driver.open("soapy:", host_, probe_).error().code, Code::invalid_argument);
  // a driver the plugin does not list is rejected before any device is made (§1)
  auto const unlisted = driver.open("soapy:driver=rtlsdr", host_, probe_);
  ASSERT_FALSE(unlisted.has_value());
  EXPECT_EQ(unlisted.error().code, Code::invalid_argument);
  EXPECT_NE(unlisted.error().message.find("rtlsdr"), std::string::npos) << unlisted.error().message;
}

TEST_F(Soapy, ASoapyCloseDuringAReadStreamReturnsWithin200Ms) {
  fake::fake().block_reads = true; // read_stream waits out its timeout instead of returning data
  auto opened = open_soapy(fake::make(), host_, probe_, clock_);
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  RunnerRecorder recorder;
  DeviceRunner runner{nullptr, std::move(*opened), std::make_unique<QuietHost>(), recorder, clock_};
  runner.watch();
  std::this_thread::sleep_for(100ms); // let acquire start and block in read_stream
  auto const start = std::chrono::steady_clock::now();
  runner.close();
  auto const elapsed = std::chrono::steady_clock::now() - start;
  EXPECT_LT(elapsed, 200ms);
  fake::fake().release_reads();
}

// ---- the plutosdr driver on the Pluto-like fake (doc/plugins/soapy.md §6e) ----

TEST_F(Soapy, ASoapyPlutoDiscoversTheUsbAndIpAddresses) {
  SoapyDriver driver(fake::pluto_enumerate);
  DiscoveryContext context;
  context.deadline = std::chrono::steady_clock::now() + 10s;
  auto const found = driver.discover(context);
  ASSERT_EQ(found.size(), 2u);
  EXPECT_EQ(found[0].address, "soapy:driver=plutosdr,uri=usb:3.45.5");
  EXPECT_EQ(found[0].label, "PlutoSDR #0 usb:3.45.5"); // the module's label shows the transport (§6a)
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
  ASSERT_EQ(found.size(), 2u);
  // Discovery walked the plugin's driver list and touched nothing else: it never makes a device, so the fake saw no call
  // into the Soapy interface at all (§6a).
  EXPECT_EQ(fake::pluto_enumerated(), (std::vector<std::string>{"lime", "plutosdr"})) << "discovery did not walk the list";
  EXPECT_TRUE(fake::fake().calls().empty()) << "discovery touched a device";
  EXPECT_EQ(fake::fake().setup_count, 0);
}

TEST_F(Soapy, ASoapyPlutoBuildsTheSchemaFromItsRanges) {
  fake::fake().set_pluto();
  open();
  Schema const schema = dev().schema();
  EXPECT_EQ(schema.device_label, "ADALM-PLUTO"); // no "name" key and no serial, so the hardware key stands (§6b)
  auto const *rate = find_param(schema, "rf.sample_rate");
  ASSERT_NE(rate, nullptr);
  ASSERT_EQ(rate->ranges.size(), 1u);
  EXPECT_DOUBLE_EQ(rate->ranges[0].min, 25e6 / 384);
  EXPECT_DOUBLE_EQ(rate->ranges[0].max, 61440000);
  auto const *bandwidth = find_param(schema, "rf.bandwidth");
  ASSERT_NE(bandwidth, nullptr);
  EXPECT_EQ(bandwidth->ranges.size(), 11u) << "the module's discrete bandwidth list is not the schema's ranges";
  EXPECT_DOUBLE_EQ(bandwidth->ranges.front().min, 0.2e6);
  EXPECT_DOUBLE_EQ(bandwidth->ranges.back().max, 10e6);
  auto const *gain = find_param(schema, "gain");
  ASSERT_NE(gain, nullptr);
  EXPECT_DOUBLE_EQ(gain->ranges[0].min, 0);
  EXPECT_DOUBLE_EQ(gain->ranges[0].max, 73);
  EXPECT_NE(find_param(schema, "gain.pga"), nullptr) << "the single PGA element is missing";
  auto const *antenna = find_param(schema, "antenna");
  ASSERT_NE(antenna, nullptr);
  ASSERT_EQ(antenna->choices.size(), 1u);
  EXPECT_EQ(antenna->choices[0].id, "a_balanced");
  EXPECT_EQ(antenna->choices[0].label, "A_BALANCED");
  auto const *channel = find_param(schema, "channel");
  ASSERT_NE(channel, nullptr);
  EXPECT_DOUBLE_EQ(channel->ranges[0].min, 0);
  EXPECT_DOUBLE_EQ(channel->ranges[0].max, 0) << "the module exposes one channel";
}

TEST_F(Soapy, ASoapyPlutoMakesNoTransmitCall) {
  fake::fake().set_pluto();
  open();
  Values const changes{{Id{"rf.frequency"}, Value{200e6}},
                       {Id{"rf.sample_rate"}, Value{4e6}},
                       {Id{"rf.bandwidth"}, Value{2e6}},
                       {Id{"gain"}, Value{30.0}},
                       {Id{"gain.pga"}, Value{25.0}},
                       {Id{"antenna"}, Value{std::string{"a_balanced"}}},
                       {Id{"channel"}, Value{std::int64_t{0}}},
                       {Id{"trace.fft_size"}, Value{std::int64_t{1024}}},
                       {Id{"trace.window"}, Value{std::string{"hann"}}}};
  (void)written(changes);
  acquire_until(2);
  EXPECT_FALSE(fake::fake().saw_tx()) << "the plugin made a call with SOAPY_SDR_TX";
  EXPECT_TRUE(fake::fake().every_setup_skips_calibration()) << "a stream was set up without skipCal (§2b)";
}

TEST_F(Soapy, ASoapyPlutoConvertsCs16BlocksToFullScaleComplexFloats) {
  fake::fake().set_pluto();
  auto opened = open_soapy(fake::make(), host_, probe_, clock_, "CS16");
  ASSERT_TRUE(opened.has_value()) << opened.error().message;
  device_ = std::move(*opened);
  EXPECT_EQ(fake::fake().last_setup_format, "CS16");
  acquire_until(2);
  auto const frames = probe_.frames();
  ASSERT_GE(frames.size(), 1u);
  auto const *samples = std::get_if<std::vector<std::complex<float>>>(&frames[0].channels[0].data);
  ASSERT_NE(samples, nullptr);
  ASSERT_EQ(samples->size(), 4096u);
  // the fake generated a unit-amplitude tone at the 2048 full scale; the plugin divides by it, so every sample is full scale
  for (std::complex<float> const &sample : *samples) {
    EXPECT_NEAR(std::abs(sample), 1.0F, 0.01F) << "a CS16 block was not converted to full-scale complex floats";
  }
}

} // namespace