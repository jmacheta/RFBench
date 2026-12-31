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
TEST(Look, ReadsALevelWithinTwoPointsAndTheWidthAroundAPeak) {
  device::Frame frame;
  frame.x = device::Axis{.points = device::Grid{.start = 0, .stop = 8, .count = 9}, .unit = "Hz"};
  frame.channels.push_back(device::Channel{.id = "a", .unit = "dBm", .data = std::vector<float>{-90, -90, -90, -45, -40, -45, -90, -90, -90}});
  auto const look = look_at(frame);
  ASSERT_TRUE(look.has_value());
  ASSERT_EQ(look->peaks.size(), 1U);
  EXPECT_EQ(look->peaks.front().x, 4);
  EXPECT_EQ(look->level_at(6), -40);
  EXPECT_EQ(look->level_at(7), -45);
  EXPECT_EQ(look->level_at(20), -90) << "the floor where there is no point";
  EXPECT_EQ(look->width_at(look->peaks.front()), 3);
  frame.channels.front().unit = "V";
  EXPECT_FALSE(look_at(frame).has_value());
}

} // namespace rfbench::measure
