// The marker and peak math on hand-made traces.
#include <cmath>
#include <limits>
#include <optional>
#include <vector>

#include <gtest/gtest.h>

#include "analysis_test_support.hpp"
#include "rfbench/markers.hpp"

namespace {

using rfbench::Marker;
using rfbench::MarkerType;
using rfbench::MarkerValue;
using rfbench::Peak;
using rfbench::Result;

constexpr double nan = std::numeric_limits<double>::quiet_NaN();

// A trace of dBm levels from 0 Hz in steps of 1 Hz.
Result trace_of(std::vector<float> levels) { return analysis_test::trace_of(std::move(levels)); }

Marker marker(char const *name, MarkerType type, double frequency_hz = nan) {
  return {.name = name, .type = type, .frequency_hz = frequency_hz, .reference = {}, .after = {}};
}

std::vector<Peak> peaks(Result const &trace, double excursion_db = 6, std::optional<double> threshold = std::nullopt) {
  return rfbench::find_peaks(trace, 100, threshold, excursion_db);
}

TEST(Peaks, FindsLocalMaximaHighestFirst) {
  auto const found = peaks(trace_of({0, 8, 0, 20, 0, 12, 0}));
  ASSERT_EQ(found.size(), 3U);
  EXPECT_EQ(found[0].frequency_hz, 3);
  EXPECT_EQ(found[1].frequency_hz, 5);
  EXPECT_EQ(found[2].frequency_hz, 1);
  EXPECT_EQ(found[0].level, 20);
}

TEST(Peaks, ExcursionRejectsShallowPeaks) {
  Result const trace = trace_of({0, 10, 8, 12, 0});
  EXPECT_EQ(peaks(trace, 6).size(), 1U); // 10 rises only 2 dB above the dip to 8
  EXPECT_EQ(peaks(trace, 2).size(), 2U);
  EXPECT_EQ(peaks(trace, 0).size(), 2U);
}

TEST(Peaks, ThresholdRejectsLowPeaks) {
  Result const trace = trace_of({-90, -50, -90, -70, -90});
  EXPECT_EQ(peaks(trace, 6, -60).size(), 1U);
  EXPECT_EQ(peaks(trace, 6, -70).size(), 2U); // a level equal to the threshold counts
}

TEST(Peaks, CountLimitsTheTable) {
  auto const found = rfbench::find_peaks(trace_of({0, 8, 0, 20, 0, 12, 0}), 2, std::nullopt, 6);
  ASSERT_EQ(found.size(), 2U);
  EXPECT_EQ(found[1].frequency_hz, 5);
}

TEST(Peaks, TheEdgesCanBePeaks) {
  auto const found = peaks(trace_of({30, 0, 0, 0, 20}));
  ASSERT_EQ(found.size(), 2U);
  EXPECT_EQ(found[0].frequency_hz, 0);
  EXPECT_EQ(found[1].frequency_hz, 4);
  auto const rising = peaks(trace_of({0, 3, 6, 9, 12}));
  ASSERT_EQ(rising.size(), 1U);
  EXPECT_EQ(rising[0].frequency_hz, 4);
}

TEST(Peaks, AFlatTraceHasNoPeak) {
  EXPECT_TRUE(peaks(trace_of({-50, -50, -50, -50})).empty());
  EXPECT_TRUE(peaks(trace_of({-50})).empty());
  EXPECT_TRUE(peaks(Result{}).empty());
}

TEST(Peaks, APlateauIsOnePeakAtItsMiddle) {
  auto const found = peaks(trace_of({0, 0, 10, 10, 10, 0, 0}));
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].frequency_hz, 3);
  EXPECT_EQ(peaks(trace_of({0, 10, 10, 0}))[0].frequency_hz, 1); // an even plateau takes its lower middle
}

TEST(Peaks, AHigherNeighbourSetsTheBase) {
  // the 20 dB peak at 1 sits next to a 30 dB one; its base is the dip between them, so it has only 5 dB excursion
  Result const trace = trace_of({0, 20, 15, 30, 0});
  auto const found = peaks(trace);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].frequency_hz, 3);
}

TEST(Peaks, TheBaseIsTheLowestLevelOfASideNotTheNearest) {
  // both slopes fall slowly at first, so only the lowest level on each side shows the 30 dB rise
  auto const found = peaks(trace_of({-100, -60, -52, -50, -52, -60, -100}));
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].frequency_hz, 3);
}

TEST(Peaks, TiesKeepTheLowerFrequencyFirst) {
  auto const found = peaks(trace_of({0, 10, 0, 10, 0}));
  ASSERT_EQ(found.size(), 2U);
  EXPECT_EQ(found[0].frequency_hz, 1);
}

TEST(Peaks, FrequenciesFollowTheSpan) {
  Result trace = trace_of({0, 0, 10, 0, 0});
  trace.spectrum()->start_hz = 100e6;
  trace.spectrum()->stop_hz = 104e6;
  EXPECT_EQ(peaks(trace)[0].frequency_hz, 102e6);
}

TEST(Markers, ValidateRefusesBadLists) {
  constexpr MarkerType peak = MarkerType::peak;
  constexpr MarkerType normal = MarkerType::normal;
  constexpr MarkerType noise = MarkerType::noise;
  constexpr MarkerType next_peak = MarkerType::next_peak;
  EXPECT_TRUE(rfbench::validate({marker("M1", peak), marker("M2", normal, 5)}).has_value());
  EXPECT_FALSE(rfbench::validate({marker("", peak)}).has_value());
  EXPECT_FALSE(rfbench::validate({marker("M1", peak), marker("M1", peak)}).has_value());
  EXPECT_FALSE(rfbench::validate({marker("M1", normal)}).has_value()); // no frequency
  EXPECT_FALSE(rfbench::validate({marker("M1", noise, INFINITY)}).has_value());
  Marker delta = marker("M2", MarkerType::delta, 3);
  EXPECT_FALSE(rfbench::validate({delta}).has_value()); // no reference
  delta.reference = "M1";
  EXPECT_FALSE(rfbench::validate({delta, marker("M1", peak)}).has_value()); // the reference comes later
  EXPECT_TRUE(rfbench::validate({marker("M1", peak), delta}).has_value());
  Marker next = marker("M2", next_peak);
  next.after = "M3";
  EXPECT_FALSE(rfbench::validate({marker("M1", peak), next}).has_value());
  auto const error = rfbench::validate({delta});
  ASSERT_FALSE(error.has_value());
  EXPECT_EQ(error.error().status, RFBENCH_ERROR_INVALID_ARGUMENT);
}

TEST(Markers, NormalReadsTheNearestPoint) {
  Result const trace = trace_of({-80, -70, -60, -50});
  auto const values = rfbench::evaluate({marker("M1", MarkerType::normal, 1.4), marker("M2", MarkerType::normal, 1.6)}, trace, nan);
  EXPECT_EQ(values[0].frequency_hz, 1);
  EXPECT_EQ(values[0].level, -70);
  EXPECT_EQ(values[1].frequency_hz, 2);
  EXPECT_EQ(values[1].level, -60);
}

TEST(Markers, NormalOutsideTheSpanHasNoLevel) {
  Result const trace = trace_of({-80, -70, -60, -50});
  auto const values = rfbench::evaluate({marker("A", MarkerType::normal, -0.4), marker("B", MarkerType::normal, -0.6),
                                         marker("C", MarkerType::normal, 3.4), marker("D", MarkerType::normal, 99)},
                                        trace, nan);
  EXPECT_EQ(values[0].level, -80);
  EXPECT_TRUE(std::isnan(values[1].level));
  EXPECT_EQ(values[1].frequency_hz, -0.6); // what was asked for
  EXPECT_EQ(values[2].level, -50);
  EXPECT_TRUE(std::isnan(values[3].level));
}

TEST(Markers, AnEmptyTraceGivesNoValues) {
  auto const values =
      rfbench::evaluate({marker("M1", MarkerType::peak), marker("M2", MarkerType::normal, 1), marker("M3", MarkerType::noise, 1)}, Result{}, 1);
  for(MarkerValue const &value : values) {
    EXPECT_TRUE(std::isnan(value.level)) << value.name;
  }
}

TEST(Markers, PeakIsTheHighestPointAndFollowsTheTrace) {
  std::vector<Marker> const markers{marker("M1", MarkerType::peak)};
  auto first = rfbench::evaluate(markers, trace_of({-90, -50, -90, -60, -90}), nan);
  EXPECT_EQ(first[0].frequency_hz, 1);
  EXPECT_EQ(first[0].level, -50);
  auto second = rfbench::evaluate(markers, trace_of({-90, -50, -90, -40, -90}), nan);
  EXPECT_EQ(second[0].frequency_hz, 3);
  EXPECT_EQ(rfbench::evaluate(markers, trace_of({-5, -5, -5}), nan)[0].frequency_hz, 0); // a plateau: its lowest frequency
}

TEST(Markers, DeltaIsRelativeToItsReference) {
  Marker delta = marker("M2", MarkerType::delta, 3);
  delta.reference = "M1";
  auto const values = rfbench::evaluate({marker("M1", MarkerType::peak), delta}, trace_of({-90, -50, -90, -60, -90}), nan);
  EXPECT_EQ(values[1].frequency_hz, 3);
  EXPECT_EQ(values[1].level, -60);
  EXPECT_EQ(values[1].delta_hz, 2);
  EXPECT_EQ(values[1].delta_db, -10);
}

TEST(Markers, DeltaHasNoValueWhenItOrItsReferenceIsOutsideTheSpan) {
  Marker delta = marker("M2", MarkerType::delta, 3);
  delta.reference = "M1";
  auto const values = rfbench::evaluate({marker("M1", MarkerType::normal, 50), delta}, trace_of({-90, -50, -90, -60, -90}), nan);
  EXPECT_TRUE(std::isnan(values[1].level));
  EXPECT_TRUE(std::isnan(values[1].delta_db));
  EXPECT_TRUE(std::isnan(values[1].delta_hz));
  Marker outside = marker("M4", MarkerType::delta, 50);
  outside.reference = "M3";
  auto const second = rfbench::evaluate({marker("M3", MarkerType::peak), outside}, trace_of({-90, -50, -90}), nan);
  EXPECT_TRUE(std::isnan(second[1].delta_db));
}

TEST(Markers, NextPeakWalksDownTheTable) {
  Marker second = marker("M2", MarkerType::next_peak);
  second.after = "M1";
  Marker third = marker("M3", MarkerType::next_peak);
  third.after = "M2";
  Marker fourth = marker("M4", MarkerType::next_peak);
  fourth.after = "M3";
  auto const values = rfbench::evaluate({marker("M1", MarkerType::peak), second, third, fourth}, trace_of({-90, -50, -90, -70, -90, -60, -90}), nan);
  EXPECT_EQ(values[0].frequency_hz, 1);
  EXPECT_EQ(values[1].frequency_hz, 5);
  EXPECT_EQ(values[2].frequency_hz, 3);
  EXPECT_TRUE(std::isnan(values[3].level)); // no lower peak
}

TEST(Markers, NextPeakOfEqualPeaksDoesNotGoBack) {
  Marker second = marker("M2", MarkerType::next_peak);
  second.after = "M1";
  Marker third = marker("M3", MarkerType::next_peak);
  third.after = "M2";
  auto const values = rfbench::evaluate({marker("M1", MarkerType::peak), second, third}, trace_of({-90, -50, -90, -50, -90}), nan);
  EXPECT_EQ(values[1].frequency_hz, 3);
  EXPECT_TRUE(std::isnan(values[2].level));
}

TEST(Markers, NextPeakAfterANormalMarkerTakesTheHighestLowerPeak) {
  Marker next = marker("M2", MarkerType::next_peak);
  next.after = "M1";
  auto const values = rfbench::evaluate({marker("M1", MarkerType::normal, 0), next}, trace_of({-65, -90, -50, -90, -70, -90}), nan);
  EXPECT_EQ(values[1].frequency_hz, 4); // the -50 peak is higher than M1's -65
}

TEST(Markers, NoiseDividesTheAveragedPowerByTheEnbw) {
  Result const trace = trace_of({-100, -100, -100, -100, -100, -100, -100});
  auto const values = rfbench::evaluate({marker("N", MarkerType::noise, 3)}, trace, 1000);
  EXPECT_NEAR(values[0].level, -130, 1e-9);
  EXPECT_EQ(values[0].frequency_hz, 3);
}

TEST(Markers, NoiseAveragesPowerNotDecibels) {
  Result const trace = trace_of({-100, -100, -90, -100, -100});
  auto const values = rfbench::evaluate({marker("N", MarkerType::noise, 2)}, trace, 1);
  EXPECT_NEAR(values[0].level, 10 * std::log10((4 * 1e-10 + 1e-9) / 5), 1e-6);
}

TEST(Markers, NoiseAtAnEdgeUsesThePointsThereAre) {
  Result const trace = trace_of({-100, -100, -100, -100});
  EXPECT_NEAR(rfbench::evaluate({marker("N", MarkerType::noise, 0)}, trace, 10)[0].level, -110, 1e-9);
  EXPECT_NEAR(rfbench::evaluate({marker("N", MarkerType::noise, 3)}, trace, 10)[0].level, -110, 1e-9);
}

TEST(Markers, NoiseNeedsAPositiveEnbw) {
  Result const trace = trace_of({-100, -100, -100});
  EXPECT_TRUE(std::isnan(rfbench::evaluate({marker("N", MarkerType::noise, 1)}, trace, nan)[0].level));
  EXPECT_TRUE(std::isnan(rfbench::evaluate({marker("N", MarkerType::noise, 1)}, trace, 0)[0].level));
  EXPECT_TRUE(std::isnan(rfbench::evaluate({marker("N", MarkerType::noise, 99)}, trace, 1)[0].level));
}

TEST(Markers, ValuesAreNeverInfinite) {
  Result const trace = trace_of({-100, -90, -100});
  for(MarkerValue const &value :
      rfbench::evaluate({marker("A", MarkerType::noise, 1), marker("B", MarkerType::peak), marker("C", MarkerType::normal, 1)}, trace, 1e5)) {
    EXPECT_FALSE(std::isinf(value.level)) << value.name;
  }
}

} // namespace
