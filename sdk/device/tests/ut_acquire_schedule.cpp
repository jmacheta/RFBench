#include <chrono>

#include <gtest/gtest.h>

#include "acquire_schedule.hpp"

namespace {

using namespace rfbench::device;
using namespace std::chrono_literals;

TEST(AcquireSchedule, ErrorsDoubleTheWaitUpToTenSecondsAndAReturnStartsOver) {
  AcquireSchedule schedule;
  auto const start = std::chrono::steady_clock::time_point{} + 100s;
  for(auto const wait : {1s, 2s, 4s, 8s, 10s, 10s}) {
    schedule.started();
    schedule.failed(start);
    EXPECT_FALSE(schedule.due(start + wait - 1ms, true));
    EXPECT_TRUE(schedule.due(start + wait, true));
  }
  schedule.returned(start, false);
  EXPECT_FALSE(schedule.due(start + 999ms, true));
  EXPECT_TRUE(schedule.due(start + 1s, true));
}

TEST(AcquireSchedule, APauseIsTakenUpAtOnceAndOwesAnIdleCall) {
  AcquireSchedule schedule;
  auto const start = std::chrono::steady_clock::time_point{} + 100s;
  schedule.started();
  schedule.returned(start, false);
  EXPECT_FALSE(schedule.due(start + 1h, false)); // unwatched and nothing owed
  schedule.started();
  schedule.last_stop = StopReason::pause;
  schedule.returned(start, false);
  EXPECT_TRUE(schedule.due(start, true));
  EXPECT_TRUE(schedule.due(start, false));
}

} // namespace
