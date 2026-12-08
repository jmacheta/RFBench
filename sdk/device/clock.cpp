// The runner's time sources (doc/device_model.md §8).

#include <utility>

#include "rfbench/device/clock.hpp"

namespace rfbench::device {

std::chrono::steady_clock::time_point SteadyClock::now() const { return std::chrono::steady_clock::now(); }

std::chrono::steady_clock::time_point ManualClock::now() const {
  std::lock_guard lock{mutex_};
  return time_;
}

void ManualClock::advance(std::chrono::nanoseconds step) {
  std::lock_guard lock{mutex_};
  time_ += step;
}

} // namespace rfbench::device
