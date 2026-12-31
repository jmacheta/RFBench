#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <random>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "measure_frames.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/measure.hpp"

namespace {

using namespace measure_test;

// Every zero-span result carries it.
constexpr char const *zero_span_caveat = "rise and fall are limited by the RBW";

constexpr char const *spacing_caveat = "rise and fall are limited by the point spacing";

float dbm_of(double power) { return static_cast<float>(10.0 * std::log10(power)); }

// One point per second.
rfbench::measure::MeasurementResult burst_of(std::vector<float> const &levels, rfbench::measure::MeasurementSpec const &spec = spec_of("burst")) {
  Processor processor{measured_settings(spec)};
  auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
  return result.value().measurement.value();
}

void then(std::vector<float> &levels, int count, float level) { levels.insert(levels.end(), static_cast<std::size_t>(count), level); }

TEST(Measure, ARectangularBurstTrainGivesItsBurstPowerOffLevelWidthPeriodAndDutyCycle) {
  // Ten points on and ten off, x spacing 1. The period is the distance between the complete bursts' first on-points, the duty
  // cycle the width over the period.
  std::vector<float> levels;
  for(int burst = 0; burst < 3; ++burst) {
    levels.insert(levels.end(), 10, dbm_of(1e-2));
    levels.insert(levels.end(), 10, dbm_of(1e-6));
  }
  Processor processor{measured_settings(spec_of("burst"))};
  auto const result = processor.process(zero_span(levels, 59), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  EXPECT_EQ(measurement.id, "burst");
  EXPECT_EQ(measurement.unit, "dBm");
  ASSERT_TRUE(measurement.value.has_value());
  EXPECT_NEAR(measurement.value.value(), -20.0, 1e-6);
  ASSERT_TRUE(row(measurement, "off_level").value.has_value());
  EXPECT_NEAR(row(measurement, "off_level").value.value(), -60.0, 1e-6);
  ASSERT_TRUE(row(measurement, "threshold").value.has_value());
  EXPECT_NEAR(row(measurement, "threshold").value.value(), -23.0, 1e-6); // the peak − 3 dB
  ASSERT_TRUE(row(measurement, "width").value.has_value());
  // Between the threshold crossings, interpolated at both edges: a 10-point burst reads its full 10 points, not the 9 between
  // the on-points.
  EXPECT_NEAR(row(measurement, "width").value.value(), 10.0, 1e-2);
  ASSERT_TRUE(row(measurement, "period").value.has_value());
  EXPECT_NEAR(row(measurement, "period").value.value(), 20.0, 1e-9);
  ASSERT_TRUE(row(measurement, "frequency").value.has_value());
  EXPECT_NEAR(row(measurement, "frequency").value.value(), 0.05, 1e-9);
  ASSERT_TRUE(row(measurement, "duty_cycle").value.has_value());
  EXPECT_NEAR(row(measurement, "duty_cycle").value.value(), 50.0, 1e-1); // 100·10/20
  ASSERT_EQ(measurement.art.bands.size(), 3U);
  EXPECT_EQ(measurement.art.bands[0].from, 0.0);
  EXPECT_EQ(measurement.art.bands[0].to, 9.0);
  EXPECT_EQ(measurement.warnings, std::vector<std::string>{spacing_caveat});
}

TEST(Measure, ABurstWithLinearRampsGivesItsRiseAndFallTime) {
  // Linear power ramps of ten intervals each between flat −60 dBm regions.
  constexpr double off_power = 1e-6;
  constexpr double on_power = 1e-2;
  std::vector<float> levels(50, dbm_of(off_power));
  for(int r = 0; r <= 10; ++r) { // ramp up, linear in power
    levels.push_back(dbm_of(off_power + ((static_cast<double>(r) / 10.0) * (on_power - off_power))));
  }
  levels.insert(levels.end(), 5, dbm_of(on_power)); // flat top
  for(int r = 10; r >= 0; --r) {                    // ramp down
    levels.push_back(dbm_of(off_power + ((static_cast<double>(r) / 10.0) * (on_power - off_power))));
  }
  levels.insert(levels.end(), 50, dbm_of(off_power));
  Processor processor{measured_settings(spec_of("burst"))};
  auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(row(measurement, "rise").value.has_value());
  // 8 intervals of a top that is flat; the middle half of the burst reaches one interval into each ramp.
  EXPECT_NEAR(row(measurement, "rise").value.value(), 7.82, 0.01);
  ASSERT_TRUE(row(measurement, "fall").value.has_value());
  EXPECT_NEAR(row(measurement, "fall").value.value(), 7.82, 0.01);
  ASSERT_EQ(measurement.art.marks.size(), 4U); // the 10 % and 90 % points of the rise and of the fall
  // The ramp points between the 10 % and 90 % crossings are no off level: only the flat regions are.
  ASSERT_TRUE(row(measurement, "off_level").value.has_value());
  EXPECT_NEAR(row(measurement, "off_level").value.value(), -60.0, 1e-6);
}

// The pulses stand at places that are no multiple of the point spacing.
TEST(Measure, ABurstTrainBetweenThePointsReadsItsWidthAndPeriodFinerThanTheSpacing) {
  constexpr double period = 100.6;
  constexpr double width = 31.4; // at half power
  constexpr double ramp = 6;
  std::vector<float> levels;
  for(int point = 0; point < 501; ++point) {
    double const from_middle = std::abs(std::fmod(point + 20.3, period) - (period / 2));
    double const shape = std::clamp((((width + ramp) / 2) - from_middle) / ramp, 0.0, 1.0);
    levels.push_back(dbm_of(1e-9 + (1e-2 * shape)));
  }
  Processor processor{measured_settings(spec_of("burst"))};
  auto const result = processor.process(zero_span(levels, 500), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  EXPECT_NEAR(row(measurement, "width").value.value_or(0), width, 0.05);
  EXPECT_NEAR(row(measurement, "period").value.value_or(0), period, 0.02);
  EXPECT_NEAR(row(measurement, "rise").value.value_or(0), 0.8 * ramp, 0.1);
  EXPECT_NEAR(row(measurement, "duty_cycle").value.value_or(0), 100 * width / period, 0.05);
  EXPECT_TRUE(measurement.warnings.empty());
}

TEST(Measure, BurstsOfTwoLengthsGiveTheDutyCycleOfTheWholePeriods) {
  // 10 and 30 points on by turns, one each 50: 40 % of the time, whatever the first burst is.
  std::vector<float> levels;
  then(levels, 20, -60);
  for(int burst = 0; burst < 5; ++burst) {
    int const width = burst % 2 == 0 ? 10 : 30;
    then(levels, width, -20);
    then(levels, 50 - width, -60);
  }
  auto const measurement = burst_of(levels);
  EXPECT_NEAR(row(measurement, "period").value.value_or(0), 50.0, 1e-9);
  EXPECT_NEAR(row(measurement, "width").value.value_or(0), 10.0, 1e-2);
  EXPECT_NEAR(row(measurement, "duty_cycle").value.value_or(0), 40.0, 1e-1);
}

TEST(Measure, ASingleBurstAnswersNeedsTwoBurstsForPeriodAndDutyCycle) {
  // The period, repetition frequency and duty cycle need two bursts.
  std::vector<float> levels(10, dbm_of(1e-6));
  levels.insert(levels.end(), 10, dbm_of(1e-2));
  levels.insert(levels.end(), 10, dbm_of(1e-6));
  Processor processor{measured_settings(spec_of("burst"))};
  auto const result = processor.process(zero_span(levels, 29), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(measurement.value.has_value());
  EXPECT_NEAR(measurement.value.value(), -20.0, 1e-6);
  ASSERT_TRUE(row(measurement, "width").value.has_value());
  EXPECT_NEAR(row(measurement, "width").value.value(), 10.0, 1e-2); // the threshold crossings, interpolated at both edges
  EXPECT_FALSE(row(measurement, "period").value.has_value());
  EXPECT_FALSE(row(measurement, "frequency").value.has_value());
  EXPECT_FALSE(row(measurement, "duty_cycle").value.has_value());
  EXPECT_EQ(measurement.warnings, (std::vector<std::string>{"needs two bursts", spacing_caveat}));
}

TEST(Measure, ABurstCutByTheWindowEdgeLeavesTheWidthAndPeriodToTheCompleteOnes) {
  // The first burst is cut by the window's left edge: the width and the period read from the complete ones, the burst power
  // still averages every on-point.
  std::vector<float> levels(5, dbm_of(1e-2)); // the cut burst, from the window's first point
  levels.insert(levels.end(), 5, dbm_of(1e-6));
  levels.insert(levels.end(), 10, dbm_of(1e-2));
  levels.insert(levels.end(), 5, dbm_of(1e-6));
  levels.insert(levels.end(), 10, dbm_of(1e-2));
  levels.insert(levels.end(), 5, dbm_of(1e-6));
  Processor processor{measured_settings(spec_of("burst"))};
  auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(measurement.value.has_value());
  EXPECT_NEAR(measurement.value.value(), -20.0, 1e-6); // every on-point, the cut burst included
  ASSERT_TRUE(row(measurement, "width").value.has_value());
  EXPECT_NEAR(row(measurement, "width").value.value(), 10.0, 1e-2); // the complete burst's crossings, not the cut one's
  ASSERT_TRUE(row(measurement, "period").value.has_value());
  EXPECT_NEAR(row(measurement, "period").value.value(), 15.0, 1e-9); // x 10 to x 25
  ASSERT_TRUE(row(measurement, "duty_cycle").value.has_value());
  EXPECT_NEAR(row(measurement, "duty_cycle").value.value(), 66.65, 1e-2); // 100·width/15
  EXPECT_EQ(measurement.warnings, std::vector<std::string>{spacing_caveat});
}

TEST(Measure, AWindowWhoseBurstsTouchTheEdgesCarriesNoWidth) {
  // Both bursts touch an edge of the window, so their width and period are not observable.
  std::vector<float> levels(10, dbm_of(1e-2));
  levels.insert(levels.end(), 5, dbm_of(1e-6));
  levels.insert(levels.end(), 10, dbm_of(1e-2));
  Processor processor{measured_settings(spec_of("burst"))};
  auto const result = processor.process(zero_span(levels, 24), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(measurement.value.has_value());
  EXPECT_NEAR(measurement.value.value(), -20.0, 1e-6);
  EXPECT_FALSE(row(measurement, "width").value.has_value());
  EXPECT_FALSE(row(measurement, "period").value.has_value());
  EXPECT_EQ(measurement.warnings, (std::vector<std::string>{"the bursts touch the window's edge"}));
}

TEST(Measure, AGateOverAKnownIntervalGivesItsMeanPeakAndMinimum) {
  // −40, −20 and 0 dBm at x = 0…1, 2…3 and 4…5: the gate 2.5…4.5 holds the points x = 3 (−20) and x = 4 (0).
  std::vector<float> const levels{-40.0F, -40.0F, -20.0F, -20.0F, 0.0F, 0.0F};
  Processor processor{measured_settings(spec_of("gate", R"({"gate_start":2.5,"gate_stop":4.5})"))};
  auto const result = processor.process(zero_span(levels, 5), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  EXPECT_EQ(measurement.id, "gate");
  EXPECT_EQ(measurement.unit, "dBm");
  ASSERT_TRUE(measurement.value.has_value());
  // The mean of 10^(−2) and 10^0 = 0.505, as 10·log10(0.505) = −2.967 dB.
  EXPECT_NEAR(measurement.value.value(), 10.0 * std::log10(0.505), 1e-6);
  ASSERT_TRUE(row(measurement, "peak").value.has_value());
  EXPECT_NEAR(row(measurement, "peak").value.value(), 0.0, 1e-9);
  ASSERT_TRUE(row(measurement, "min").value.has_value());
  EXPECT_NEAR(row(measurement, "min").value.value(), -20.0, 1e-9);
  EXPECT_TRUE(measurement.warnings.empty());
}

TEST(Measure, AGateOutsideTheWindowCarriesNoResult) {
  std::vector<float> const levels{-40.0F, -20.0F, 0.0F};
  Processor processor{measured_settings(spec_of("gate", R"({"gate_start":10,"gate_stop":20})"))};
  auto const result = processor.process(zero_span(levels, 2), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"no points in the gate"}));
}

TEST(Measure, AnAMEnvelopeOfKnownDepthGivesItsModulationDepthAndFrequency) {
  // 1 + m·cos(2π·f·t) over 0…0.1 s at 1001 points: Vmax = 1 + m and Vmin = 1 − m, so the depth reads 100·m %.
  auto const check = [](double depth, double expected_percent) {
    std::vector<float> levels;
    levels.reserve(1001);
    for(int i = 0; i < 1001; ++i) {
      double const time_s = 0.1 * static_cast<double>(i) / 1000.0;
      double const envelope = 1.0 + (depth * std::cos(2.0 * std::numbers::pi_v<double> * 100.0 * time_s));
      levels.push_back(static_cast<float>(20.0 * std::log10(envelope)));
    }
    Processor processor{measured_settings(spec_of("am"))};
    auto const result = processor.process(zero_span(levels, 0.1), schema(), 1);
    ASSERT_TRUE(result.has_value());
    ASSERT_TRUE(result->measurement.has_value());
    auto const &measurement = *result->measurement;
    EXPECT_EQ(measurement.id, "am");
    EXPECT_EQ(measurement.unit, "%");
    ASSERT_TRUE(measurement.value.has_value()) << depth;
    EXPECT_NEAR(measurement.value.value(), expected_percent, 0.5) << depth;
    ASSERT_TRUE(row(measurement, "frequency").value.has_value()) << depth;
    EXPECT_NEAR(row(measurement, "frequency").value.value(), 100.0, 2.0) << depth;
    ASSERT_TRUE(row(measurement, "vmax").value.has_value()) << depth;
    ASSERT_TRUE(row(measurement, "vmin").value.has_value()) << depth;
    EXPECT_TRUE(row(measurement, "vmax").value.value() > row(measurement, "vmin").value.value()) << depth;
    EXPECT_TRUE(measurement.warnings.empty()) << depth;
  };
  check(0.3, 30.0);
  check(0.8, 80.0);
}

// Each sweep starts elsewhere in the envelope, so their average is nearly flat.
TEST(Measure, AnEnvelopeIsReadFromOneSweepWhateverTheTraceMode) {
  std::mt19937 rng(7); // NOLINT(cert-msc32-c,cert-msc51-cpp): a seeded test
  std::uniform_real_distribution<double> phase(0, 2 * std::numbers::pi);
  for(auto const trace_mode : {TraceMode::average, TraceMode::max_hold, TraceMode::min_hold}) {
    Settings settings = measured_settings(spec_of("am"));
    settings.traces[0].mode = trace_mode;
    settings.traces[0].count = 10;
    Processor processor{settings};
    for(std::uint64_t sweep = 1; sweep <= 20; ++sweep) {
      double const start = phase(rng);
      std::vector<float> levels;
      levels.reserve(400);
      for(int point = 0; point < 400; ++point) {
        levels.push_back(static_cast<float>(-20 + (20 * std::log10(1 + (0.8 * std::sin(start + (point * 2 * std::numbers::pi / 100)))))));
      }
      auto frame = std::make_shared<Frame>(*zero_span(levels, 0.004));
      frame->sequence = sweep;
      auto const result = processor.process(frame, schema(), 1);
      EXPECT_NEAR(result.value().measurement.value().value.value(), 80, 1);
    }
  }
}

TEST(Measure, AnAMEnvelopeWithFewerThanTwoPeaksCarriesNoFrequency) {
  // A flat envelope has no two peaks, so the modulation frequency is not reported.
  std::vector<float> const levels(50, -40.0F);
  Processor processor{measured_settings(spec_of("am"))};
  auto const result = processor.process(zero_span(levels, 0.1), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(measurement.value.has_value());
  EXPECT_NEAR(measurement.value.value(), 0.0, 1e-9); // Vmax = Vmin: no modulation
  EXPECT_FALSE(row(measurement, "frequency").value.has_value());
  EXPECT_EQ(measurement.warnings, (std::vector<std::string>{"the envelope holds no two peaks"}));
}

TEST(Measure, AnAMEnvelopeOfNoLevelCarriesNoDepth) {
  // A channel of −inf dBm has no level, so the depth is not computed.
  std::vector<float> const levels(50, -std::numeric_limits<float>::infinity());
  Processor processor{measured_settings(spec_of("am"))};
  auto const result = processor.process(zero_span(levels, 0.1), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"the envelope is zero"}));
}

// Noise and flat tops do not multiply the rising crossings of the mid level.
TEST(Measure, ANoisyAMEnvelopeOfKnownDepthGivesItsModulationFrequency) {
  auto const check = [](double depth) {
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp): the fixed seed keeps the test's noise reproducible
    std::mt19937 gen(42);
    std::uniform_real_distribution<double> noise(-0.5, 0.5);
    std::vector<float> levels;
    levels.reserve(1001);
    for(int i = 0; i < 1001; ++i) {
      double const time_s = 0.1 * static_cast<double>(i) / 1000.0;
      double const envelope = 1.0 + (depth * std::cos(2.0 * std::numbers::pi_v<double> * 100.0 * time_s));
      double const level_db = (20.0 * std::log10(envelope)) + noise(gen);
      levels.push_back(static_cast<float>(std::round(level_db * 100.0) / 100.0)); // 0.01 dB quantisation
    }
    Processor processor{measured_settings(spec_of("am"))};
    auto const result = processor.process(zero_span(levels, 0.1), schema(), 1);
    ASSERT_TRUE(result.has_value());
    ASSERT_TRUE(result->measurement.has_value());
    auto const &measurement = *result->measurement;
    ASSERT_TRUE(measurement.value.has_value()) << depth;
    ASSERT_TRUE(row(measurement, "frequency").value.has_value()) << depth;
    EXPECT_NEAR(row(measurement, "frequency").value.value(), 100.0, 1.0) << depth;
    EXPECT_TRUE(measurement.warnings.empty()) << depth;
  };
  check(0.3);
  check(0.8);
}

TEST(Measure, APulseTrainWithRippleOnItsTopGivesTheWidthAndDutyCycleOfEveryPulse) {
  // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp): the fixed seed keeps the test's ripple reproducible
  std::mt19937 gen(7);
  std::uniform_real_distribution<double> ripple(-0.5, 0.5);
  std::vector<float> levels;
  levels.insert(levels.end(), 10, dbm_of(1e-6));
  for(int pulse = 0; pulse < 3; ++pulse) {
    for(int k = 0; k < 10; ++k) {
      levels.push_back(dbm_of(1e-2 * std::pow(10.0, ripple(gen) / 10.0)));
    }
    levels.insert(levels.end(), 10, dbm_of(1e-6));
  }
  Processor processor{measured_settings(spec_of("burst"))};
  auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_EQ(measurement.art.bands.size(), 3U); // one burst per pulse
  ASSERT_TRUE(row(measurement, "width").value.has_value());
  EXPECT_NEAR(row(measurement, "width").value.value(), 10.0, 0.2); // the threshold crossings at both edges
  ASSERT_TRUE(row(measurement, "duty_cycle").value.has_value());
  EXPECT_NEAR(row(measurement, "duty_cycle").value.value(), 50.0, 1.0);
  ASSERT_TRUE(row(measurement, "rise").value.has_value());
  EXPECT_NEAR(row(measurement, "rise").value.value(), 0.8, 0.2);
  ASSERT_TRUE(row(measurement, "fall").value.has_value());
  EXPECT_NEAR(row(measurement, "fall").value.value(), 0.8, 0.2);
  ASSERT_EQ(measurement.art.marks.size(), 4U);
  EXPECT_GT(measurement.art.marks[0].x, 9.0); // the 10 % point sits in the gap before the pulse
  EXPECT_LT(measurement.art.marks[0].x, 10.0);
}

// A point leaves the on state only below threshold minus 1 dB.
TEST(Measure, ARippleNearTheThresholdDoesNotSplitOneBurst) {
  // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp): the fixed seed keeps the test's ripple reproducible
  std::mt19937 gen(7);
  std::uniform_real_distribution<double> ripple(-0.8, 0.8); // dips below the 1 dB threshold, stays above its hold
  std::vector<float> levels;
  levels.insert(levels.end(), 10, dbm_of(1e-6));
  for(int pulse = 0; pulse < 3; ++pulse) {
    for(int k = 0; k < 10; ++k) {
      levels.push_back(dbm_of(1e-2 * std::pow(10.0, ripple(gen) / 10.0)));
    }
    levels.insert(levels.end(), 10, dbm_of(1e-6));
  }
  Processor processor{measured_settings(spec_of("burst", R"({"db":1.0})"))};
  auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  EXPECT_EQ(measurement.art.bands.size(), 3U); // the dips below the threshold stay inside their pulse
  EXPECT_TRUE(measurement.value.has_value());
}

// With every point on there is no off-point, and a flat window has no burst above the threshold.
TEST(Measure, ANoiseOrACWWindowCarriesNoBurst) {
  auto const check = [](std::vector<float> const &levels) {
    Processor processor{measured_settings(spec_of("burst"))};
    auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
    ASSERT_TRUE(result.has_value());
    ASSERT_TRUE(result->measurement.has_value());
    EXPECT_FALSE(result->measurement->value.has_value());
    EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"no burst above the threshold"}));
  };
  // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp): the fixed seed keeps the test's noise reproducible
  std::mt19937 gen(11);
  std::uniform_real_distribution<double> noise(-0.5, 0.5);
  std::vector<float> noisy;
  noisy.reserve(200);
  for(int i = 0; i < 200; ++i) {
    noisy.push_back(dbm_of(1e-4) + static_cast<float>(noise(gen)));
  }
  check(noisy);
  check(std::vector<float>(200, dbm_of(1e-4)));
}

// Faster than about 1/RBW.
TEST(Measure, ABurstWithAFastRiseCarriesTheCaveatAfterTheReasons) {
  std::vector<float> levels(10, dbm_of(1e-6));
  levels.insert(levels.end(), 10, dbm_of(1e-2));
  levels.insert(levels.end(), 10, dbm_of(1e-6));
  Processor processor{measured_settings(spec_of("burst"))};
  auto const result = processor.process(zero_span(levels, 0.0029), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(row(measurement, "rise").value.has_value());
  EXPECT_EQ(measurement.warnings, (std::vector<std::string>{"needs two bursts", zero_span_caveat}));
}

// The search runs backwards inside the burst, so the 90 % point never leaves it.
TEST(Measure, ABurstWhoseLastOnPointSitsBelowTheNinetyPercentPointSearchesTheFallBackwards) {
  std::vector<float> levels(10, dbm_of(1e-6));
  levels.push_back(dbm_of(1e-2 * 0.5)); // the ramp up's first interval, below the threshold
  levels.insert(levels.end(), {dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2),
                               dbm_of(1e-2), dbm_of(1e-2)}); // the flat top
  levels.push_back(dbm_of(1e-2 * 0.5));                      // the ramp down's last interval, the burst's last on-point
  levels.insert(levels.end(), 10, dbm_of(1e-3));             // the gap after the burst, below the 10 % point
  Processor processor{measured_settings(spec_of("burst"))};
  auto const result = processor.process(zero_span(levels, static_cast<double>(levels.size() - 1)), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_TRUE(row(measurement, "rise").value.has_value());
  EXPECT_NEAR(row(measurement, "rise").value.value(), 1.44, 1e-3);
  ASSERT_TRUE(row(measurement, "fall").value.has_value());
  EXPECT_NEAR(row(measurement, "fall").value.value(), 1.595, 1e-3);
  ASSERT_EQ(measurement.art.marks.size(), 4U);                        // rise, then fall
  EXPECT_LT(measurement.art.marks[2].x, measurement.art.bands[0].to); // the 90 % point inside the burst
  EXPECT_GT(measurement.art.marks[3].x, measurement.art.bands[0].to); // the 10 % point in the gap after it
}

TEST(Measure, ASpectrumMeasurementOnAZeroSpanFrameCarriesNotASpectrum) {
  Processor processor{measured_settings(spec_of("channel_power", R"({"start":0.0,"stop":1.0})"))};
  auto const result = processor.process(zero_span({-10.0F, -20.0F, -30.0F}, 2.0), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"not a spectrum"});
}

TEST(Measure, AZeroSpanMeasurementOnASpectrumFrameCarriesNotAZeroSpan) {
  // The burst measurement needs a zero-span frame.
  Processor processor{measured_settings(spec_of("burst"))};
  auto const result = processor.process(measured({-10.0F, -20.0F, -30.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"not a zero span"});
}

TEST(Measure, AZeroSpanMeasurementOnAPlainUnitCarriesNotAPowerUnit) {
  // The AM measurement needs a power unit.
  Processor processor{measured_settings(spec_of("am"))};
  auto const result = processor.process(zero_span({-10.0F, -20.0F, -30.0F}, 2, ""), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"not a power unit"});
}

TEST(Measure, ABurstWithNoPointAboveTheThresholdCarriesNoValue) {
  // An absolute threshold above every point leaves no on-period.
  std::vector<float> const levels(20, dbm_of(1e-6));                                                // −60 dBm flat
  Processor processor{measured_settings({.id = "burst", .fields = {{"threshold", dbm_of(1e-2)}}})}; // −20 dBm absolute
  auto const result = processor.process(zero_span(levels, 19), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"no burst above the threshold"}));
}

TEST(Measure, TheBurstSettingsAreChecked) {
  Settings settings = mode(TraceMode::clear_write);
  auto const refused = [&settings](rfbench::measure::MeasurementSpec spec) {
    settings.measurement = std::move(spec);
    return rfbench::measure::check(settings, {"trace[1]"}).value_or("");
  };
  EXPECT_EQ(refused(spec_of("burst", R"({"db":-1})")), "measurement: db is not a number of at least 0");
  EXPECT_EQ(refused({.id = "burst", .fields = {{"db", std::numeric_limits<double>::infinity()}}}), "measurement: db is not a number");
  EXPECT_EQ(refused(spec_of("burst", R"({"db":3})")), "");
  EXPECT_EQ(refused(spec_of("gate")), "");
  // The missing stop reads as the window's end.
  EXPECT_EQ(refused(spec_of("gate", R"({"gate_start":2})")), "");
  EXPECT_EQ(refused(spec_of("am")), "");
}

TEST(Measure, AChannelWindowWithOnlyAStartIsRefused) {
  // A missing edge reads as 0 for the channel kinds, so a start without a stop inverts the window.
  Settings settings = mode(TraceMode::clear_write);
  settings.measurement = spec_of("channel_power", R"({"start":2})");
  EXPECT_EQ(rfbench::measure::check(settings, {"trace[1]"}).value_or(""), "measurement: the channel's start is above its stop");
}

TEST(Measure, AGateWithOnlyAStartCoversTheRestOfTheWindow) {
  // From 2 s to the end: the three last points of the 0…4 s frame.
  Processor processor{measured_settings(spec_of("gate", R"({"gate_start":2})"))};
  auto const result = processor.process(zero_span({dbm_of(1e-6), dbm_of(1e-6), dbm_of(1e-5), dbm_of(1e-4), dbm_of(1e-3)}, 4), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(result->measurement->value.value(), 10.0 * std::log10((1e-5 + 1e-4 + 1e-3) / 3), 1e-9);
  EXPECT_TRUE(result->measurement->warnings.empty());
}

TEST(Measure, ABurstWhoseFirstOnPointSitsBelowTheTenPercentPointReadsTheLaterCrossing) {
  // The first two on-points stay below the 10 % point: the crossing sits between the second and the third.
  std::vector<float> const levels{dbm_of(1e-6),   dbm_of(1e-6), dbm_of(1e-6), dbm_of(1e-6), dbm_of(1e-6), dbm_of(6e-4), dbm_of(8e-4),
                                  dbm_of(1.2e-3), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2),
                                  dbm_of(1e-2),   dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-2), dbm_of(1e-6),
                                  dbm_of(1e-6),   dbm_of(1e-6), dbm_of(1e-6), dbm_of(1e-6)};
  Processor processor{measured_settings(spec_of("burst", R"({"db":20})"))};
  auto const result = processor.process(zero_span(levels, 24), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  auto const &measurement = *result->measurement;
  ASSERT_EQ(measurement.art.marks.size(), 4U);
  EXPECT_NEAR(measurement.art.marks[0].x, 6.5023, 1e-3);
}

TEST(Measure, AnAMEnvelopeWithOneInteriorPeakCarriesNoFrequency) {
  // A single rising crossing of the mid level: the frequency is not guessed.
  std::vector<float> levels;
  for(int k = 0; k <= 100; ++k) {
    double const time = 0.00012 * k;
    double const voltage = 1.0 + (0.3 * std::cos(2.0 * std::numbers::pi_v<double> * 100.0 * (time - 0.005)));
    levels.push_back(dbm_of(voltage * voltage));
  }
  Processor processor{measured_settings(spec_of("am"))};
  auto const result = processor.process(zero_span(levels, 0.012), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  EXPECT_FALSE(row(*result->measurement, "frequency").value.has_value());
  EXPECT_EQ(result->measurement->warnings, (std::vector<std::string>{"the envelope holds no two peaks"}));
}

TEST(Measure, AnAMFrequencyIgnoresAMonotonicWindowEdge) {
  // The peak sits before the window, so the falling first point is not a crossing.
  std::vector<float> levels;
  for(int k = 0; k <= 300; ++k) {
    double const time = 0.0001 * k;
    double const voltage = 1.0 + (0.3 * std::cos(2.0 * std::numbers::pi_v<double> * 100.0 * (time + 0.002)));
    levels.push_back(dbm_of(voltage * voltage));
  }
  Processor processor{measured_settings(spec_of("am"))};
  auto const result = processor.process(zero_span(levels, 0.03), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement.has_value());
  ASSERT_TRUE(row(*result->measurement, "frequency").value.has_value());
  EXPECT_NEAR(row(*result->measurement, "frequency").value.value_or(0), 100.0, 1.0);
}

// Every documented count and range is inclusive.
TEST(Measure, SettingsAtTheDocumentedLimitsAreAccepted) {
  std::vector<device::Id> const channels{"s21"};
  auto const refusal = [&channels](Settings const &settings) { return rfbench::measure::check(settings, channels).value_or(""); };
  for(auto const &spec : {
          spec_of("aclr",
                  R"({"adjacent":[{"offset":1,"bandwidth":1},{"offset":2,"bandwidth":1},{"offset":3,"bandwidth":1},{"offset":4,"bandwidth":1}]})"),
          spec_of("cnr", R"({"stop":10,"noise_offset":7,"noise_bandwidth":4})"),  // the noise band starts where the carrier ends
          spec_of("cnr", R"({"stop":10,"noise_offset":-7,"noise_bandwidth":4})"), // and ends where it starts
          spec_of("harmonics", R"({"count":2})"),
          spec_of("peak_table", R"({"peaks":1})"),
          spec_of("burst", R"({"db":0})"),
      }) {
    Settings settings;
    settings.measurement = spec;
    EXPECT_EQ(refusal(settings), "") << spec.id;
  }

  Settings settings;
  settings.traces[0].smoothing = 100;
  settings.excursion = 0;
  settings.traces[0].count = 2;
  settings.traces[1].count = 10000;
  settings.traces[0].math = "-T12";
  settings.markers = {marker("m", MarkerKind::peak)};
  settings.markers[0].trace_no = 12;
  for(int i = 0; i < 8; ++i) {
    std::string const name = std::to_string(i);
    std::vector<rfbench::measure::LimitPoint> points(256);
    for(auto [at_x, point] : std::views::enumerate(points)) {
      point.x = static_cast<double>(at_x);
    }
    settings.limits.push_back(limit_line("L" + name, std::move(points)));
    settings.limits.back().trace_no = 12;
    settings.ripple.push_back({.id = "R" + name,
                               .name = "",
                               .trace_no = 12,
                               .format = rfbench::measure::SFormat::logmag,
                               .bands = std::vector<rfbench::measure::RippleBandSpec>(64, {.f1 = 1, .f2 = 2, .max = 0})});
    std::vector<rfbench::measure::TransducerPoint> factor_points;
    for(int f = 1; f <= 1024; ++f) {
      factor_points.push_back({.f = static_cast<double>(f), .db = 0});
    }
    settings.transducers.push_back(factor("T" + name, TransducerKind::loss, std::move(factor_points)));
    rfbench::measure::FixtureSpec fixture;
    fixture.name = "F" + name;
    fixture.port = 2;
    fixture.vna_side = 2;
    for(int f = 0; f < 2001; ++f) { // a file may start at 0 Hz
      fixture.points.push_back({.f = static_cast<double>(f)});
    }
    settings.fixtures.push_back(std::move(fixture));
  }
  settings.limits[0].points[1].x = settings.limits[0].points[0].x; // a vertical step
  // One antenna factor may be enabled beside a disabled one.
  settings.transducers[0].kind = TransducerKind::antenna;
  settings.transducers[1].kind = TransducerKind::antenna;
  settings.transducers[1].enabled = false;
  for(std::uint32_t const points : {2U, 10001U}) {
    settings.time_domain =
        rfbench::measure::TimeDomainSpec{.mode = rfbench::measure::TimeMode::bandpass, .kaiser_beta = 0, .points = points, .velocity_factor = 1};
    EXPECT_EQ(refusal(settings), "") << points;
  }
}

TEST(Measure, ABurstOneOffPointFromEitherEdgeReadsItsEdges) {
  // Linear in power: 10 % to 90 % of the step is 0.8 of the point distance.
  std::vector<float> levels{-60.0F};
  then(levels, 10, -20.0F);
  then(levels, 1, -60.0F);
  auto const burst = burst_of(levels);
  EXPECT_NEAR(row(burst, "rise").value.value_or(0), 0.8, 1e-6);
  EXPECT_NEAR(row(burst, "fall").value.value_or(0), 0.8, 1e-6);
  EXPECT_NEAR(burst.art.marks.at(0).x, 0.1, 1e-6);
  EXPECT_NEAR(burst.art.marks.at(3).x, 10.9, 1e-6);
}

TEST(Measure, ADipOnABurstsTopBeforeItsEndIsNotTheFall) {
  std::vector<float> levels{-60.0F};
  then(levels, 8, -20.0F);
  then(levels, 1, -22.0F); // below the 90 % point, at or above the threshold of -23 dBm
  then(levels, 1, -20.0F);
  then(levels, 5, -60.0F);
  auto const burst = burst_of(levels);
  ASSERT_EQ(burst.art.bands.size(), 1U);
  EXPECT_GT(burst.art.marks.at(2).x, burst.art.bands[0].to);
  EXPECT_LT(row(burst, "fall").value.value_or(0), 1.0);
}

TEST(Measure, AnEdgeThatNeverReachesItsTenPercentPointIsNotInsideTheWindow) {
  // -26 dBm is off (the threshold is -23 dBm) but above 10 % of the step from the mean off level.
  std::vector<float> slow_rise;
  then(slow_rise, 3, -26.0F);
  then(slow_rise, 10, -20.0F);
  then(slow_rise, 50, -60.0F);
  auto const rise = burst_of(slow_rise);
  EXPECT_FALSE(row(rise, "rise").value.has_value());
  EXPECT_TRUE(row(rise, "fall").value.has_value());
  EXPECT_EQ(rise.warnings.at(0), "the first burst's rise is not inside the window");

  std::vector<float> const slow_fall(slow_rise.rbegin(), slow_rise.rend());
  auto const fall = burst_of(slow_fall);
  EXPECT_TRUE(row(fall, "rise").value.has_value());
  EXPECT_FALSE(row(fall, "fall").value.has_value());
  EXPECT_EQ(fall.warnings.at(0), "the first burst's fall is not inside the window");
}

TEST(Measure, APointAtTheAbsoluteThresholdIsOn) {
  std::vector<float> levels(5, -60.0F);
  then(levels, 10, -20.0F);
  then(levels, 5, -60.0F);
  auto const burst = burst_of(levels, {.id = "burst", .fields = {{"threshold", -20.0}}});
  ASSERT_EQ(burst.art.bands.size(), 1U);
  EXPECT_EQ(burst.art.bands[0].from, 5.0);
  EXPECT_EQ(burst.art.bands[0].to, 14.0);
  EXPECT_NEAR(row(burst, "width").value.value_or(0), 9.0, 1e-6); // the threshold crosses at the first and the last on-point
}

TEST(Measure, ABurstMustStandItsDbAboveTheOffLevel) {
  std::vector<float> levels(10, -31.5F);
  then(levels, 10, -29.5F);
  then(levels, 10, -31.5F);
  auto const weak = burst_of(levels, {.id = "burst", .fields = {{"db", 3}, {"threshold", -30.0}}});
  EXPECT_FALSE(weak.value.has_value());
  EXPECT_EQ(weak.warnings, std::vector<std::string>{"no burst above the threshold"});
  auto const enough = burst_of(levels, {.id = "burst", .fields = {{"db", 1.5}, {"threshold", -30.0}}});
  EXPECT_NEAR(enough.value.value(), -29.5, 1e-6);
}

TEST(Measure, TheAMFrequencyInterpolatesCrossingsThatFallBetweenThePoints) {
  // A triangle of 1 ± 0.2 V with a period of 40.25 points: each rising crossing sits elsewhere between its two points, and on a
  // straight edge the interpolation is exact.
  constexpr double period = 40.25;
  std::vector<float> levels;
  for(int k = 0; k <= 75; ++k) {
    double const turn = std::fmod((k / period) + 0.5, 1.0);
    double const voltage = 0.8 + (0.8 * (turn < 0.5 ? turn : 1.0 - turn));
    levels.push_back(static_cast<float>(20.0 * std::log10(voltage)));
  }
  auto const out = burst_of(levels, spec_of("am"));
  EXPECT_NEAR(row(out, "frequency").value.value_or(0), 1.0 / period, 1e-6 / period);
  EXPECT_NEAR(row(out, "vmax").value.value_or(0), 20.0 * std::log10(1.2), 0.1);
  EXPECT_NEAR(row(out, "vmin").value.value_or(0), 20.0 * std::log10(0.8), 0.1);
  EXPECT_NEAR(out.value.value(), 20.0, 0.5);
}

} // namespace
