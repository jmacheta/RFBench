#ifndef RFBENCH_DEVICE_ACQUIRE_SCHEDULE_HPP
#define RFBENCH_DEVICE_ACQUIRE_SCHEDULE_HPP

#include <algorithm>
#include <chrono>
#include <optional>

#include "rfbench/device/device.hpp"

namespace rfbench::device {

// When the runner calls acquire next. The owner guards it.
struct AcquireSchedule {
  using SteadyTime = std::chrono::steady_clock::time_point;

  // An acquire that returned without a stop is called again after this, doubling on repeated errors.
  static constexpr auto retry_first = std::chrono::seconds(1);
  static constexpr auto retry_max = std::chrono::seconds(10);

  bool immediate = false;
  // The plugin must see idle once: when the watch count reaches 0 before the next acquire, it is called once more with the idle
  // request already in place.
  bool idle_owed = false;
  std::optional<StopReason> last_stop; // the stop the plugin saw last
  SteadyTime deadline;
  std::chrono::nanoseconds backoff = retry_first;

  void now() { immediate = true; }

  void started() {
    idle_owed = false;
    immediate = false;
    last_stop = std::nullopt;
  }

  // A call that ran into a pause is taken up again at once.
  void returned(SteadyTime at, bool schema_changed) {
    bool const paused = schema_changed || last_stop == StopReason::pause;
    idle_owed = idle_owed || paused;
    backoff = retry_first;
    deadline = at + (paused ? std::chrono::nanoseconds::zero() : std::chrono::nanoseconds{retry_first});
  }

  void failed(SteadyTime at) {
    deadline = at + backoff;
    backoff = std::min(backoff * 2, std::chrono::nanoseconds{retry_max});
  }

  [[nodiscard]] bool due(SteadyTime at, bool watched) const { return watched ? immediate || at >= deadline : idle_owed; }
};

} // namespace rfbench::device

#endif
