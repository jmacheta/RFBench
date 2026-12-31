#include <limits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "frame_check.hpp"

namespace {

using namespace rfbench::device;
using namespace std::chrono_literals;

TEST(FrameCheck, AFrameMustFitItsAxesAndItsStream) {
  Schema schema;
  schema.streams.push_back(Stream{.id = "a", .channels = {"one", "two"}});
  Frame good;
  good.stream = "a";
  good.x = Axis{.points = Grid{.start = 0, .stop = 1, .count = 2}, .unit = "s"};
  good.channels = {Channel{.id = "one", .unit = "", .data = std::vector<float>(2)}, Channel{.id = "two", .unit = "", .data = std::vector<float>(2)}};
  EXPECT_EQ(shape_breach_of(good), "");
  EXPECT_EQ(breach_of(good, schema), "");

  Frame frame = good;
  frame.channels[1].data = std::vector<float>(1);
  EXPECT_NE(shape_breach_of(frame), "");

  frame = good;
  frame.y = Axis{.points = std::vector<double>{1, 2, 3}, .unit = "s"};
  EXPECT_NE(shape_breach_of(frame), "");
  frame.channels[0].data = std::vector<float>(6);
  frame.channels[1].data = std::vector<float>(6);
  EXPECT_EQ(shape_breach_of(frame), "");

  auto const nan = std::numeric_limits<double>::quiet_NaN();
  frame.y->points = std::vector<double>{1, nan, 3};
  EXPECT_NE(shape_breach_of(frame), "");
  frame = good;
  frame.x.points = Grid{.start = 0, .stop = nan, .count = 2};
  EXPECT_NE(shape_breach_of(frame), "");

  frame = good;
  frame.channels[0].id = "three";
  EXPECT_NE(breach_of(frame, schema), "");
  frame = good;
  std::swap(frame.channels[0], frame.channels[1]);
  EXPECT_NE(breach_of(frame, schema), "");
  frame = good;
  frame.stream = "b";
  EXPECT_NE(breach_of(frame, schema), "");
}

} // namespace
