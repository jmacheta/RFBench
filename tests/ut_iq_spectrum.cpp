// The spectrum from IQ: the FFT and level math, the segments, the detectors, and the spectrum.v1 the engine derives for the sim's IQ source (a
// tone at 1 GHz, -30 dBm, full scale at its 0 dBm reference level, a noise floor of -100 dBm per kHz, 1 MS/s at open; at sim:iq?backlog=<s> the
// stream holds samples for that many seconds).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <limits>
#include <numbers>
#include <numeric>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/driver.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/iq_spectrum.hpp"

namespace {

using namespace std::chrono_literals;

constexpr RfbenchRange any_frequency{.min = 0.0, .max = 6e9};

/**
 * Makes frames of a complex tone.
 *
 * @param points the frame size
 * @param frames the number of frames
 * @param bins the tone's frequency in bins, negative below the center
 * @param magnitude its magnitude
 *
 * @return the samples
 */
[[nodiscard]] std::vector<std::complex<float>> tone(std::size_t points, std::size_t frames, double bins, double magnitude) {
  std::vector<std::complex<float>> samples(points * frames);
  for(std::size_t index = 0; index < samples.size(); ++index) {
    double const phase = 2.0 * std::numbers::pi * bins * static_cast<double>(index) / static_cast<double>(points);
    samples[index] = std::polar(static_cast<float>(magnitude), static_cast<float>(std::fmod(phase, 2.0 * std::numbers::pi)));
  }
  return samples;
}

/**
 * Makes complex Gaussian noise.
 *
 * @param count the number of samples
 * @param power its power relative to full scale 1
 * @param seed the random seed
 *
 * @return the samples
 */
[[nodiscard]] std::vector<std::complex<float>> noise(std::size_t count, double power, unsigned seed) {
  std::mt19937 random{seed};
  std::normal_distribution<float> normal{0.0F, static_cast<float>(std::sqrt(power / 2))};
  std::vector<std::complex<float>> samples(count);
  std::ranges::generate(samples, [&] { return std::complex<float>{normal(random), normal(random)}; });
  return samples;
}

/**
 * Converts powers to dB.
 *
 * @param powers the powers
 *
 * @return the levels
 */
[[nodiscard]] std::vector<float> db(std::vector<float> const &powers) {
  std::vector<float> levels(powers.size());
  std::ranges::transform(powers, levels.begin(), [](float power) { return static_cast<float>(10.0 * std::log10(std::max(power, 1e-30F))); });
  return levels;
}

/**
 * Runs a detector over bins.
 *
 * @param bins the bin powers, one segment centered at 0 Hz with 1 Hz bins
 * @param points the trace points from the lowest to the highest bin
 * @param detector the detector
 *
 * @return the levels
 */
[[nodiscard]] std::vector<float> detect(std::vector<float> const &bins, std::uint32_t points, RfbenchDetector detector) {
  auto const half = static_cast<double>(bins.size() / 2);
  double const last = static_cast<double>(bins.size()) - 1 - half;
  rfbench::PointDetector detected{-half, last, points};
  detected.add(bins, static_cast<double>(bins.size()), 0.0, {.center_hz = 0.0, .low_hz = -half, .high_hz = last + 1}, 0.0);
  std::vector<float> levels(points);
  detected.finish(detector, levels, {});
  return levels;
}

TEST(SpectrumPower, AFullScaleToneAtABinReadsOneThere) {
  constexpr std::size_t points = 1024;
  for(double const bins : {0.0, 100.0, -37.0, 511.0, -512.0}) {
    SCOPED_TRACE(bins);
    std::vector<float> const levels = db(rfbench::spectrum_power(tone(points, 4, bins, 2.0), points, points, 2.0));
    ASSERT_EQ(levels.size(), points);
    auto const index = static_cast<std::size_t>(static_cast<double>(points / 2) + bins);
    EXPECT_NEAR(levels[index], 0.0, 1e-3);
    EXPECT_EQ(std::ranges::max_element(levels) - levels.begin(), static_cast<std::ptrdiff_t>(index));
    // the Hann window spreads a tone at a bin over three bins: the bins next to it read -6.02 dB, every other bin nothing
    EXPECT_NEAR(levels[(index + 1) % points], -6.02, 0.01);
    EXPECT_LT(levels[(index + 3) % points], -100.0);
  }
}

TEST(SpectrumPower, LevelsScaleWithMagnitudeAndFullScale) {
  constexpr std::size_t points = 256;
  EXPECT_NEAR(db(rfbench::spectrum_power(tone(points, 1, 10.0, 0.01), points, points, 1.0))[points / 2 + 10], -40.0, 1e-3);
  EXPECT_NEAR(db(rfbench::spectrum_power(tone(points, 1, 10.0, 0.01), points, points, 0.1))[points / 2 + 10], -20.0, 1e-3);
}

TEST(SpectrumPower, AToneHalfwayBetweenBinsLosesTheHannScallopingLoss) {
  constexpr std::size_t points = 512;
  EXPECT_NEAR(std::ranges::max(db(rfbench::spectrum_power(tone(points, 1, 20.5, 1.0), points, points, 1.0))), -1.42, 0.01);
}

TEST(SpectrumPower, ZeroPaddingPutsAToneBetweenWindowBinsOnABinAtItsFullLevel) {
  constexpr std::size_t window = 500;
  std::vector<float> const levels = db(rfbench::spectrum_power(tone(window, 3, 20.5, 1.0), window, 4 * window, 1.0));
  ASSERT_EQ(levels.size(), 4 * window);
  EXPECT_EQ(std::ranges::max_element(levels) - levels.begin(), static_cast<std::ptrdiff_t>((2 * window) + 82));
  EXPECT_NEAR(levels[(2 * window) + 82], 0.0, 1e-3);
}

TEST(SpectrumPower, NoiseReadsItsPowerPerBinTimesTheEnbw) {
  constexpr std::size_t window = 200;
  constexpr std::size_t frames = 400;
  for(std::size_t const fft_size : {window, 2 * window}) {
    SCOPED_TRACE(fft_size);
    std::vector<float> const powers = rfbench::spectrum_power(noise(window * frames, 1.0, 1), window, fft_size, 1.0);
    double const mean = std::accumulate(powers.begin(), powers.end(), 0.0) / static_cast<double>(fft_size);
    EXPECT_NEAR(10.0 * std::log10(mean), 10.0 * std::log10(1.5 / window), 0.1);
  }
}

TEST(SpectrumPower, SilenceIsZero) {
  std::vector<float> const powers = rfbench::spectrum_power(std::vector<std::complex<float>>(64), 64, 64, 1.0);
  EXPECT_TRUE(std::ranges::all_of(powers, [](float power) { return power == 0.0F; }));
}

TEST(PlanSegments, ARangeBesideDcGetsOneSegmentTunedBelowIt) {
  auto const segments = rfbench::plan_segments(100e6, 101e6, 8e6, 20e3, any_frequency);
  ASSERT_EQ(segments.size(), 1U);
  EXPECT_EQ(segments[0].center_hz, 100e6 - 20e3);
  EXPECT_EQ(segments[0].low_hz, 100e6);
  EXPECT_EQ(segments[0].high_hz, 101e6);
  auto const low = rfbench::plan_segments(1e6, 2e6, 8e6, 20e3, {.min = 1e6, .max = 6e9});
  ASSERT_EQ(low.size(), 1U);
  EXPECT_EQ(low[0].center_hz, 2e6 + 20e3) << "at the lower end of the tuning range it is tuned above";
}

/**
 * Tells whether some segment shows a frequency with its bins, not dropping them as near its center.
 *
 * @param segments the segments
 * @param frequency_hz the frequency
 * @param dc_hz the distance from a center within which bins are dropped
 *
 * @return true when the frequency is covered
 */
[[nodiscard]] bool is_covered(std::vector<rfbench::Segment> const &segments, double frequency_hz, double dc_hz) {
  return std::ranges::any_of(segments, [&](rfbench::Segment const &segment) {
    return segment.low_hz <= frequency_hz && frequency_hz < segment.high_hz && std::abs(frequency_hz - segment.center_hz) >= dc_hz;
  });
}

TEST(PlanSegments, ARangeThatFitsTheUsableBandGetsTwoSegmentsBesideItsMiddle) {
  auto const segments = rfbench::plan_segments(100e6, 106e6, 8e6, 20e3, any_frequency);
  ASSERT_EQ(segments.size(), 2U);
  EXPECT_EQ(segments[0].center_hz, 103e6 - 20e3);
  EXPECT_EQ(segments[0].low_hz, 100e6);
  EXPECT_EQ(segments[0].high_hz, 103e6 + 40e3);
  EXPECT_EQ(segments[1].center_hz, 103e6 + 20e3);
  EXPECT_EQ(segments[1].low_hz, 103e6 - 40e3);
  EXPECT_EQ(segments[1].high_hz, 106e6);
  EXPECT_TRUE(is_covered(segments, 103e6, 20e3)) << "the middle of the range, where a single segment would put DC, is covered";
}

TEST(PlanSegments, AWideRangeGetsPairedSegmentsAtTheTileEdges) {
  auto const segments = rfbench::plan_segments(70e6, 6e9, 8e6, 20e3, any_frequency);
  ASSERT_EQ(segments.size(), 1476U); // 5930 MHz in tiles of at most half the usable band plus the DC distance, each covered by a pair
  EXPECT_EQ(segments.front().low_hz, 70e6);
  EXPECT_EQ(segments.back().high_hz, 6e9);
  double const pair_hz = (6e9 - 70e6) / 738.0; // two tiles, an even number of them
  for(std::size_t index = 0; index < segments.size(); index += 2) {
    EXPECT_NEAR(segments[index + 1].center_hz - segments[index].center_hz, 40e3, 1e-3) << index;
    EXPECT_NEAR(segments[index].high_hz - segments[index].low_hz, pair_hz / 2 + 40e3, 1e-3) << index;
    if(index + 2 < segments.size()) {
      EXPECT_NEAR(segments[index + 2].low_hz - segments[index].low_hz, pair_hz, 1e-3) << index;
    }
  }
}

TEST(PlanSegments, NoFrequencyOfAStitchedRangeLiesInTheDCExclusionOfEverySegmentShowingIt) {
  auto const segments = rfbench::plan_segments(70e6, 6e9, 8e6, 20e3, any_frequency);
  for(rfbench::Segment const &segment : segments) {
    EXPECT_TRUE(is_covered(segments, segment.center_hz, 20e3)) << segment.center_hz;               // the center of a segment
    EXPECT_TRUE(is_covered(segments, segment.center_hz + 10e3, 20e3)) << segment.center_hz + 10e3; // inside its DC exclusion
    EXPECT_TRUE(is_covered(segments, segment.center_hz - 10e3, 20e3)) << segment.center_hz - 10e3;
  }
  double const step_hz = (6e9 - 70e6) / 2000.0;
  for(std::size_t index = 0; index < 2000; ++index) { // the segments cover [low_hz, high_hz), as the detector takes the bins within
    double const frequency_hz = 70e6 + step_hz * static_cast<double>(index);
    EXPECT_TRUE(is_covered(segments, frequency_hz, 20e3)) << frequency_hz;
  }
}

TEST(PointDetector, EachDetectorTakesItsValueFromTheBinsOfAPoint) {
  // points of 1 Hz from 0 Hz, each getting the 4 bins of 0.25 Hz at 0.125 and 0.375 Hz around it: noise-like at points 0 and 1, rising at
  // point 2, falling and rising at point 3 with its nearest bin at -10 dB
  std::vector<float> bins(128, 1e-6F);
  std::ranges::copy(std::vector<float>{0.01F, 1.0F, 0.01F, 0.01F, 0.01F, 1.0F, 0.01F, 0.01F, 0.001F, 0.01F, 0.1F, 1.0F, 1.0F, 0.1F, 0.01F, 1.0F},
                    bins.begin());
  rfbench::PointDetector detected{0.0, 7.0, 8};
  detected.add(bins, 32.0, 16.0 - 0.375, {.center_hz = 15.625, .low_hz = -1.0, .high_hz = 40.0}, 0.0);
  auto const levels_of = [&](RfbenchDetector detector) {
    std::vector<float> levels(8);
    detected.finish(detector, levels, {});
    return levels;
  };
  std::vector<float> const peak = levels_of(RFBENCH_DETECTOR_PEAK);
  std::vector<float> const negative = levels_of(RFBENCH_DETECTOR_NEGATIVE_PEAK);
  std::vector<float> const rms = levels_of(RFBENCH_DETECTOR_RMS);
  std::vector<float> const sample = levels_of(RFBENCH_DETECTOR_SAMPLE);
  std::vector<float> const normal = levels_of(RFBENCH_DETECTOR_NORMAL);
  EXPECT_NEAR(peak[0], 0.0, 1e-4);
  EXPECT_NEAR(negative[0], -20.0, 1e-4);
  EXPECT_NEAR(rms[0], 10.0 * std::log10(1.03 / 4), 1e-4);
  EXPECT_EQ(levels_of(RFBENCH_DETECTOR_AVERAGE), rms) << "the average detector averages the power";
  EXPECT_NEAR(sample[3], -10.0, 1e-4);
  EXPECT_NEAR(normal[0], 0.0, 1e-4) << "noise at an even point shows its peak";
  EXPECT_NEAR(normal[1], -20.0, 1e-4) << "noise at an odd point shows its negative peak";
  EXPECT_NEAR(normal[2], 0.0, 1e-4) << "a rising signal shows its peak";
  EXPECT_NEAR(normal[3], 0.0, 1e-4) << "a signal that falls and rises again shows its peak";
  EXPECT_NEAR(peak[7], -60.0, 1e-4);
  std::vector<float> levels(8);
  std::vector<float> negatives(8);
  detected.finish(RFBENCH_DETECTOR_AUTO_PEAK, levels, negatives);
  EXPECT_EQ(levels, peak);
  EXPECT_EQ(negatives, negative);
}

TEST(PointDetector, APointWithoutBinsIsInterpolatedFromItsNeighbors) {
  // 8 bins of 1 Hz over 15 points of 0.5 Hz: every other point has no bin
  std::vector<float> const bins{1e-2F, 1e-3F, 1e-4F, 1e-5F, 1e-6F, 1e-7F, 1e-8F, 1e-9F};
  std::vector<float> const levels = detect(bins, 15, RFBENCH_DETECTOR_PEAK);
  for(std::size_t index = 0; index < levels.size(); ++index) {
    EXPECT_NEAR(levels[index], -20.0 - (5.0 * static_cast<double>(index)), 1e-4) << index;
  }
}

TEST(PointDetector, DropsTheBinsNearDcAndOutsideTheSegment) {
  std::vector<float> bins(64, 1e-6F);
  bins[32] = 1.0F; // DC
  bins[2] = 1.0F;  // below the segment
  rfbench::PointDetector detected{-32.0, 31.0, 64};
  detected.add(bins, 64.0, 0.0, {.center_hz = 0.0, .low_hz = -20.0, .high_hz = 32.0}, 2.0);
  std::vector<float> levels(64);
  detected.finish(RFBENCH_DETECTOR_PEAK, levels, {});
  EXPECT_NEAR(*std::ranges::max_element(levels), -60.0, 1e-3);
}

TEST(Stitching, AToneInOneSegmentLandsAtItsPointAndLevelWithoutSeamsInTheNoise) {
  // a sweep of 100 to 140 MHz at 10 MS/s: 1001 points of 40 kHz, a window of 360 samples (an RBW of 40 kHz), noise 70 dB below full scale
  // per sample and a tone of -20 dBFS at 122 MHz, sampled as a device with a flat band would
  constexpr double rate_hz = 10e6;
  constexpr std::size_t window = 360;
  constexpr std::size_t frames = 64;
  constexpr double tone_hz = 122e6;
  double const dc_hz = 2 * rate_hz / window;
  auto const segments = rfbench::plan_segments(100e6, 140e6, 8e6, dc_hz, any_frequency);
  ASSERT_EQ(segments.size(), 10U); // ten paired segments of four tiles, whose DC exclusions the neighbors cover
  rfbench::PointDetector detected{100e6, 140e6, 1001};
  unsigned seed = 1;
  for(rfbench::Segment const &segment : segments) {
    std::vector<std::complex<float>> samples = noise(window * frames, 1e-7, ++seed);
    if(std::abs(tone_hz - segment.center_hz) < rate_hz / 2) {
      std::vector<std::complex<float>> const added = tone(window, frames, (tone_hz - segment.center_hz) / rate_hz * window, 0.1);
      std::ranges::transform(samples, added, samples.begin(), std::plus{});
    }
    detected.add(rfbench::spectrum_power(samples, window, window, 1.0), rate_hz, segment.center_hz, segment, dc_hz);
  }
  std::vector<float> levels(1001);
  detected.finish(RFBENCH_DETECTOR_PEAK, levels, {});
  EXPECT_EQ(std::ranges::max_element(levels) - levels.begin(), 550); // (122 - 100) MHz / 40 kHz
  EXPECT_NEAR(levels[550], -20.0, 1.5);                              // up to the scalloping loss below
  detected.finish(RFBENCH_DETECTOR_RMS, levels, {});
  // the noise per bin: 1e-7 times the ENBW of 1.5 bins of the window, averaged over 64 frames; the points next to a seam or a DC hole read
  // the same on average, and no point lies far off
  double const expected = 10.0 * std::log10(1e-7 * 1.5 / window);
  auto const mean_near = [&](double frequency_hz) {
    auto const center = static_cast<std::ptrdiff_t>(std::lround((frequency_hz - 100e6) / 40e3));
    double power = 0.0;
    for(std::ptrdiff_t index = center - 3; index < center + 3; ++index) {
      power += std::pow(10.0, levels[static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(index, 0, 1000))] / 10.0) / 6;
    }
    return 10.0 * std::log10(power);
  };
  for(rfbench::Segment const &segment : segments) {
    EXPECT_NEAR(mean_near(segment.center_hz), expected, 0.6) << segment.center_hz;
    EXPECT_NEAR(mean_near(segment.high_hz), expected, 0.6) << segment.high_hz;
  }
  for(std::size_t index = 0; index < levels.size(); ++index) {
    if(index < 540 || index > 560) {
      EXPECT_NEAR(levels[index], expected, 2.5) << index;
    }
  }
}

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
  ASSERT_EQ(trace->levels.size(), 1001U);
  EXPECT_EQ(trace->start_hz, 999.65e6);
  EXPECT_EQ(trace->stop_hz, 1000.15e6);
  EXPECT_EQ(trace->unit, RFBENCH_UNIT_DBFS);
  EXPECT_EQ(trace->calibration, RFBENCH_CALIBRATION_RELATIVE);
  EXPECT_EQ(trace->settings_generation, applied->settings_generation);
  EXPECT_EQ(trace->flags, 0U);
  EXPECT_GT(trace->end_ns, trace->start_ns);
  EXPECT_TRUE(trace->negative_levels.empty());
  EXPECT_EQ(std::ranges::max_element(trace->levels) - trace->levels.begin(), 700);
  EXPECT_NEAR(trace->levels[700], -30.0, 0.5);
  // -100 dBm per kHz times the ENBW of 1.5 window bins, 1.5 RBW / 1.44, full scale at 0 dBm
  ASSERT_TRUE(configure(999.9e6, 500e3, 1001, RFBENCH_DETECTOR_RMS).has_value());
  auto const averaged = spectrum->acquire(5s);
  ASSERT_TRUE(averaged.has_value()) << averaged.error().message;
  std::vector<float> sorted = averaged->levels;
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
  ASSERT_EQ(trace->levels.size(), 1001U);
  EXPECT_EQ(trace->start_hz, 993e6);
  EXPECT_EQ(trace->stop_hz, 1013e6);
  EXPECT_EQ(trace->flags, 0U);
  EXPECT_GT(trace->end_ns - trace->start_ns, 10'000'000) << "the samples of the trace span more than a tenth of a second at the raised rate";
  EXPECT_EQ(std::ranges::max_element(trace->levels) - trace->levels.begin(), 350);
  EXPECT_NEAR(trace->levels[350], -30.0, 1.6); // up to the scalloping loss below
  std::vector<float> sorted = trace->levels;
  std::ranges::nth_element(sorted, sorted.begin() + 500);
  EXPECT_LT(sorted[500], -75.0);
  auto const again = spectrum->acquire(10s);
  ASSERT_TRUE(again.has_value()) << again.error().message;
  EXPECT_EQ(std::ranges::max_element(again->levels) - again->levels.begin(), 350);
}

TEST_F(IqSpectrumTest, AToneExactlyAtTheSpanCenterIsSeen) {
  // 3 MHz at the sim's open 2 MS/s: DC would lie under the tone, so the engine raises the rate until the span lies beside DC
  ASSERT_TRUE(configure(1e9, 3e6, 1001).has_value());
  EXPECT_GT(iq_rate_hz(), 3e6) << "the span fits beside DC in one segment only above 2.5 times its width";
  auto const trace = spectrum->acquire(5s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  ASSERT_EQ(trace->levels.size(), 1001U);
  auto const peak = static_cast<std::ptrdiff_t>(std::ranges::max_element(trace->levels) - trace->levels.begin());
  EXPECT_EQ(peak, 500) << "the tone at 1 GHz is the center of the span";
  EXPECT_NEAR(trace->levels[500], -30.0, 0.5);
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
    auto const peak = static_cast<std::ptrdiff_t>(std::ranges::max_element(trace->levels) - trace->levels.begin());
    double const expected = (static_cast<double>(tile) + 0.5) * 1000.0 / 47.0; // the tone's point, the tile middle in trace coordinates
    EXPECT_NEAR(static_cast<double>(peak), expected, 1.5) << "the tone at the middle of a tile, where a single segment used to drop its bins";
    EXPECT_NEAR(trace->levels[static_cast<std::size_t>(peak)], -30.0, 1.6);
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
  EXPECT_EQ(trace->levels.size(), 1000U);
  EXPECT_NEAR(trace->applied.rbw_hz, 1.44 * rate_hz / static_cast<double>(std::lround(1.44 * rate_hz / 1.1e3)), 1e-9);
}

TEST_F(IqSpectrumTest, AutoPeakDeliversTheNegativePeaksToo) {
  ASSERT_TRUE(configure(1e9, 0.5e6, 101, RFBENCH_DETECTOR_AUTO_PEAK).has_value());
  RfbenchSpectrumSettings rbw = rfbench::make_spectrum_settings();
  rbw.fields = RFBENCH_SPECTRUM_RBW;
  rbw.rbw_hz = 500.0; // about 14 bins per point
  ASSERT_TRUE(spectrum->configure(rbw).has_value());
  auto const trace = spectrum->acquire(5s);
  ASSERT_TRUE(trace.has_value()) << trace.error().message;
  ASSERT_EQ(trace->negative_levels.size(), 101U);
  for(std::size_t index = 0; index < 101; ++index) {
    EXPECT_LT(trace->negative_levels[index], trace->levels[index]) << index;
  }
}

TEST_F(IqSpectrumTest, ADeviceSettingStartsANewGenerationThatTheNextReadBackFollows) {
  auto const before = configure(999.9e6, 500e3, 1001, RFBENCH_DETECTOR_RMS);
  ASSERT_TRUE(before.has_value());
  auto const quiet = spectrum->acquire(5s);
  ASSERT_TRUE(quiet.has_value());
  auto const device = instrument->device_settings();
  ASSERT_TRUE(device.has_value());
  ASSERT_TRUE(device->set("sim.noise_figure_db", rfbench::driver::number_value(20.0)).has_value());
  auto const after = spectrum->settings();
  ASSERT_TRUE(after.has_value());
  EXPECT_NE(after->settings_generation, before->settings_generation);
  auto const noisy = spectrum->acquire(5s);
  ASSERT_TRUE(noisy.has_value()) << noisy.error().message;
  EXPECT_EQ(noisy->settings_generation, after->settings_generation);
  auto const median = [](std::vector<float> levels) {
    std::ranges::nth_element(levels, levels.begin() + 500);
    return levels[500];
  };
  EXPECT_NEAR(median(noisy->levels) - median(quiet->levels), 20.0F, 1.5F);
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
  EXPECT_EQ(trace->levels.size(), 1024U);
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
  EXPECT_GE(trace->start_ns, call_ns) << "the trace drained the backlog and begins with a sample taken after the call";
  EXPECT_GT(trace->end_ns, trace->start_ns);
  EXPECT_LE(trace->end_ns - trace->start_ns, 150'000'000) << "the trace is no longer than a stretch of live samples";
  EXPECT_EQ(std::ranges::max_element(trace->levels) - trace->levels.begin(), 500);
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
