// The measurement, limit line and trace math on synthetic traces with known answers.
#include <cmath>
#include <limits>
#include <span>
#include <vector>

#include <gtest/gtest.h>

#include "analysis_test_support.hpp"
#include "rfbench/markers.hpp"
#include "rfbench/measurements.hpp"

namespace {

using rfbench::LimitLine;
using rfbench::Measurement;
using rfbench::MeasurementType;
using rfbench::MeasurementValue;
using rfbench::Result;

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr double enbw_hz = 10.0;

// A trace of dBm levels from 0 Hz in steps of 1 Hz, every point at one level.
Result flat(std::size_t points, float level) { return analysis_test::trace_of(std::vector<float>(points, level)); }

MeasurementValue measure(Measurement const &measurement, Result const &trace) {
  EXPECT_TRUE(rfbench::validate(std::vector{measurement}).has_value());
  return rfbench::evaluate(std::vector{measurement}, trace, enbw_hz).front();
}

TEST(ChannelPower, AFlatNoiseFloorIntegratesToItsDensityTimesTheBandwidth) {
  // -100 dBm in an ENBW of 10 Hz is -110 dBm/Hz, so 200 Hz hold -110 + 23.01 dBm
  MeasurementValue const value =
      measure({.name = "C1", .type = MeasurementType::channel_power, .center_hz = 500, .bandwidth_hz = 200}, flat(1001, -100));
  EXPECT_TRUE(value.error.empty());
  EXPECT_NEAR(value.power, -110 + 10 * std::log10(200.0), 1e-6);
  EXPECT_NEAR(value.density, -110, 1e-6);
  EXPECT_NEAR(value.noise_floor, value.power, 1e-6);
  EXPECT_TRUE(value.is_near_noise_floor);
}

TEST(ChannelPower, IsTheSameWithAnotherPointSpacing) {
  Result coarse = flat(101, -100);
  coarse.spectrum()->stop_hz = 1000; // 10 Hz between points
  EXPECT_NEAR(*rfbench::band_power(coarse, 500, 200, enbw_hz), -110 + 10 * std::log10(200.0), 1e-6);
}

TEST(ChannelPower, ATonesPowerIsTheSumOverItsFilterShape) {
  Result trace = flat(1001, -150);
  for(std::size_t point = 495; point < 505; ++point) {
    analysis_test::level_at(trace, point) = -50; // ten 1 Hz points of an ENBW of 10 Hz: the tone is -50 dBm
  }
  MeasurementValue const value = measure({.name = "C1", .type = MeasurementType::channel_power, .center_hz = 500, .bandwidth_hz = 100}, trace);
  EXPECT_NEAR(value.power, -50, 0.05); // 101 points stand for 100 Hz
  EXPECT_FALSE(value.is_near_noise_floor);
}

TEST(ChannelPower, FailsWithTheReasonWhenTheBandLeavesTheTraceOrTheEnbwIsUnknown) {
  Result const trace = flat(1001, -100);
  EXPECT_FALSE(rfbench::band_power(trace, 950, 200, enbw_hz).has_value());
  EXPECT_FALSE(rfbench::band_power(trace, 500, 200, nan).has_value());
  EXPECT_TRUE(rfbench::band_power(trace, 900, 200, enbw_hz).has_value()); // up to the last point and half a step beyond
  MeasurementValue const value = measure({.name = "C1", .type = MeasurementType::channel_power, .center_hz = 950, .bandwidth_hz = 200}, trace);
  EXPECT_EQ(value.error, "the band leaves the trace's span");
  EXPECT_TRUE(std::isnan(value.power));
}

TEST(Obw, ARectangularSignalOccupiesItsWidth) {
  Result trace = flat(1001, -200);
  for(std::size_t point = 400; point <= 600; ++point) {
    analysis_test::level_at(trace, point) = 0; // 201 points of 1 Hz each, from 399.5 to 600.5 Hz
  }
  MeasurementValue const value = measure({.name = "O1", .type = MeasurementType::obw, .x_db = 3}, trace);
  EXPECT_NEAR(value.bandwidth_hz, 0.99 * 201, 1e-6);
  EXPECT_NEAR((value.start_hz + value.stop_hz) / 2, 500, 1e-9);
  EXPECT_NEAR(value.power, 10 * std::log10(201 / enbw_hz), 1e-6);
  EXPECT_NEAR(value.x_db_start_hz, 399.985, 1e-9); // 3 dB of 200 between -200 and 0
  EXPECT_NEAR(value.x_db_stop_hz, 600.015, 1e-9);
  EXPECT_NEAR(value.x_db_bandwidth_hz, 200.03, 1e-9);
}

TEST(Obw, MeasuresTheGivenBandOnly) {
  Result trace = flat(1001, -200);
  for(std::size_t point = 100; point <= 120; ++point) {
    analysis_test::level_at(trace, point) = 0;
  }
  for(std::size_t point = 700; point <= 800; ++point) {
    analysis_test::level_at(trace, point) = 0;
  }
  MeasurementValue const value = measure({.name = "O1", .type = MeasurementType::obw, .center_hz = 750, .bandwidth_hz = 200, .percent = 50}, trace);
  EXPECT_NEAR(value.bandwidth_hz, 0.5 * 101, 1e-6);
  EXPECT_NEAR((value.start_hz + value.stop_hz) / 2, 750, 1e-9);
  EXPECT_TRUE(std::isnan(value.x_db_bandwidth_hz)); // not asked for
}

TEST(Obw, HasNoXDbBandwidthWhenTheLevelNeverFallsThatFar) {
  MeasurementValue const value = measure({.name = "O1", .type = MeasurementType::obw, .x_db = 3}, flat(101, -100));
  EXPECT_TRUE(std::isnan(value.x_db_bandwidth_hz));
  EXPECT_NEAR(value.bandwidth_hz, 0.99 * 101, 1e-6);
}

TEST(Snr, ATonesLevelOverTheNoiseInOneEnbw) {
  Result trace = flat(1001, -100);
  analysis_test::level_at(trace, 500) = -40;
  MeasurementValue const value = measure({.name = "S1", .type = MeasurementType::snr, .noise_hz = 800}, trace);
  EXPECT_EQ(value.signal_hz, 500); // the peak
  EXPECT_EQ(value.signal, -40);
  EXPECT_NEAR(value.noise, -100, 1e-6);
  EXPECT_NEAR(value.snr_db, 60, 1e-6);
}

TEST(Snr, ASignalBandOverTheNoiseInTheSameBandwidth) {
  Result trace = flat(1001, -100);
  for(std::size_t point = 495; point < 505; ++point) {
    analysis_test::level_at(trace, point) = -50; // a -50 dBm tone over -110 dBm/Hz
  }
  MeasurementValue const value = measure({.name = "S1", .type = MeasurementType::snr, .center_hz = 500, .bandwidth_hz = 100, .noise_hz = 200}, trace);
  EXPECT_NEAR(value.noise, -90, 1e-6);
  EXPECT_NEAR(value.snr_db, 40, 0.05);
  MeasurementValue const narrow =
      measure({.name = "S1", .type = MeasurementType::snr, .center_hz = 500, .bandwidth_hz = 100, .noise_hz = 200, .noise_bandwidth_hz = 1}, trace);
  EXPECT_NEAR(narrow.snr_db, 60, 0.05); // the noise in 1 Hz
}

TEST(Measurements, ValidateRefusesMissingAndBadParameters) {
  auto const refuses = [](Measurement const &measurement) { return !rfbench::validate(std::vector{measurement}).has_value(); };
  EXPECT_TRUE(refuses({.name = "", .type = MeasurementType::obw}));
  EXPECT_TRUE(refuses({.name = "C1", .type = MeasurementType::channel_power, .center_hz = 500}));
  EXPECT_TRUE(refuses({.name = "C1", .type = MeasurementType::channel_power, .center_hz = 500, .bandwidth_hz = -1}));
  EXPECT_TRUE(refuses({.name = "O1", .type = MeasurementType::obw, .center_hz = 500}));
  EXPECT_TRUE(refuses({.name = "O1", .type = MeasurementType::obw, .percent = 100}));
  EXPECT_TRUE(refuses({.name = "O1", .type = MeasurementType::obw, .x_db = 0}));
  EXPECT_TRUE(refuses({.name = "S1", .type = MeasurementType::snr}));
  EXPECT_FALSE(refuses({.name = "S1", .type = MeasurementType::snr, .noise_hz = 1}));
  EXPECT_FALSE(rfbench::validate(std::vector<Measurement>{{.name = "A", .type = MeasurementType::obw}, {.name = "A", .type = MeasurementType::obw}})
                   .has_value());
}

TEST(Limits, AnUpperLineFailsWhereTheTraceRisesAboveIt) {
  Result trace = flat(11, -80);
  analysis_test::level_at(trace, 4) = -50;
  analysis_test::level_at(trace, 5) = -45;
  analysis_test::level_at(trace, 8) = -55;
  // -60 dBm from 0 to 10 Hz, rising to -40 dBm at 10 Hz: -52 at 8 Hz
  LimitLine const line{.name = "L1",
                       .is_upper = true,
                       .points = {{.frequency_hz = 0, .level = -60}, {.frequency_hz = 5, .level = -60}, {.frequency_hz = 10, .level = -40}}};
  ASSERT_TRUE(rfbench::validate(std::vector{line}).has_value());
  rfbench::LimitValue const value = rfbench::evaluate(std::vector{line}, trace).front();
  EXPECT_FALSE(value.is_pass);
  EXPECT_EQ(value.failed_points, 2U);
  EXPECT_NEAR(value.margin_db, -15, 1e-9);
  EXPECT_EQ(value.margin_hz, 5);
  ASSERT_EQ(value.failures.size(), 1U);
  EXPECT_EQ(value.failures[0].start_hz, 4);
  EXPECT_EQ(value.failures[0].stop_hz, 5);
}

TEST(Limits, ALowerLineTestsOnlyItsFrequenciesAndAStepTakesTheStricterLevel) {
  Result trace = flat(11, -50);
  analysis_test::level_at(trace, 0) = -90; // outside the line
  analysis_test::level_at(trace, 6) = -65;
  LimitLine const line{.name = "L1",
                       .is_upper = false,
                       .points = {{.frequency_hz = 2, .level = -70},
                                  {.frequency_hz = 6, .level = -70},
                                  {.frequency_hz = 6, .level = -60},
                                  {.frequency_hz = 9, .level = -60}}};
  rfbench::LimitValue const value = rfbench::evaluate(std::vector{line}, trace).front();
  EXPECT_FALSE(value.is_pass); // -65 is below the -60 of the step at 6 Hz
  EXPECT_EQ(value.failed_points, 1U);
  EXPECT_NEAR(value.margin_db, -5, 1e-9);
  analysis_test::level_at(trace, 6) = -50;
  rfbench::LimitValue const passing = rfbench::evaluate(std::vector{line}, trace).front();
  EXPECT_TRUE(passing.is_pass);
  EXPECT_NEAR(passing.margin_db, 10, 1e-9);
  EXPECT_TRUE(passing.failures.empty());
}

TEST(Limits, ValidateRefusesFewPointsAndFallingFrequencies) {
  EXPECT_FALSE(rfbench::validate(std::vector{LimitLine{.name = "L1", .is_upper = true, .points = {{.frequency_hz = 0, .level = 0}}}}).has_value());
  EXPECT_FALSE(rfbench::validate(std::vector{LimitLine{
                                     .name = "L1", .is_upper = true, .points = {{.frequency_hz = 5, .level = 0}, {.frequency_hz = 1, .level = 0}}}})
                   .has_value());
  EXPECT_FALSE(rfbench::validate(
                   std::vector{LimitLine{.name = "", .is_upper = true, .points = {{.frequency_hz = 0, .level = 0}, {.frequency_hz = 1, .level = 0}}}})
                   .has_value());
}

TEST(TraceMath, SubtractsAReferenceInDbAndAddsAnOffset) {
  Result trace = flat(5, -40);
  analysis_test::level_at(trace, 2) = -20;
  Result const reference = flat(5, -50);
  std::optional<Result> const difference = rfbench::apply_math(trace, &reference, 3);
  ASSERT_TRUE(difference.has_value());
  EXPECT_EQ(std::vector<float>(difference->levels().begin(), difference->levels().end()), (std::vector<float>{13, 13, 33, 13, 13}));
  EXPECT_EQ(rfbench::apply_math(trace, nullptr, -10)->levels()[2], -30);
  EXPECT_FALSE(rfbench::apply_math(flat(6, -40), &reference, 0).has_value()); // other points
  Result shifted = flat(5, -40);
  shifted.spectrum()->start_hz = 1;
  shifted.spectrum()->stop_hz = 5;
  EXPECT_FALSE(rfbench::apply_math(shifted, &reference, 0).has_value()); // other frequencies
}

TEST(TraceMath, AutoPeakNegativePeaksAreSubtractedTheSameWay) {
  Result const trace = analysis_test::auto_peak_of({-40, -40, -20, -40, -40}, {-60, -60, -30, -60, -60});
  Result const reference = analysis_test::auto_peak_of({-50, -50, -50, -50, -50}, {-70, -70, -70, -70, -70});
  auto const difference = rfbench::apply_math(trace, &reference, 3);
  ASSERT_TRUE(difference.has_value());
  auto const to_vector = [](std::span<float const> values) { return std::vector<float>(values.begin(), values.end()); };
  EXPECT_EQ(to_vector(difference->levels()), (std::vector<float>{13, 13, 33, 13, 13}));
  EXPECT_EQ(to_vector(difference->negative_levels()), (std::vector<float>{13, 13, 43, 13, 13}));
}

TEST(TraceMath, AgainstAPeaksOnlyReferenceTheNegativePeaksFallAway) {
  Result const trace = analysis_test::auto_peak_of({-40, -40, -20, -40, -40}, {-60, -60, -30, -60, -60});
  Result const reference = flat(5, -50);
  auto const difference = rfbench::apply_math(trace, &reference, 0);
  ASSERT_TRUE(difference.has_value());
  EXPECT_TRUE(difference->negative_levels().empty());
  EXPECT_EQ(difference->levels()[2], 30.0F);
}

TEST(BandPowerMarker, ReadsTheChannelPowerOfItsSpan) {
  std::vector<rfbench::Marker> const markers{
      {.name = "B1", .type = rfbench::MarkerType::band_power, .frequency_hz = 500, .span_hz = 200, .reference = {}, .after = {}}};
  ASSERT_TRUE(rfbench::validate(markers).has_value());
  std::vector<rfbench::MarkerValue> const values = rfbench::evaluate(markers, flat(1001, -100), enbw_hz);
  EXPECT_EQ(values[0].frequency_hz, 500);
  EXPECT_NEAR(values[0].level, -110 + 10 * std::log10(200.0), 1e-6);
  EXPECT_TRUE(std::isnan(rfbench::evaluate(markers, flat(1001, -100), nan)[0].level));
  std::vector<rfbench::Marker> const no_span{
      {.name = "B1", .type = rfbench::MarkerType::band_power, .frequency_hz = 500, .reference = {}, .after = {}}};
  EXPECT_FALSE(rfbench::validate(no_span).has_value());
}

} // namespace
