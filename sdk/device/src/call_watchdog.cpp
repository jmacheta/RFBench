#include "call_watchdog.hpp"

#include <utility>

#include "rfbench/transport/contract.hpp"

namespace rfbench::device {

CallWatchdog::CallWatchdog(Clock const &clock, WatchdogTiming const &timing, Report report)
    : clock(&clock), timing(timing), report(std::move(report)), thread([this] { loop(); }) {}

CallWatchdog::~CallWatchdog() { halt(); }

void CallWatchdog::begin() {
  Lock const lock{mutex};
  RFBENCH_ASSERT(!call_active);
  call_active = true;
  heartbeat_locked();
}

void CallWatchdog::end() {
  Lock const lock{mutex};
  RFBENCH_ASSERT(call_active);
  call_active = false;
}

bool CallWatchdog::active() const {
  Lock const lock{mutex};
  return call_active;
}

void CallWatchdog::heartbeat() {
  Lock const lock{mutex};
  heartbeat_locked();
}

void CallWatchdog::busy_until(SteadyTime until) {
  Lock const lock{mutex};
  busy_floor = until;
  heartbeat_locked();
}

void CallWatchdog::not_busy() {
  Lock const lock{mutex};
  busy_floor = std::nullopt;
  heartbeat_locked();
}

void CallWatchdog::mute() {
  Lock const lock{mutex};
  muted = true;
}

void CallWatchdog::halt() {
  {
    Lock const lock{mutex};
    stop = true;
  }
  condition.notify_all();
  if(thread.joinable()) {
    thread.join();
  }
}

void CallWatchdog::heartbeat_locked() {
  if(call_active) {
    auto expected = clock->now() + timing.heartbeat_span;
    if(busy_floor.has_value() && *busy_floor > expected) {
      expected = *busy_floor;
    }
    expected_end = expected;
    ++heartbeat_sequence;
  }
}

void CallWatchdog::loop() {
  // Real time: the clock may be a test's.
  constexpr auto poll = std::chrono::milliseconds(10);
  for(;;) {
    Lock lock{mutex};
    condition.wait_for(lock, poll, [this]() RFBENCH_REQUIRES(mutex) { return stop; });
    if(stop) {
      return;
    }
    if(muted) {
      continue;
    }
    if(reported && (!call_active || heartbeat_sequence != reported_sequence)) {
      reported = false;
      lock.unlock();
      report(std::nullopt);
      continue;
    }
    if(call_active && !reported && expected_end != SteadyTime::max() && clock->now() >= expected_end + timing.unresponsive_after) {
      reported = true;
      reported_sequence = heartbeat_sequence;
      auto const since = expected_end;
      lock.unlock();
      report(since);
    }
  }
}

} // namespace rfbench::device
