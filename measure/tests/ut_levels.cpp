#include <cmath>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/measure/levels.hpp"

namespace rfbench::measure {
namespace {

constexpr double none = -std::numeric_limits<double>::infinity();

TEST(LevelUnit, GoesToDbmAndBack) {
  EXPECT_NEAR(LevelUnit::of("dBµV")->dbm(106.99), 0, 1e-9);
  EXPECT_NEAR(LevelUnit::of("dBmV")->value(0), 46.99, 1e-9);
  EXPECT_NEAR(LevelUnit::of("W")->dbm(1), 30, 1e-9);
  EXPECT_NEAR(LevelUnit::of("V")->value(30), std::sqrt(50.0), 1e-3);
  EXPECT_FALSE(LevelUnit::of("dBFS").has_value());
}

TEST(Signals, ArePeaksClearOfTheMedianTheHighestFirst) {
  auto const out = signals_in({-90, -40, -90, -20, -20, -20, -91, -80, -90, none}, 15);
  EXPECT_EQ(out.floor, -80);
  EXPECT_EQ(out.points, (std::vector<std::size_t>{4, 1}));
}

TEST(Signals, AStepOfARisingSlopeIsNone) {
  EXPECT_EQ(signals_in({-90, -90, -90, -90, -50, -50, -30, -90, -90}, 15).points, std::vector<std::size_t>{6});
}

TEST(Signals, NoLevelsNoSignals) { EXPECT_TRUE(signals_in({}, 15).points.empty()); }

} // namespace
} // namespace rfbench::measure
