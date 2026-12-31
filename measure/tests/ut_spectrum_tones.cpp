#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "measure_frames.hpp"

#include "rfbench/measure/measure.hpp"

namespace {

using namespace measure_test;

TEST(Measure, TheHarmonicsReadThePeaksAndGiveTheThd) {
  // The fundamental at x = 10 (−20 dBm), the harmonics at −30, −40, −100 and −100 dBm: the THD of 10⁻¹ + 10⁻² + 2·10⁻⁸ is
  // 33.166 % or −9.586 dB.
  std::vector<float> levels(51, -100.0F);
  levels[10] = -20.0F;
  levels[20] = -30.0F;
  levels[30] = -40.0F;
  Processor processor{measured_settings(spec_of("harmonics"))};
  auto const result = processor.process(measured(levels, 0, 50), schema(), 1);
  ASSERT_TRUE(result.has_value());
  auto const &measurement = *result->measurement;
  EXPECT_NEAR(row(measurement, "f0").x.value_or(0), 10.0, 1e-9);
  ASSERT_TRUE(measurement.value.has_value());
  EXPECT_NEAR(*measurement.value, -20.0, 1e-5);
  EXPECT_NEAR(row(measurement, "h2").x.value_or(0), 20.0, 1e-9);
  EXPECT_NEAR(row(measurement, "h2").value.value_or(0), -10.0, 1e-9);
  EXPECT_NEAR(row(measurement, "h3").value.value_or(0), -20.0, 1e-9);
  EXPECT_NEAR(row(measurement, "h4").value.value_or(0), -80.0, 1e-9);
  EXPECT_NEAR(row(measurement, "h5").value.value_or(0), -80.0, 1e-9);
  EXPECT_TRUE(row(measurement, "h2").reason.empty());
  ASSERT_TRUE(row(*result->measurement, "thd_percent").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "thd_percent").value, 100.0 * std::sqrt(0.1 + 0.01 + 2e-8), 1e-2);
  ASSERT_TRUE(row(*result->measurement, "thd_db").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "thd_db").value, 10.0 * std::log10(0.1 + 0.01 + 2e-8), 1e-3);
}

TEST(Measure, TheLineAtZeroHertzIsNoSignal) {
  std::vector<float> levels(51, -100.0F);
  levels[0] = 12.7F;
  levels[1] = 12.8F; // noise on its top
  levels[2] = -40.0F;
  levels[10] = -50.0F;
  levels[20] = -60.0F;
  auto settings = measured_settings(spec_of("harmonics"));
  settings.markers = {marker("m1", MarkerKind::peak)};
  Processor harmonics{settings};
  auto const found = harmonics.process(measured(levels, 0, 50), schema(), 1);
  ASSERT_TRUE(found.has_value() && found->measurement.has_value() && found->markers.size() == 1);
  EXPECT_EQ(row(*found->measurement, "f0").x, 10.0);
  EXPECT_EQ(found->markers.front().x, 10.0);
  Processor table{measured_settings(spec_of("peak_table"))};
  auto const peaks = table.process(measured(levels, 0, 50), schema(), 1);
  ASSERT_TRUE(peaks.has_value() && peaks->measurement.has_value());
  EXPECT_EQ(row(*peaks->measurement, "p1").x, 10.0);
  EXPECT_EQ(row(*peaks->measurement, "p2").x, 20.0);

  auto const above = harmonics.process(measured(levels, 5, 55), schema(), 1); // the sweep does not start at 0 Hz
  ASSERT_TRUE(above.has_value() && above->markers.size() == 1);
  EXPECT_LT(above->markers.front().x, 7.0);
}

TEST(Measure, AnUnevenNoiseFloorHoldsNoTones) {
  constexpr int points = 400;
  std::vector<float> levels;
  levels.reserve(points);
  for(int index = 0; index < points; ++index) { // an averaged floor that rises towards its end, as on a tinySA
    levels.push_back(-90.0F + (index % 3 == 0 ? 0.4F : 0.0F) + (index > 380 ? 4.0F : 0.0F) + (index == 390 || index == 395 ? 1.0F : 0.0F));
  }
  for(auto const &[id, why] : {std::pair{"harmonics", "no signal above the noise"}, std::pair{"toi", "no two tones above the noise"}}) {
    Processor processor{measured_settings(spec_of(id))};
    auto const result = processor.process(measured(levels, 100, 499), schema(), 1);
    ASSERT_TRUE(result.has_value() && result->measurement.has_value());
    EXPECT_FALSE(result->measurement->value.has_value()) << id;
    EXPECT_EQ(result->measurement->reason, why);
  }
}

TEST(Measure, AHarmonicOutsideTheSpanIsReportedAndNotGuessed) {
  // With the span to x = 25 the harmonics at 30, 40 and 50 lie outside it: the THD sums the one harmonic in the span.
  std::vector<float> levels(26, -100.0F);
  levels[10] = -20.0F;
  levels[20] = -30.0F;
  Processor processor{measured_settings(spec_of("harmonics"))};
  auto const result = processor.process(measured(levels, 0, 25), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(row(*result->measurement, "h3").reason, "outside span");
  EXPECT_FALSE(row(*result->measurement, "h3").x.has_value());
  EXPECT_FALSE(row(*result->measurement, "h3").value.has_value());
  ASSERT_TRUE(row(*result->measurement, "thd_percent").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "thd_percent").value, 100.0 * std::sqrt(0.1), 1e-3);
}

TEST(Measure, NoHarmonicInTheSpanCarriesTheWarning) {
  // The fundamental at x = 40 over the span to 50: the harmonics 2…5 sit at 80…200, all outside it.
  std::vector<float> levels(51, -100.0F);
  levels[40] = -20.0F;
  Processor processor{measured_settings(spec_of("harmonics", R"({"fundamental":40,"count":5})"))};
  auto const result = processor.process(measured(levels, 0, 50), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -20.0, 1e-5);
  for(auto const *const id : {"h2", "h3", "h4", "h5"}) {
    EXPECT_EQ(row(*result->measurement, id).reason, "outside span") << id;
  }
  EXPECT_FALSE(row(*result->measurement, "thd_percent").value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no harmonics in the span"});
}

TEST(Measure, AGivenFundamentalOutsideTheSpanCarriesNoValue) {
  // The fundamental at x = 40 lies outside the span to 25.
  Processor processor{measured_settings(spec_of("harmonics", R"({"fundamental":40})"))};
  auto const result = processor.process(measured(std::vector<float>(26, -100.0F), 0, 25), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_NEAR(row(*result->measurement, "f0").x.value_or(0), 40.0, 1e-9);
  EXPECT_EQ(row(*result->measurement, "h2").reason, "the fundamental is outside span");
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"the fundamental is outside span"});
}

TEST(Measure, AtOiFindsTheTwoHighestTonesAndTheProducts) {
  // Tones at x = 110 (−20 dBm) and 120 (−25 dBm), products at 100 (−50) and 130 (−45): the lower TOI is −20 + (−25 + 50)/2 = −7.5 dBm,
  // the upper −25 + (−20 + 45)/2 = −12.5 dBm, the value their mean.
  std::vector<float> levels(31, -100.0F);
  levels[0] = -50.0F;
  levels[10] = -20.0F;
  levels[20] = -25.0F;
  levels[30] = -45.0F;
  Processor processor{measured_settings(spec_of("toi"))};
  auto const result = processor.process(measured(levels, 100, 130), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(row(*result->measurement, "tone1").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "tone1").x, 110.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "tone1").value, -20.0, 1e-5);
  EXPECT_NEAR(*row(*result->measurement, "tone2").x, 120.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "tone2").value, -25.0, 1e-5);
  ASSERT_TRUE(row(*result->measurement, "im3_lower").x.has_value());
  EXPECT_NEAR(*row(*result->measurement, "im3_lower").x, 100.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "im3_lower").value, -50.0, 1e-5);
  ASSERT_TRUE(row(*result->measurement, "toi_lower").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "toi_lower").value, -7.5, 1e-3);
  ASSERT_TRUE(row(*result->measurement, "toi_upper").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "toi_upper").value, -12.5, 1e-3);
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -10.0, 1e-3);
}

TEST(Measure, AGivenTonesReadTheProductsAtTwiceMinusThemselves) {
  // Tones at 120 and 140: the products are searched at 100 and 160, and the sides follow the tone on their own frequency.
  std::vector<float> levels(101, -100.0F);
  levels[0] = -50.0F;
  levels[20] = -20.0F;
  levels[40] = -25.0F;
  levels[60] = -45.0F;
  Processor processor{measured_settings(spec_of("toi", R"({"tone1":120,"tone2":140})"))};
  auto const result = processor.process(measured(levels, 100, 200), schema(), 1);
  ASSERT_TRUE(result.has_value());
  ASSERT_TRUE(row(*result->measurement, "tone1").value.has_value());
  EXPECT_NEAR(*row(*result->measurement, "tone1").x, 120.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "tone2").x, 140.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "im3_lower").x, 100.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "toi_lower").value, -7.5, 1e-3);
  EXPECT_NEAR(*row(*result->measurement, "im3_upper").x, 160.0, 1e-9);
  EXPECT_NEAR(*row(*result->measurement, "toi_upper").value, -12.5, 1e-3);
  EXPECT_NEAR(*result->measurement->value, -10.0, 1e-3);
}

TEST(Measure, AtOiWithBothProductsOutsideTheSpanCarriesNoValue) {
  // Tones at 10 and 90 over the span to 100 put both products, −70 and 170, outside it.
  std::vector<float> levels(101, -100.0F);
  levels[10] = -20.0F;
  levels[90] = -25.0F;
  Processor processor{measured_settings(spec_of("toi", R"({"tone1":10,"tone2":90})"))};
  auto const result = processor.process(measured(levels, 0, 100), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(row(*result->measurement, "im3_lower").reason, "outside span");
  EXPECT_EQ(row(*result->measurement, "im3_upper").reason, "outside span");
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"both IM3 products are outside span"});
}

TEST(Measure, AToneOutsideTheSpanCarriesNoValue) {
  // The tone at 150 lies outside the span to 100.
  Processor processor{measured_settings(spec_of("toi", R"({"tone1":150,"tone2":20})"))};
  auto const result = processor.process(measured(std::vector<float>(101, -20.0F), 0, 100), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"the tone at 150 is outside span"});
}

TEST(Measure, AtOiOnAChannelWithFewerThanTwoPeaksCarriesNoValue) {
  std::vector<float> levels(5, -100.0F);
  levels[1] = -10.0F;
  Processor processor{measured_settings(spec_of("toi"))};
  auto const result = processor.process(measured(levels, 0, 4), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"fewer than two peaks"});
}

TEST(Measure, APeakTableListsTheHighestPeaksByTheExcursion) {
  // Three peaks at −10, −20 and −30 dBm; the table keeps the two highest, at the runs' middles.
  Processor processor{measured_settings(spec_of("peak_table", R"({"peaks":2})"))};
  auto const result = processor.process(measured({-100.0F, -10.0F, -10.0F, -100.0F, -20.0F, -20.0F, -100.0F, -30.0F, -100.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_NEAR(row(*result->measurement, "p1").x.value_or(0), 1.0, 1e-9);
  EXPECT_NEAR(row(*result->measurement, "p1").value.value_or(0), -10.0, 1e-5);
  EXPECT_NEAR(row(*result->measurement, "p2").x.value_or(0), 4.0, 1e-9);
  EXPECT_NEAR(row(*result->measurement, "p2").value.value_or(0), -20.0, 1e-5);
  EXPECT_EQ(result->measurement->art.marks.size(), 2U);
  ASSERT_TRUE(result->measurement->value.has_value());
  EXPECT_NEAR(*result->measurement->value, -10.0, 1e-5);
}

TEST(Measure, APeakTableThresholdLeavesThePeaksAtOrAboveIt) {
  // The −15 dBm threshold leaves the −10 dBm peak alone.
  Processor processor{measured_settings(spec_of("peak_table", R"({"threshold":-15})"))};
  auto const result = processor.process(measured({-100.0F, -10.0F, -10.0F, -100.0F, -20.0F, -20.0F, -100.0F, -30.0F, -100.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->measurement->art.marks.size(), 1U);
  EXPECT_NEAR(row(*result->measurement, "p1").x.value_or(0), 1.0, 1e-9);
  EXPECT_NEAR(row(*result->measurement, "p1").value.value_or(0), -10.0, 1e-5);
}

TEST(Measure, AThresholdAboveEveryPeakCarriesTheWarning) {
  // Nothing reaches the 0 dBm threshold.
  Processor processor{measured_settings(spec_of("peak_table", R"({"peaks":2,"threshold":0.0})"))};
  auto const result = processor.process(measured({-100.0F, -10.0F, -10.0F, -100.0F, -20.0F, -20.0F, -100.0F, -30.0F, -100.0F}), schema(), 1);
  ASSERT_TRUE(result.has_value());
  EXPECT_FALSE(result->measurement->value.has_value());
  EXPECT_TRUE(result->measurement->art.marks.empty());
  EXPECT_EQ(result->measurement->warnings, std::vector<std::string>{"no peaks above the threshold"});
}

TEST(Measure, AHarmonicIsSearchedUpToTheWindowsEdge) {
  Processor processor{measured_settings({.id = "harmonics", .fields = {{"fundamental", 100}, {"count", 2}, {"window", 10}}})};
  auto const input = std::make_shared<Frame>(*points_frame({100, 190, 200, 210, 300}, {0, -60, -50, -20, -60}));
  input->provenance = {{"rbw", 1000.0}};
  auto const out = processor.process(input, schema(), 1).value().measurement.value();
  EXPECT_DOUBLE_EQ(row(out, "h2").x.value_or(0), 210.0);
  EXPECT_NEAR(row(out, "h2").value.value_or(0), -20.0, 1e-6);
}

TEST(Measure, ATraceWithExactlyTwoPeaksGivesBothTones) {
  Processor processor{measured_settings(spec_of("toi"))};
  auto const out = processor.process(measured({-60, -10, -60, -10, -60}), schema(), 1).value().measurement.value();
  EXPECT_DOUBLE_EQ(row(out, "tone1").x.value_or(0), 1.0);
  EXPECT_DOUBLE_EQ(row(out, "tone2").x.value_or(0), 3.0);
}

TEST(Measure, AToiOfUnequalTonesIsTheSameOnBothSides) {
  // An intercept of +10 dBm: 2·(−10) − 16 − 2·10 = −56 dBm below the tones, 2·(−16) − 10 − 2·10 = −62 dBm above them.
  auto const toi = measurement_of(mask_trace({{40, -10.0F}, {60, -16.0F}, {20, -56.0F}, {80, -62.0F}}), spec_of("toi"));
  EXPECT_NEAR(row(toi, "toi_lower").value.value_or(0), 10.0, 1e-3);
  EXPECT_NEAR(row(toi, "toi_upper").value.value_or(0), 10.0, 1e-3);
  EXPECT_NEAR(toi.value.value_or(0), 10.0, 1e-3);
}

TEST(Measure, AToiDoesNotTakeARippleOnAToneForTheOtherTone) {
  // The tone at 40 Hz reads -10, -10.2, -10.1 dBm; the second tone is the -14 dBm at 60 Hz.
  auto const result = measurement_of(mask_trace({{40, -10.0F}, {41, -10.2F}, {42, -10.1F}, {60, -14.0F}}), spec_of("toi"));
  EXPECT_NEAR(row(result, "tone1").x.value_or(0), 40.0, 1e-9);
  EXPECT_NEAR(row(result, "tone2").x.value_or(0), 60.0, 1e-9);
}

TEST(Measure, AHarmonicAndAnIm3ProductAreSearchedAsFarAsTheirToneIsKnown) {
  // 3 MHz points: a 101.4 MHz carrier reads at 102, its 5th harmonic (507) is 3 MHz below 5 · 102.
  std::vector<float> levels(201, -90.0F);
  levels[34] = -10.0F;
  levels[169] = -40.0F;
  auto const harmonics = measurement_of(frame(levels, "dBm", 1, 0, 600e6, {{"rbw", 3e6}, {"detector", "rms"}}), spec_of("harmonics"));
  EXPECT_NEAR(row(harmonics, "h5").x.value_or(0), 507e6, 1);
  EXPECT_NEAR(row(harmonics, "h5").value.value_or(0), -30.0, 1e-5);
  // Tones at 40 and 60 Hz: the lower product is expected at 20 Hz and stands one point beside it.
  auto const toi = measurement_of(mask_trace({{40, -10.0F}, {60, -10.0F}, {21, -40.0F}}), spec_of("toi"));
  EXPECT_NEAR(row(toi, "im3_lower").x.value_or(0), 21.0, 1e-9);
}

TEST(Measure, AHarmonicInNoiseOfOneLevelIsReadAtItsOwnFrequency) {
  // 10 Hz points, the fundamental at 200 Hz: H3 is searched 15 Hz around 600 Hz, where every point reads -100 dBm.
  std::vector<float> levels(101, -100.0F);
  levels[20] = -50.0F;
  auto const result = measurement_of(frame(levels, "dBm", 1, 0, 1000, {{"rbw", 10.0}}), spec_of("harmonics", R"({"count":3})"));
  EXPECT_NEAR(row(result, "h3").x.value_or(0), 600.0, 1e-9);
}

} // namespace
