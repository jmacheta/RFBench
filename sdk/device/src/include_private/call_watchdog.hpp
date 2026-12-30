#ifndef RFBENCH_DEVICE_CALL_WATCHDOG_HPP
#define RFBENCH_DEVICE_CALL_WATCHDOG_HPP

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <optional>
#include <thread>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/mutex.hpp"
#include "rfbench/device/runner.hpp"

namespace rfbench::device {

// Watches one device call at a time and reports, from its own thread, a call that stays silent past its expected end.
class CallWatchdog {
public:
  using SteadyTime = std::chrono::steady_clock::time_point;
  // The expected end of a silent call, or nullopt when it speaks again or ends.
  using Report = std::function<void(std::optional<SteadyTime>)>;

  CallWatchdog(Clock const &clock, WatchdogTiming const &timing, Report report);
  CallWatchdog(CallWatchdog const &) = delete;
  CallWatchdog &operator=(CallWatchdog const &) = delete;
  CallWatchdog(CallWatchdog &&) = delete;
  CallWatchdog &operator=(CallWatchdog &&) = delete;
  ~CallWatchdog();

  void begin(); // the start counts as the first heartbeat
  void end();
  [[nodiscard]] bool active() const;
  void heartbeat();
  void busy_until(SteadyTime until);
  void not_busy();
  void mute(); // no further report
  void halt(); // no report runs after this returns

private:
  void heartbeat_locked() RFBENCH_REQUIRES(mutex);
  void loop();

  Clock const *clock;
  WatchdogTiming timing;
  Report report;

  mutable Mutex mutex;
  std::condition_variable condition;
  bool stop RFBENCH_GUARDED_BY(mutex) = false;
  bool muted RFBENCH_GUARDED_BY(mutex) = false;
  bool call_active RFBENCH_GUARDED_BY(mutex) = false;
  SteadyTime expected_end RFBENCH_GUARDED_BY(mutex);
  std::optional<SteadyTime> busy_floor RFBENCH_GUARDED_BY(mutex);
  bool reported RFBENCH_GUARDED_BY(mutex) = false;
  std::uint64_t heartbeat_sequence RFBENCH_GUARDED_BY(mutex) = 0;
  std::uint64_t reported_sequence RFBENCH_GUARDED_BY(mutex) = 0;

  std::jthread thread; // last: it uses every member above
};

} // namespace rfbench::device

#endif
