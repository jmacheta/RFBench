// The runner's time sources (doc/device_model.md §8).

#include <utility>

#include "rfbench/device/clock.hpp"

namespace rfbench::device {

std::chrono::steady_clock::time_point SteadyClock::now() const { return std::chrono::steady_clock::now(); }

std::chrono::steady_clock::time_point ManualClock::now() const {
  std::scoped_lock const lock{mutex};
  return current_time;
}

void ManualClock::advance(std::chrono::nanoseconds step) {
  std::scoped_lock const lock{mutex};
  current_time += step;
}

} // namespace rfbench::device
