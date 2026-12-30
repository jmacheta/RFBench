#include <utility>

#include "rfbench/device/clock.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::device {

std::chrono::steady_clock::time_point SteadyClock::now() const { return std::chrono::steady_clock::now(); }

std::chrono::steady_clock::time_point ManualClock::now() const {
  std::scoped_lock const lock{mutex};
  return current_time;
}

void ManualClock::advance(std::chrono::nanoseconds step) {
  RFBENCH_ASSERT(step >= std::chrono::nanoseconds{0});
  std::scoped_lock const lock{mutex};
  current_time += step;
}

} // namespace rfbench::device
