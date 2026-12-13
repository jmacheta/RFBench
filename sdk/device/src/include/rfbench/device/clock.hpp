#ifndef RFBENCH_DEVICE_CLOCK_HPP
#define RFBENCH_DEVICE_CLOCK_HPP

#include <chrono>
#include <cstdint>
#include <mutex>

// The time source of the DeviceRunner (doc/device_model.md §8): injectable so that tests advance a ManualClock instead of
// waiting in real time.

namespace rfbench::device {

// A readable point in time, in the steady clock's domain.
class Clock {
public:
  virtual ~Clock() = default;

  /**
   * Returns the current time.
   *
   * @return now, as a steady_clock::time_point
   */
  [[nodiscard]] virtual std::chrono::steady_clock::time_point now() const = 0;
};

// The real clock: now() = std::chrono::steady_clock::now().
class SteadyClock final : public Clock {
public:
  [[nodiscard]] std::chrono::steady_clock::time_point now() const override;
};

// A clock the test turns; thread safe; starts at steady_clock::time_point{}.
class ManualClock final : public Clock {
public:
  [[nodiscard]] std::chrono::steady_clock::time_point now() const override;

  /**
   * Moves the clock forward; the runner notices within one timed-wait pass of 10 ms of real time.
   *
   * @param step the distance to add, never negative in practice
   */
  void advance(std::chrono::nanoseconds step);

private:
  mutable std::mutex mutex;
  std::chrono::steady_clock::time_point current_time{};
};

} // namespace rfbench::device

#endif
