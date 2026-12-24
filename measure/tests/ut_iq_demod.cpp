// The demodulation of IQ: exact AM, FM and PM of a tone with a carrier offset, noise and a gap.

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <memory>
#include <numbers>
#include <random>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/iq_view.hpp"

#include "iq_source.hpp"

namespace {

using namespace rfbench;
using namespace rfbench::iq_test;
using measure::Demod;
using measure::IqView;
using measure::IqViewSpec;

constexpr double two_pi = 2 * std::numbers::pi;

struct Signal {
  double am = 0;       // depth, 1 is 100 %
  double fm = 0;       // peak deviation in Hz
  double pm = 0;       // peak deviation in rad
  double tone = 1e3;   // Hz of the modulating sine
  double offset = 0;   // Hz of the carrier from the center
  double drift = 0;    // Hz/s
  double noise = 0;    // standard deviation of I and Q
  double harmonic = 0; // of the modulation, at twice the tone, relative to it
  double amplitude = 0.5;
};

Samples make(Signal const &signal, std::size_t count) {
  Samples samples(count);
  std::mt19937 random{7}; // NOLINT(cert-msc32-c,cert-msc51-cpp): the same noise every run
  std::normal_distribution<double> gauss{0, 1};
  for(std::size_t n = 0; n < count; ++n) {
    double const time = static_cast<double>(n) / rate;
    double const angle = two_pi * signal.tone * time;
    double const message = std::cos(angle) + (signal.harmonic * std::cos(2 * angle));
    double const integral = (std::sin(angle) + (signal.harmonic * std::sin(2 * angle) / 2)) / signal.tone; // rad per Hz of deviation
    double const phase =
        (two_pi * ((signal.offset * time) + (signal.drift * time * time / 2))) + (signal.fm * integral) + (signal.pm * message) + 0.3;
    auto const clean = std::polar(signal.amplitude * (1 + (signal.am * message)), phase);
    samples[n] = std::complex<float>(clean + std::complex<double>{gauss(random), gauss(random)} * signal.noise);
  }
  return samples;
}

// The frames of the first demodulated capture.
struct Result {
  std::shared_ptr<device::Frame const> time;
  std::shared_ptr<device::Frame const> audio;

  [[nodiscard]] double number(std::string const &id) const {
    for(auto const &[key, value] : time->info) {
      if(key == "demod." + id) {
        return device::as_number(value).value_or(NAN);
      }
    }
    return NAN;
  }
  [[nodiscard]] bool has(std::string const &id) const { return !std::isnan(number(id)); }
  [[nodiscard]] std::string warning() const {
    for(auto const &[key, value] : time->info) {
      if(key == "demod.warning") {
        return std::get<std::string>(value);
      }
    }
    return "";
  }
  [[nodiscard]] std::vector<float> const &data() const { return std::get<std::vector<float>>(time->channels.at(0).data); }
};

Result demodulate(IqViewSpec const &spec, Signal const &signal, std::size_t count = 40000) {
  IqView view{spec};
  Source source;
  auto const frames = view.add(source.block(make(signal, count)), iq_schema());
  if(frames.size() < 4) {
    ADD_FAILURE() << "no demodulated capture";
    return {.time = std::make_shared<device::Frame const>(), .audio = std::make_shared<device::Frame const>()};
  }
  return {.time = frames[2], .audio = frames[3]};
}

IqViewSpec spec_of(Demod demod, double span = 10e-3) { return {.span = span, .demod = demod}; }

TEST(IqDemod, AmOf30PercentWithACarrierOffsetAndNoise) {
  auto const result = demodulate(spec_of(Demod::am), {.am = 0.3, .offset = 12'345, .noise = 0.001});
  EXPECT_EQ(result.time->stream, "rx.demod");
  EXPECT_EQ(result.time->channels[0].unit, "%");
  EXPECT_NEAR(result.number("peak_pos"), 30, 1);
  EXPECT_NEAR(result.number("peak_neg"), 30, 1);
  EXPECT_NEAR(result.number("half_peak"), 30, 1);
  EXPECT_NEAR(result.number("rms"), 30 / std::numbers::sqrt2, 0.1);
  EXPECT_NEAR(result.number("rate"), 1000, 0.1);
  EXPECT_NEAR(result.number("carrier_error"), 12'345, 2);
  EXPECT_NEAR(result.number("carrier_power"), 20 * std::log10(0.5), 0.01);
  EXPECT_NEAR(result.number("sinad"), 20 * std::log10(0.5 * 0.3 / std::numbers::sqrt2 / 0.001), 0.3);
  EXPECT_LT(result.number("thd"), 0.1);
  EXPECT_EQ(result.warning(), "");
  // the spectrum's peak stands at the rate, at the depth in dB
  auto const &levels = std::get<std::vector<float>>(result.audio->channels.at(0).data);
  auto const &grid = std::get<device::Grid>(result.audio->x.points);
  auto const peak = std::ranges::max_element(levels) - levels.begin();
  EXPECT_NEAR(grid.start + (static_cast<double>(peak) * (grid.stop - grid.start) / (grid.count - 1)), 1000, 100);
  EXPECT_NEAR(levels[static_cast<std::size_t>(peak)], 20 * std::log10(30.0), 1.5);
  EXPECT_EQ(result.audio->channels[0].unit, "dB%");
}

TEST(IqDemod, FmOf5KhzAt1KhzWithoutTheCarriersOffsetAndDrift) {
  auto spec = spec_of(Demod::fm);
  spec.bandwidth = 100e3; // the noise of a wider channel would raise the peaks
  auto const result = demodulate(spec, {.fm = 5000, .offset = 20'000, .drift = 50'000, .noise = 0.0005});
  EXPECT_EQ(result.time->channels[0].unit, "Hz");
  EXPECT_NEAR(result.number("half_peak"), 5000, 100);
  EXPECT_NEAR(result.number("peak_pos"), 5000, 150);
  EXPECT_NEAR(result.number("peak_neg"), 5000, 150);
  EXPECT_NEAR(result.number("rms"), 5000 / std::numbers::sqrt2, 20);
  EXPECT_NEAR(result.number("rate"), 1000, 0.1);
  EXPECT_NEAR(result.number("carrier_error"), 20'000 + (50'000 * 5e-3), 10); // at the middle of the capture
  EXPECT_LT(result.number("thd"), 0.2);
  EXPECT_EQ(result.data().size(), 2000U);
  EXPECT_EQ(result.warning(), "");
}

TEST(IqDemod, PmOf1RadWithOffsetDriftAndNoise) {
  auto const result = demodulate(spec_of(Demod::pm), {.pm = 1, .offset = -7000, .drift = 100'000, .noise = 0.001});
  EXPECT_EQ(result.time->channels[0].unit, "rad");
  EXPECT_NEAR(result.number("half_peak"), 1, 0.02);
  EXPECT_NEAR(result.number("rms"), 1 / std::numbers::sqrt2, 0.002);
  EXPECT_NEAR(result.number("rate"), 1000, 0.1);
  EXPECT_NEAR(result.number("carrier_error"), -7000 + (100'000 * 5e-3), 5);
}

TEST(IqDemod, TheHarmonicIsTheDistortion) {
  auto const result = demodulate(spec_of(Demod::am), {.am = 0.5, .harmonic = 0.1});
  EXPECT_NEAR(result.number("thd"), 10, 0.05);
  EXPECT_NEAR(result.number("sinad"), 20, 0.05);
}

TEST(IqDemod, AShortCaptureSaysSoInsteadOfNumbers) {
  for(Demod const demod : {Demod::am, Demod::fm, Demod::pm}) {
    Signal const signal{.am = demod == Demod::am ? 0.3 : 0, .fm = demod == Demod::fm ? 5000.0 : 0, .pm = demod == Demod::pm ? 1.0 : 0};
    auto const result = demodulate(spec_of(demod, 1.5e-3), signal);
    EXPECT_NE(result.warning().find("shorter than two periods"), std::string::npos) << static_cast<int>(demod) << result.warning();
    EXPECT_FALSE(result.has("half_peak"));
    EXPECT_FALSE(result.has("rate"));
    EXPECT_TRUE(result.has("carrier_power"));
  }
}

TEST(IqDemod, ACwHasNoRateAndNoiseHasNoCarrier) {
  for(Demod const demod : {Demod::am, Demod::fm, Demod::pm}) {
    auto const carrier = demodulate(spec_of(demod), {.offset = 3000, .noise = 0.0001});
    EXPECT_FALSE(carrier.has("rate")) << static_cast<int>(demod);
    EXPECT_FALSE(carrier.has("thd"));
    EXPECT_NEAR(carrier.number("carrier_error"), 3000, 5);
    EXPECT_EQ(carrier.warning(), "");
    auto const noise = demodulate(spec_of(demod), {.noise = 0.01, .amplitude = 0});
    EXPECT_EQ(noise.warning(), "no carrier") << static_cast<int>(demod);
    EXPECT_FALSE(noise.has("half_peak"));
    EXPECT_FALSE(noise.has("carrier_error"));
  }
}

TEST(IqDemod, TheFiltersAreThreeDecibelsDownAtTheirCornersAndDeemphasisRollsOff) {
  Signal const signal{.fm = 5000};
  auto const swing = [&](IqViewSpec const &spec) { return demodulate(spec, signal).number("half_peak"); };
  auto spec = spec_of(Demod::fm);
  spec.low_pass = 1000;
  EXPECT_NEAR(swing(spec), 5000 / std::numbers::sqrt2, 40);
  spec.low_pass = 200;
  EXPECT_LT(swing(spec), 300);
  spec.low_pass = 0;
  spec.high_pass = 1000;
  EXPECT_NEAR(swing(spec), 5000 / std::numbers::sqrt2, 40);
  spec.high_pass = 0;
  spec.deemphasis = 75e-6;
  EXPECT_NEAR(swing(spec), 5000 / std::hypot(1, two_pi * 1000 * 75e-6), 25);
  spec.deemphasis = 50e-6;
  EXPECT_NEAR(swing(spec), 5000 / std::hypot(1, two_pi * 1000 * 50e-6), 25);
}

TEST(IqDemod, AFilterNarrowerThanCarsonRuleIsNamed) {
  auto spec = spec_of(Demod::fm);
  spec.bandwidth = 10e3; // 5 kHz at 1 kHz needs 12 kHz
  EXPECT_NE(demodulate(spec, {.fm = 5000}).warning().find("Carson: 12 kHz"), std::string::npos);
  spec.bandwidth = 16e3;
  EXPECT_EQ(demodulate(spec, {.fm = 5000}).warning(), "");
}

TEST(IqDemod, ACaptureAfterAGapIsDemodulatedFromItsOwnSamplesOnly) {
  IqView view{spec_of(Demod::am)};
  Source source;
  EXPECT_TRUE(view.add(source.block(make({.am = 0.9}, 5000)), iq_schema()).empty());
  auto block = source.block(make({.am = 0.3}, 40000));
  block.gap = true;
  auto const frames = view.add(block, iq_schema());
  ASSERT_GE(frames.size(), 4U);
  Result const result{.time = frames[2], .audio = frames[3]};
  EXPECT_TRUE(result.time->gap);
  EXPECT_NEAR(result.number("peak_pos"), 30, 0.1);
}

TEST(IqDemod, TheNumbersComeFromEverySampleNotFromTheDrawnPoints) {
  auto const result = demodulate(spec_of(Demod::am, 0.03), {.am = 0.3}, 40000);
  EXPECT_EQ(result.data().size(), 2000U); // 30720 samples
  EXPECT_NEAR(result.number("rms"), 30 / std::numbers::sqrt2, 0.001);
}

TEST(IqDemod, AToneBetweenTwoBinsIsReadExactly) {
  auto const result = demodulate(spec_of(Demod::am), {.am = 0.3, .tone = 1234.5});
  EXPECT_NEAR(result.number("rate"), 1234.5, 0.01);
  EXPECT_NEAR(result.number("half_peak"), 30, 0.05);
  EXPECT_LT(result.number("thd"), 0.05);
  EXPECT_GT(result.number("sinad"), 60);
}

TEST(IqDemod, TheSmallestModulationThatIsAToneHasARateAndRoundingHasNone) {
  EXPECT_NEAR(demodulate(spec_of(Demod::am), {.am = 3e-4}).number("rate"), 1000, 1); // 0.03 %
  EXPECT_NEAR(demodulate(spec_of(Demod::fm), {.fm = 40}).number("rate"), 1000, 1);
  EXPECT_FALSE(demodulate(spec_of(Demod::fm), {.fm = 3}).has("rate")); // under 1e-5 of the sample rate
  EXPECT_NEAR(demodulate(spec_of(Demod::pm), {.pm = 0.01}).number("rate"), 1000, 1);
  EXPECT_FALSE(demodulate(spec_of(Demod::pm), {.pm = 3e-4}).has("rate")); // under 0.001 rad
}

TEST(IqDemod, SilenceHasNoCarrier) {
  auto const result = demodulate(spec_of(Demod::fm), {.amplitude = 0});
  EXPECT_EQ(result.warning(), "no carrier");
  EXPECT_TRUE(std::isfinite(result.number("carrier_power")));
  EXPECT_FALSE(result.has("rms"));
}

TEST(IqDemod, TheDrawnSignalFollowsTheModulationFromItsFirstPointToItsLast) {
  // 30720 samples in 2000 points, then 1536 samples of their own
  for(auto const &[span, tone_hz] : {std::pair{0.03, 100.0}, std::pair{1.5e-3, 1000.0}}) {
    auto const result = demodulate(spec_of(Demod::am, span), {.am = 0.3, .tone = tone_hz});
    auto const &drawn = result.data();
    auto const &grid = std::get<device::Grid>(result.time->x.points);
    ASSERT_EQ(drawn.size(), grid.count);
    EXPECT_NEAR(grid.stop, span * (grid.count - 1) / grid.count, 1e-5);
    for(std::size_t point = 0; point < drawn.size(); ++point) {
      double const time = (span * static_cast<double>(point) / static_cast<double>(drawn.size())) + (1 / rate);
      ASSERT_NEAR(drawn[point], 30 * std::cos(two_pi * tone_hz * time), 0.7) << point << " of " << span;
    }
  }
}

TEST(IqDemod, TheFiltersLeaveNoTransientAtTheEndsOfTheDrawnSignal) {
  auto spec = spec_of(Demod::fm);
  spec.low_pass = 10e3;
  auto const filtered = demodulate(spec, {.fm = 5000}).data();
  EXPECT_NEAR(filtered.front(), 5000, 150);
  EXPECT_NEAR(filtered.back(), 5000, 150); // ten periods: the last point is near a peak again
  spec.span = 10.25e-3;                    // the capture ends where the modulation crosses zero at its steepest
  EXPECT_NEAR(demodulate(spec, {.fm = 5000}).data().back(), 0, 150);
  spec.span = 10e-3;
  spec.low_pass = 0;
  spec.deemphasis = 75e-6;
  EXPECT_GT(demodulate(spec, {.fm = 5000}).data().front(), 4000);
}

TEST(IqDemod, AmAndPmHaveTheirOwnBandwidthRule) {
  auto spec = spec_of(Demod::am);
  spec.bandwidth = 19e3; // twice the 10 kHz tone is 20 kHz
  EXPECT_EQ(demodulate(spec, {.am = 0.3, .tone = 10e3}).warning(), "the filter is narrower than the signal needs (Carson: 20 kHz)");
  spec.demod = Demod::pm;
  spec.bandwidth = 21e3; // 2 · (0.1 rad + 1) · 10 kHz
  EXPECT_EQ(demodulate(spec, {.pm = 0.1, .tone = 10e3}).warning(), "the filter is narrower than the signal needs (Carson: 22 kHz)");
}

TEST(IqDemod, TheSpectrumEndsAtFourTimesTheLowPassAndTheDeemphasisIsFmsAlone) {
  auto spec = spec_of(Demod::am);
  spec.low_pass = 5000;
  spec.deemphasis = 75e-6;
  auto const result = demodulate(spec, {.am = 0.3});
  auto const grid = std::get<device::Grid>(result.audio->x.points);
  EXPECT_NEAR(grid.stop, 20e3, 300);
  // a point stands in the middle of its bins
  EXPECT_GE(grid.start, 0);
  EXPECT_LT(grid.start, (grid.stop - grid.start) / (grid.count - 1) / 2);
  auto const found = std::ranges::find(result.audio->provenance, std::string{"iqv.deemphasis"}, [](auto const &entry) { return entry.first; });
  ASSERT_NE(found, result.audio->provenance.end());
  EXPECT_EQ(device::as_number(found->second).value_or(NAN), 0.0);
}

TEST(IqDemod, AnUnwatchedDemodulationIsLeftOutAndTheNextWatchedCaptureHasIt) {
  IqView view{spec_of(Demod::am)};
  Source source;
  EXPECT_EQ(view.add(source.block(make({.am = 0.3}, 12000)), iq_schema(), false).size(), 2U);
  EXPECT_EQ(view.add(source.block(make({.am = 0.3}, 40000)), iq_schema(), true).size(), 4U);
}

TEST(IqDemod, OffSendsNoDemodulatedFrames) {
  IqView view{{.span = 10e-3}};
  Source source;
  auto const frames = view.add(source.block(make({}, 12000)), iq_schema());
  ASSERT_EQ(frames.size(), 2U);
}

} // namespace
