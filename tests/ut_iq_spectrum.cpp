// The spectrum.v1 the engine derives for the sim's IQ source (a tone at 1 GHz, -30 dBm, full scale at its 0 dBm reference level, a noise
// floor of -100 dBm per kHz, 1 MS/s at open; at sim:iq?backlog=<s> the stream holds samples for that many seconds).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/driver.hpp"
#include "rfbench/instrument.hpp"

namespace {

using namespace std::chrono_literals;

class IqSpectrumTest : public testing::Test {
protected:
  void SetUp() override {
    auto opened = rfbench::Instrument::open(instrument_address());
    ASSERT_TRUE(opened.has_value());
    instrument.emplace(std::move(opened).value());
    ASSERT_TRUE(instrument->spectrum().has_value());
    spectrum.emplace(*instrument->spectrum());
  }

  /** The address of the simulated IQ source to open. */
  [[nodiscard]] virtual std::string_view instrument_address() const { return "sim:iq"; }

  /**
   * Tells the sample rate of the instrument's IQ source.
   *
   * @return the rate in Hz
   */
  [[nodiscard]] double iq_rate_hz() const {
    auto const settings = instrument->iq();
    EXPECT_TRUE(settings.has_value());
    auto const read = settings->settings();
    EXPECT_TRUE(read.has_value());
    return read.has_value() ? read->sample_rate_hz : 0.0;
  }

  /**
   * Configures the frequency range and the points, with the automatic RBW.
   *
   * @param center_hz the center
   * @param span_hz the span
   * @param points the points
   * @param detector the detector
   *
   * @return the applied settings, or the error
   */
  [[nodiscard]] std::expected<RfbenchSpectrumSettings, rfbench::Error> configure(double center_hz, double span_hz, std::uint32_t points,
                                                                                 RfbenchDetector detector = RFBENCH_DETECTOR_PEAK) const {
    RfbenchSpectrumSettings request = rfbench::make_spectrum_settings();
    request.fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_DETECTOR;
    request.center_hz = center_hz;
    request.span_hz = span_hz;
    request.points = points;
    request.rbw_auto = true;
    request.detector = detector;
    return spectrum->configure(request);
  }

  std::optional<rfbench::Instrument> instrument;
  std::optional<rfbench::Spectrum> spectrum;
};

TEST_F(IqSpectrumTest, TheInstrumentListsTheDerivedSpectrum) {
  auto const identity = instrument->identity();
  ASSERT_TRUE(identity.has_value());
  EXPECT_EQ(identity->capabilities, (std::vector<std::string>{"iq.v1", "device_settings.v1", "spectrum.v1"}));
  EXPECT_EQ(identity->active_capabilities, (std::vector<std::string>{"iq.v1", "device_settings.v1", "spectrum.v1"}));
  auto const limits = spectrum->limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_EQ(limits->limits.fields, RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_DETECTOR);
  EXPECT_EQ(limits->limits.unit, RFBENCH_UNIT_DBFS);
  EXPECT_EQ(limits->limits.span_hz.max, 6e9);
  EXPECT_EQ(limits->limits.points.min, 64.0);
  EXPECT_EQ(limits->limits.points.max, 65536.0);
  EXPECT_TRUE(limits->points_values.empty());
  EXPECT_NEAR(limits->limits.rbw_hz.max, 1.44e6 / 16, 1e-9);
  EXPECT_NEAR(limits->limits.rbw_enbw_ratio, 1.5 / 1.44, 1e-12);
  EXPECT_EQ(limits->limits.detectors & (1U << RFBENCH_DETECTOR_QUASI_PEAK), 0U);
  EXPECT_NE(limits->limits.detectors & (1U << RFBENCH_DETECTOR_AUTO_PEAK), 0U);
  auto const applied = spectrum->settings();
  ASSERT_TRUE(applied.has_value());
  EXPECT_EQ(applied->span_hz, 0.8e6) << "it starts with the usable band around the IQ center";
  EXPECT_EQ(applied->center_hz, 999.9e6);
}

TEST_F(IqSpectrumTest, ATraceShowsTheToneAtItsFrequencyAndLevel) {
  // 1001 points of 500 Hz from 999.65 MHz, one segment tuned below the span at the rate the engine raised: the tone at 1 GHz is point 700
  auto const applied = configure(999.9e6, 500e3, 1001);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  EXPECT_EQ(applied->span_hz, 500e3);
  EXPECT_EQ(applied->points, 1001U);
  double const rate_hz = iq_rate_hz();
  EXPECT_GT(rate_hz, 1e6) << "a rate whose half usable band holds the span beside DC";
  EXPECT_NEAR(applied->rbw_hz, 1.44 * rate_hz / static_cast<double>(std::lround(1.44 * rate_hz / 500.0)), 1e-9);
  EXPECT_TRUE(applied->rbw_auto);
  auto const trace = spectrum->acquire(5s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  ASSERT_EQ(trace->levels().size(), 1001U);
  EXPECT_EQ(trace->spectrum()->start_hz, 999.65e6);
  EXPECT_EQ(trace->spectrum()->stop_hz, 1000.15e6);
  EXPECT_EQ(trace->header.unit, RFBENCH_UNIT_DBFS);
  EXPECT_EQ(trace->header.calibration, RFBENCH_CALIBRATION_RELATIVE);
  EXPECT_EQ(trace->header.settings_generation, applied->settings_generation);
  EXPECT_EQ(trace->header.flags, 0U);
  EXPECT_GT(trace->spectrum()->end.ns, trace->header.time.ns);
  EXPECT_TRUE(trace->negative_levels().empty());
  EXPECT_EQ(std::ranges::max_element(trace->levels()) - trace->levels().begin(), 700);
  EXPECT_NEAR(trace->levels()[700], -30.0, 0.5);
  // -100 dBm per kHz times the ENBW of 1.5 window bins, 1.5 RBW / 1.44, full scale at 0 dBm
  ASSERT_TRUE(configure(999.9e6, 500e3, 1001, RFBENCH_DETECTOR_RMS).has_value());
  auto const averaged = spectrum->acquire(5s);
  ASSERT_TRUE(averaged.has_value()) << averaged.error().message;
  std::vector<float> sorted(averaged->levels().begin(), averaged->levels().end());
  std::ranges::nth_element(sorted, sorted.begin() + 500);
  EXPECT_NEAR(sorted[500], -100.0 + (10.0 * std::log10(1.5 / 2.88)), 1.0);
}

TEST_F(IqSpectrumTest, AWideSpanRaisesTheRateAndStaysOneSegmentBesideDc) {
  // 20 MHz does not fit beside DC at 1 MS/s, but it fits at a rate below the sim's 100 MS/s maximum: one segment, no seam at the tone
  auto const applied = configure(1.003e9, 20e6, 1001);
  ASSERT_TRUE(applied.has_value()) << applied.error().message;
  double const rate_hz = iq_rate_hz();
  EXPECT_GE(rate_hz, 2.5 * 20e6) << "the least rate whose half usable band holds the 20 MHz span beside DC";
  EXPECT_NEAR(applied->rbw_hz, 1.44 * rate_hz / static_cast<double>(std::lround(1.44 * rate_hz / 20e3)), 1e-6)
      << "the window of the 20 kHz point spacing";
  auto const trace = spectrum->acquire(10s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  ASSERT_EQ(trace->levels().size(), 1001U);
  EXPECT_EQ(trace->spectrum()->start_hz, 993e6);
  EXPECT_EQ(trace->spectrum()->stop_hz, 1013e6);
  EXPECT_EQ(trace->header.flags, 0U);
  EXPECT_GT(trace->spectrum()->end.ns - trace->header.time.ns, 10'000'000)
      << "the samples of the trace span more than a tenth of a second at the raised rate";
  EXPECT_EQ(std::ranges::max_element(trace->levels()) - trace->levels().begin(), 350);
  EXPECT_NEAR(trace->levels()[350], -30.0, 1.6); // up to the scalloping loss below
  std::vector<float> sorted(trace->levels().begin(), trace->levels().end());
  std::ranges::nth_element(sorted, sorted.begin() + 500);
  EXPECT_LT(sorted[500], -75.0);
  auto const again = spectrum->acquire(10s);
  ASSERT_TRUE(again.has_value()) << again.error().message;
  EXPECT_EQ(std::ranges::max_element(again->levels()) - again->levels().begin(), 350);
}

TEST_F(IqSpectrumTest, AToneExactlyAtTheSpanCenterIsSeen) {
  // 3 MHz at the sim's open 2 MS/s: DC would lie under the tone, so the engine raises the rate until the span lies beside DC
  ASSERT_TRUE(configure(1e9, 3e6, 1001).has_value());
  EXPECT_GT(iq_rate_hz(), 3e6) << "the span fits beside DC in one segment only above 2.5 times its width";
  auto const trace = spectrum->acquire(5s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  ASSERT_EQ(trace->levels().size(), 1001U);
  auto const peak = static_cast<std::ptrdiff_t>(std::ranges::max_element(trace->levels()) - trace->levels().begin());
  EXPECT_EQ(peak, 500) << "the tone at 1 GHz is the center of the span";
  EXPECT_NEAR(trace->levels()[500], -30.0, 0.5);
}

TEST_F(IqSpectrumTest, AToneAtEveryFormerSegmentCenterOfAStitchedSpanIsSeen) {
  // 40 MHz exceeds what any rate of the sim can take beside DC, so the span stays stitched; the tone moves to a tile's middle
  // where a single centered segment used to drop its bins, and must be seen at the right point and level in every such place
  double const s_hz = 40e6 / 47.0; // 47 tiles of the 2 MS/s usable half plus the DC distance, covered by 48 paired segments
  for(std::size_t const tile : {0U, 11U, 23U, 34U, 46U}) {
    SCOPED_TRACE(tile);
    double const center_hz = 1e9 + 20e6 - (static_cast<double>(tile) + 0.5) * s_hz;
    ASSERT_TRUE(configure(center_hz, 40e6, 1001).has_value());
    auto const trace = spectrum->acquire(10s);
    ASSERT_TRUE(trace.has_value()) << trace.error().message;
    auto const peak = static_cast<std::ptrdiff_t>(std::ranges::max_element(trace->levels()) - trace->levels().begin());
    double const expected = (static_cast<double>(tile) + 0.5) * 1000.0 / 47.0; // the tone's point, the tile middle in trace coordinates
    EXPECT_NEAR(static_cast<double>(peak), expected, 1.5) << "the tone at the middle of a tile, where a single segment used to drop its bins";
    EXPECT_NEAR(trace->levels()[static_cast<std::size_t>(peak)], -30.0, 1.6);
  }
  EXPECT_LT(iq_rate_hz(), 3e6) << "no rate of the sim fits this span beside DC, so it really is stitched";
}

TEST_F(IqSpectrumTest, PointsAndRbwAreTakenAsRequestedAndStartANewGeneration) {
  auto const first = configure(1e9, 0.5e6, 1000);
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(first->points, 1000U);
  double const first_rate_hz = iq_rate_hz();
  EXPECT_NEAR(first->rbw_hz, 1.44 * first_rate_hz / static_cast<double>(std::lround(1.44 * first_rate_hz / (0.5e6 / 999))), 1e-9)
      << "the window of the 500.5 Hz point spacing at the raised rate";
  RfbenchSpectrumSettings rbw = rfbench::make_spectrum_settings();
  rbw.fields = RFBENCH_SPECTRUM_RBW;
  rbw.rbw_hz = 1.1e3;
  auto const second = spectrum->configure(rbw);
  ASSERT_TRUE(second.has_value());
  EXPECT_FALSE(second->rbw_auto);
  double const rate_hz = iq_rate_hz();
  EXPECT_NEAR(second->rbw_hz, 1.44 * rate_hz / static_cast<double>(std::lround(1.44 * rate_hz / 1.1e3)), 1e-9)
      << "the window of the nearest whole length";
  EXPECT_NE(second->settings_generation, first->settings_generation);
  auto const same = spectrum->configure(rbw);
  ASSERT_TRUE(same.has_value());
  EXPECT_EQ(same->settings_generation, second->settings_generation);
  auto const trace = spectrum->acquire(5s);
  ASSERT_TRUE(trace.has_value());
  EXPECT_EQ(trace->levels().size(), 1000U);
  EXPECT_NEAR(trace->spectrum()->applied.rbw_hz, 1.44 * rate_hz / static_cast<double>(std::lround(1.44 * rate_hz / 1.1e3)), 1e-9);
}

TEST_F(IqSpectrumTest, AutoPeakDeliversTheNegativePeaksToo) {
  ASSERT_TRUE(configure(1e9, 0.5e6, 101, RFBENCH_DETECTOR_AUTO_PEAK).has_value());
  RfbenchSpectrumSettings rbw = rfbench::make_spectrum_settings();
  rbw.fields = RFBENCH_SPECTRUM_RBW;
  rbw.rbw_hz = 500.0; // about 14 bins per point
  ASSERT_TRUE(spectrum->configure(rbw).has_value());
  auto const trace = spectrum->acquire(5s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  ASSERT_EQ(trace->negative_levels().size(), 101U);
  for(std::size_t index = 0; index < 101; ++index) {
    EXPECT_LT(trace->negative_levels()[index], trace->levels()[index]) << index;
  }
}

TEST_F(IqSpectrumTest, ADeviceSettingStartsANewGenerationThatTheNextReadBackFollows) {
  auto const before = configure(999.9e6, 500e3, 1001, RFBENCH_DETECTOR_RMS);
  ASSERT_TRUE(before.has_value());
  auto const quiet = spectrum->acquire(5s);
  ASSERT_TRUE(quiet.has_value());
  auto const device = instrument->device_settings();
  ASSERT_TRUE(device.has_value());
  ASSERT_TRUE(device->set("sim.noise_figure_db", rfbench::Value{.type = RFBENCH_VALUE_NUMBER, .number = 20.0}).has_value());
  auto const after = spectrum->settings();
  ASSERT_TRUE(after.has_value());
  EXPECT_NE(after->settings_generation, before->settings_generation);
  auto const noisy = spectrum->acquire(5s);
  ASSERT_TRUE(noisy.has_value()) << noisy.error().message;
  EXPECT_EQ(noisy->header.settings_generation, after->settings_generation);
  auto const median = [](std::span<float const> values) {
    std::vector<float> levels(values.begin(), values.end());
    std::ranges::nth_element(levels, levels.begin() + 500);
    return levels[500];
  };
  EXPECT_NEAR(median(noisy->levels()) - median(quiet->levels()), 20.0F, 1.5F);
  auto const same = spectrum->settings();
  ASSERT_TRUE(same.has_value());
  EXPECT_EQ(same->settings_generation, after->settings_generation) << "a read-back without a change keeps the generation";
}

TEST_F(IqSpectrumTest, RefusesWhatItCannotSet) {
  auto const before = spectrum->settings();
  ASSERT_TRUE(before.has_value());
  for(std::uint32_t const points : {32U, 65537U}) {
    auto const refused = configure(1e9, 1e6, points);
    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(refused.error().field, RFBENCH_SPECTRUM_POINTS);
  }
  auto const zero_span = configure(1e9, 0.0, 1024);
  ASSERT_FALSE(zero_span.has_value());
  EXPECT_EQ(zero_span.error().field, RFBENCH_SPECTRUM_FREQUENCY);
  auto const outside = configure(5.9e9, 1e9, 1024);
  ASSERT_FALSE(outside.has_value()) << "segments above the tuning range";
  EXPECT_EQ(outside.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(outside.error().field, RFBENCH_SPECTRUM_FREQUENCY);
  RfbenchSpectrumSettings request = rfbench::make_spectrum_settings();
  request.fields = RFBENCH_SPECTRUM_RBW;
  request.rbw_hz = 1.0;
  auto const narrow = spectrum->configure(request);
  ASSERT_FALSE(narrow.has_value());
  EXPECT_EQ(narrow.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
  EXPECT_EQ(narrow.error().field, RFBENCH_SPECTRUM_RBW);
  request.fields = RFBENCH_SPECTRUM_DETECTOR;
  request.detector = RFBENCH_DETECTOR_QUASI_PEAK;
  auto const quasi_peak = spectrum->configure(request);
  ASSERT_FALSE(quasi_peak.has_value());
  EXPECT_EQ(quasi_peak.error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(quasi_peak.error().field, RFBENCH_SPECTRUM_DETECTOR);
  request.fields = RFBENCH_SPECTRUM_VBW;
  request.vbw_hz = 1e3;
  auto const unsupported = spectrum->configure(request);
  ASSERT_FALSE(unsupported.has_value());
  EXPECT_EQ(unsupported.error().status, RFBENCH_ERROR_UNSUPPORTED);
  EXPECT_EQ(unsupported.error().field, RFBENCH_SPECTRUM_VBW);
  auto const after = spectrum->settings();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->settings_generation, before->settings_generation);
}

TEST_F(IqSpectrumTest, AnIncompleteTraceTimesOutAndTheNextCallContinuesIt) {
  // at 10 kS/s a trace of 1024 points over 8 kHz needs a fifth of a second
  auto const iq = instrument->iq();
  ASSERT_TRUE(iq.has_value());
  RfbenchIqSettings rate = rfbench::make_iq_settings();
  rate.fields = RFBENCH_IQ_SAMPLE_RATE;
  rate.sample_rate_hz = 10e3;
  ASSERT_TRUE(iq->configure(rate).has_value());
  ASSERT_TRUE(configure(1e9, 8e3, 1024).has_value());
  auto const early = spectrum->acquire(20ms);
  ASSERT_FALSE(early.has_value());
  EXPECT_EQ(early.error().status, RFBENCH_ERROR_TIMEOUT);
  auto const trace = spectrum->acquire(5s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  EXPECT_EQ(trace->levels().size(), 1024U);
}

TEST_F(IqSpectrumTest, DeliversAboutThirtyTracesASecond) {
  ASSERT_TRUE(configure(1e9, 0.5e6, 1024).has_value());
  ASSERT_TRUE(spectrum->acquire(5s).has_value());
  auto const start = std::chrono::steady_clock::now();
  int traces = 0;
  while(std::chrono::steady_clock::now() - start < 1s) {
    ASSERT_TRUE(spectrum->acquire(5s).has_value());
    ++traces;
  }
  EXPECT_GE(traces, 15);
  EXPECT_LE(traces, 32);
}

// The same over an IQ source whose stream buffers samples, so a paused reader would otherwise see old ones.
class BufferedIqSpectrumTest : public IqSpectrumTest {
protected:
  [[nodiscard]] std::string_view instrument_address() const override { return "sim:iq?backlog=0.2"; }
};

TEST_F(BufferedIqSpectrumTest, ATraceAfterAPauseUsesOnlySamplesTakenAfterTheCall) {
  ASSERT_TRUE(configure(1e9, 0.5e6, 1001).has_value());
  auto const first = spectrum->acquire(10s);
  ASSERT_TRUE(first.has_value()) << first.error().message;
  std::this_thread::sleep_for(150ms); // the stream buffers samples nobody reads, as a USB device does
  auto const call = std::chrono::system_clock::now();
  auto const trace = spectrum->acquire(10s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  auto const call_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(call.time_since_epoch()).count();
  EXPECT_GE(trace->header.time.ns, call_ns) << "the trace drained the backlog and begins with a sample taken after the call";
  EXPECT_GT(trace->spectrum()->end.ns, trace->header.time.ns);
  EXPECT_LE(trace->spectrum()->end.ns - trace->header.time.ns, 150'000'000) << "the trace is no longer than a stretch of live samples";
  EXPECT_EQ(std::ranges::max_element(trace->levels()) - trace->levels().begin(), 500);
}

TEST_F(BufferedIqSpectrumTest, BackToBackTracesDontDrainAndKeepTheirPace) {
  ASSERT_TRUE(configure(1e9, 0.5e6, 1024).has_value());
  ASSERT_TRUE(spectrum->acquire(10s).has_value());
  auto const start = std::chrono::steady_clock::now();
  int traces = 0;
  while(std::chrono::steady_clock::now() - start < 1s) {
    ASSERT_TRUE(spectrum->acquire(5s).has_value());
    ++traces;
  }
  EXPECT_GE(traces, 15) << "a stream read without a pause delivers traces as fast as the samples arrive";
  EXPECT_LE(traces, 32);
}

} // namespace
