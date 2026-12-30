#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "measure_frames.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/measure.hpp"

namespace {

using namespace measure_test;

// 1 kHz points around a 0 dBm carrier at 1 GHz whose L(f) is 1/f^2 from -60 dBc/Hz at 1 kHz; the floor is in dBm per point,
// the factor on the lower sideband.
std::shared_ptr<Frame const> noisy_carrier(double floor_dbm = -300, double lower_factor = 1, std::optional<int> spur = std::nullopt) {
  std::vector<float> levels(4001);
  for(int index = 0; index < 4001; ++index) {
    int const offset = index - 2000;
    double power = 1;
    if(offset != 0) {
      power = (1e-3 / (static_cast<double>(offset) * offset) * (offset < -1 ? lower_factor : 1.0)) + std::pow(10.0, floor_dbm / 10.0);
    }
    levels[static_cast<std::size_t>(index)] = spur == offset ? -40.0F : static_cast<float>(10.0 * std::log10(power));
  }
  return frame(std::move(levels), "dBm", 1, 1e9 - 2e6, 1e9 + 2e6, {{"rbw", 1000.0}, {"detector", "rms"}});
}

/** The offsets and their limits, as the settings' rows. */
rfbench::measure::MeasurementSpec limited_noise(char const *rows) {
  return {.id = "phase_noise", .fields = {{"offsets", nlohmann::json::parse(rows)}}};
}

TEST(Measure, PhaseNoiseReadsAKnownSlopeAndItsJitter) {
  auto const result = measurement_of(noisy_carrier(), spec_of("phase_noise", R"({"int_start":10000,"int_stop":100000})"));
  EXPECT_NEAR(row(result, "carrier").x.value_or(0), 1e9, 1e-3);
  EXPECT_NEAR(row(result, "carrier").value.value_or(-99), 0.0, 1e-5);
  EXPECT_EQ(row(result, "offset1").reason, "below 3 RBW");
  // The window of +-10 % averages 1/f^2 a little high: over 9, 10 and 11 kHz by 0.087 dB, over 90...110 kHz by 0.04 dB.
  EXPECT_NEAR(row(result, "offset2").value.value_or(0), -79.913, 0.02);
  EXPECT_NEAR(row(result, "offset3").value.value_or(0), -99.956, 0.02);
  EXPECT_NEAR(row(result, "offset4").value.value_or(0), -119.956, 0.02);
  EXPECT_NEAR(result.value.value_or(0), -79.913, 0.02);
  EXPECT_EQ(result.warnings, std::vector<std::string>{"no ENBW ratio, using 1"}); // 1 kHz points, 1 kHz RBW
  auto const coarse =
      measurement_of(frame({-90, -90, 0, -90, -90}, "dBm", 1, 0, 8000, {{"rbw", 1000.0}, {"detector", "rms"}}), spec_of("phase_noise"));
  EXPECT_TRUE(std::ranges::contains(coarse.warnings, std::string{"point spacing above RBW: the carrier may read low"}));
  // 2 * (mean of 1/f^2 over the points 10...100 kHz) * 90 kHz = 1.883e-4 rad^2.
  EXPECT_NEAR(row(result, "jitter_deg").value.value_or(0), 0.7863, 0.001);
  EXPECT_NEAR(row(result, "jitter_s").value.value_or(0), 2.184e-12, 0.005e-12);
  EXPECT_EQ(row(result, "jitter_deg").bound, rfbench::measure::Bound::none);
  ASSERT_FALSE(result.curve.empty());
  EXPECT_GE(result.curve.front().x, 3000.0);
  EXPECT_LE(result.curve.back().x, 2e6);
}

TEST(Measure, PhaseNoiseNearTheFloorIsAnUpperBound) {
  auto const result = measurement_of(noisy_carrier(-89), spec_of("phase_noise"));
  EXPECT_EQ(row(result, "offset2").bound, rfbench::measure::Bound::none);
  EXPECT_EQ(row(result, "offset4").bound, rfbench::measure::Bound::max);
}

TEST(Measure, PhaseNoiseTakesBothSidebandsOrTheBetterOne) {
  auto const both = measurement_of(noisy_carrier(-300, 10), spec_of("phase_noise", R"({"offsets":[{"offset":10000},{"offset":3000000}]})"));
  auto const better = measurement_of(noisy_carrier(-300, 10), spec_of("phase_noise", R"({"offsets":[{"offset":10000}],"sides":"better"})"));
  EXPECT_NEAR(row(both, "offset1").value.value_or(0), -79.913 + 7.404, 0.02); // the mean of 1 and 10
  EXPECT_NEAR(row(better, "offset1").value.value_or(0), -79.913, 0.02);
  EXPECT_EQ(row(both, "offset2").reason, "outside span");
}

TEST(Measure, PhaseNoiseUnderItsLimitLinePasses) {
  auto const result = measurement_of(noisy_carrier(), limited_noise(R"([{"offset":1000000,"limit":-110},{"offset":10000,"limit":-70}])"));
  EXPECT_EQ(result.passed, std::optional{true});
  EXPECT_NEAR(row(result, "offset2").margin.value_or(0), -70 + 79.913, 0.02);
  EXPECT_EQ(row(result, "offset2").passed, std::optional{true});
  EXPECT_NEAR(row(result, "worst").value.value_or(0), 9.8, 0.1); // a curve step reads 1/f^2 a little high
  EXPECT_EQ(row(result, "offset2").state, std::optional{rfbench::measure::LineState::pass});
  auto const near = measurement_of(noisy_carrier(), limited_noise(R"([{"offset":10000,"limit":-75}])"));
  EXPECT_EQ(row(near, "offset1").passed, std::optional{true});
  EXPECT_EQ(row(near, "offset1").state, std::optional{rfbench::measure::LineState::close}) << "4.9 dB";
  auto const open = measurement_of(noisy_carrier(), limited_noise(R"([{"offset":10000}])"));
  EXPECT_FALSE(open.passed.has_value());
  EXPECT_EQ(std::ranges::count(open.rows, std::string{"worst"}, &rfbench::measure::Row::id), 0);
  EXPECT_FALSE(row(open, "offset1").limit.has_value());
}

TEST(Measure, PhaseNoiseAboveALimitAtAnOffsetFails) {
  auto const result = measurement_of(noisy_carrier(), limited_noise(R"([{"offset":100000,"limit":-105}])"));
  EXPECT_EQ(result.passed, std::optional{false});
  EXPECT_EQ(row(result, "offset1").passed, std::optional{false});
  EXPECT_NEAR(row(result, "worst").value.value_or(0), -105 + 99.956, 0.02);
  EXPECT_EQ(row(result, "worst").x, std::optional{1e5});
}

TEST(Measure, PhaseNoiseSpurBetweenTheOffsetsFails) {
  auto const result = measurement_of(noisy_carrier(-300, 1, 200), limited_noise(R"([{"offset":10000,"limit":-70},{"offset":1000000,"limit":-110}])"));
  EXPECT_EQ(row(result, "offset1").passed, std::optional{true});
  EXPECT_EQ(row(result, "offset2").passed, std::optional{true});
  EXPECT_EQ(result.passed, std::optional{false});
  EXPECT_LT(row(result, "worst").value.value_or(0), -5);
  EXPECT_NEAR(row(result, "worst").x.value_or(0), 2e5, 2e4);
  // Outside the limited offsets the line does not go on: the spur does not count.
  auto const beside = measurement_of(noisy_carrier(-300, 1, 200), limited_noise(R"([{"offset":10000,"limit":-70},{"offset":100000,"limit":-90}])"));
  EXPECT_EQ(beside.passed, std::optional{true});
}

TEST(Measure, PhaseNoiseUpperBoundPassesUnderItsLimitAndDecidesNothingAbove) {
  auto const under = measurement_of(noisy_carrier(-89), limited_noise(R"([{"offset":1000000,"limit":-100}])"));
  ASSERT_EQ(row(under, "offset1").bound, rfbench::measure::Bound::max);
  EXPECT_EQ(under.passed, std::optional{true});
  auto const above = measurement_of(noisy_carrier(-89), limited_noise(R"([{"offset":1000000,"limit":-130}])"));
  EXPECT_FALSE(above.passed.has_value());
  EXPECT_FALSE(row(above, "offset1").passed.has_value());
  EXPECT_LT(row(above, "offset1").margin.value_or(0), 0);
  // A failure elsewhere beats the undecided offset.
  auto const failing = measurement_of(noisy_carrier(-89), limited_noise(R"([{"offset":10000,"limit":-90},{"offset":1000000,"limit":-130}])"));
  EXPECT_EQ(failing.passed, std::optional{false});
}

TEST(Measure, PhaseNoiseLimitWithoutAValueLeavesNoPass) {
  auto const near = measurement_of(noisy_carrier(), limited_noise(R"([{"offset":1000,"limit":-50},{"offset":10000,"limit":-50}])"));
  EXPECT_EQ(row(near, "offset2").passed, std::optional{true});
  EXPECT_FALSE(near.passed.has_value());
  EXPECT_EQ(row(near, "offset1").limit, std::optional{-50.0});
  auto const far = measurement_of(noisy_carrier(), limited_noise(R"([{"offset":10000},{"offset":3000000,"limit":-100}])"));
  EXPECT_FALSE(far.passed.has_value());
}

} // namespace
