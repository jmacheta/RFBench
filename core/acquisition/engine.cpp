#include "rfbench/engine.hpp"

#include <algorithm>
#include <exception>
#include <tuple>
#include <utility>

#include "rfbench/log.hpp"

namespace rfbench {

namespace {

/**
 * Makes an error of the engine's own.
 *
 * @param status the status
 * @param message the text for a person
 *
 * @return the error
 */
[[nodiscard]] Error make_error(RfbenchStatus status, std::string message) { return {.status = status, .field = 0, .message = std::move(message)}; }

} // namespace

LifecycleState Engine::visible(Entry const &entry) {
  switch(entry.phase) {
  case Phase::opening:
    return LifecycleState::opening;
  case Phase::closing:
    return LifecycleState::closing;
  case Phase::open:
    return entry.control->state();
  }
  return LifecycleState::closed;
}

std::string Engine::held_message(Phase phase, std::string_view address) {
  switch(phase) {
  case Phase::opening:
    return "an open of " + std::string{address} + " is running";
  case Phase::closing:
    return "a close of " + std::string{address} + " is running";
  case Phase::open:
    return "the engine already has " + std::string{address} + " open";
  }
  return std::string{address} + " is held";
}

Engine::~Engine() { shutdown(); }

std::expected<std::shared_ptr<InstrumentControl>, Error> Engine::open(std::string_view address, std::size_t buffer_pool_bytes) {
  return open_internal(address, buffer_pool_bytes, false);
}

std::expected<std::shared_ptr<InstrumentControl>, Error> Engine::open_internal(std::string_view address, std::size_t buffer_pool_bytes,
                                                                               bool outputs_off_first) {
  std::unique_lock lock{mutex};
  if(shutting_down) {
    return std::unexpected{make_error(RFBENCH_ERROR_WRONG_STATE, "the engine is shutting down, " + std::string{address} + " will not open")};
  }
  if(auto const found = entries.find(address); found != entries.end()) {
    auto outcome = lifecycle_rule(visible(found->second), LifecycleCall::open).outcome;
    if(outcome == RFBENCH_OK) {
      outcome = RFBENCH_ERROR_IN_USE; // a control closed without the engine leaves the address held in state Closed: the engine still holds it
    }
    auto const message = held_message(found->second.phase, address);
    lock.unlock();
    return std::unexpected{make_error(outcome, message)};
  }
  entries.emplace(
      std::string{address},
      Entry{.sequence = ++sequence, .phase = Phase::opening, .control = nullptr, .close_requested = false, .pool_bytes = buffer_pool_bytes});
  lock.unlock();
  return open_device(address, buffer_pool_bytes, outputs_off_first);
}

std::expected<std::shared_ptr<InstrumentControl>, Error> Engine::open_device(std::string_view address, std::size_t pool_bytes,
                                                                             bool outputs_off_first) {
  auto opened = Instrument::open(address); // outside the lock: a driver open may take seconds, and discover and other opens run meanwhile

  if(opened.has_value() && outputs_off_first) {
    // plan §2.6: after a disconnect, the outputs go off before anything else reaches the returned device; a device that refuses is not handed out
    if(auto off = opened->outputs_off(); !off.has_value()) {
      {
        std::scoped_lock const lock{mutex};
        if(auto const held = entries.find(address); held != entries.end()) {
          held->second.phase = Phase::closing; // the address stays reserved while the refused handle closes
        }
      }
      {
        auto const discarded = std::move(opened).value(); // its destructor closes the driver, outside every lock
      }
      {
        std::scoped_lock const lock{mutex};
        entries.erase(address); // only now is the address free again
        settled.notify_all();
      }
      return std::unexpected{std::move(off).error()};
    }
  }

  if(!opened.has_value()) {
    std::scoped_lock const lock{mutex};
    entries.erase(address); // the device never opened: the address is free again
    settled.notify_all();
    return std::unexpected{std::move(opened).error()};
  }

  // The instrument starts outside the engine mutex: its constructor starts threads, and if starting one throws, the handle already
  // moved into it closes during the unwind — which must not run with the mutex held. The reservation (the entry, phase opening) stands.
  std::shared_ptr<InstrumentControl> control;
  try {
    control = std::make_shared<InstrumentControl>(std::move(opened).value(), nullptr, nullptr, nullptr, pool_bytes);
  } catch(std::exception const &what) { // starting the instrument threw: the plan promises never an exception across the API and never a hang
    std::scoped_lock const lock{mutex};
    entries.erase(address); // a close that arrived meanwhile waits on close_requested; this instrument never comes, so the address goes free here
    settled.notify_all();
    log(RFBENCH_LOG_WARNING, std::string{address} + ": the instrument could not be started: " + what.what());
    return std::unexpected{make_error(RFBENCH_ERROR_INTERNAL, "the instrument could not be started")};
  }

  std::unique_lock lock{mutex}; // the address stays reserved all through an open or a reopen: no window opens for another claimant
  auto const found = entries.find(address);
  if(found == entries.end() || found->second.close_requested ||
     shutting_down) { // a close or a shutdown arrived during the open: the instrument goes before it is handed out
    if(found != entries.end()) {
      found->second.phase = Phase::closing; // the address stays reserved while this instrument closes, so no other claimant slips in
    }
    lock.unlock();
    control->close(); // joins its threads, switches the outputs off and closes the driver, outside the lock
    lock.lock();
    entries.erase(address); // only now is the address free again
    settled.notify_all();
    return std::unexpected{make_error(RFBENCH_ERROR_ABORTED, "the instrument was closed while it opened")};
  }
  found->second.control = std::move(control);
  found->second.phase = Phase::open;
  auto published = found->second.control;
  settled.notify_all();
  return published;
}

void Engine::close(std::string_view address) {
  std::unique_lock lock{mutex};
  for(;;) {
    auto const found = entries.find(address);
    if(found == entries.end()) {
      return; // not open: closing is idempotent
    }
    if(found->second.phase != Phase::open) {
      if(found->second.phase == Phase::opening) {
        found->second.close_requested = true; // the opening thread closes the instrument as soon as the open completes
      }
      wait_settled(lock, address);
      continue; // per address, not per instrument: if a reopen handed a fresh instrument to this address while this close waited, this close closes
                // that one — closing an address closes what is open at it
    }
    auto control = found->second.control;
    found->second.phase = Phase::closing;
    lock.unlock();
    control->close(); // outputs off first, then the driver closes; a second call waits for the first
    lock.lock();
    entries.erase(address);
    settled.notify_all();
    return;
  }
}

std::expected<std::shared_ptr<InstrumentControl>, Error> Engine::reopen(std::string_view address) {
  std::shared_ptr<InstrumentControl> dead;
  std::size_t pool_bytes = 0;
  {
    std::scoped_lock const lock{mutex};
    if(shutting_down) {
      return std::unexpected{make_error(RFBENCH_ERROR_WRONG_STATE, "the engine is shutting down, " + std::string{address} + " will not reopen")};
    }
    auto const found = entries.find(address);
    if(found == entries.end()) {
      auto const outcome = lifecycle_rule(LifecycleState::closed, LifecycleCall::reopen).outcome;
      return std::unexpected{make_error(outcome, "no engine instrument at " + std::string{address} + " to reopen")};
    }
    auto const outcome = lifecycle_rule(visible(found->second), LifecycleCall::reopen).outcome;
    if(outcome != RFBENCH_OK) {
      // Hung is final for the instrument object (table §2.6): its library is stuck in the leaked call, and a fresh open of the address
      // would wait behind it, so the engine never reaches it; a process restart, or driver isolation, clears the address.
      return std::unexpected{make_error(outcome, "only a disconnected instrument reopens, the one at " + std::string{address} + " is not")};
    }
    dead = found->second.control;
    pool_bytes = found->second.pool_bytes; // the reopen keeps the budget the address was opened with
    found->second.control = nullptr;
    found->second.phase = Phase::opening; // the address stays reserved while the dead handle goes and the new device opens
    found->second.close_requested = false;
  }
  dead->close();                                 // the dead handle goes: its device is gone, so close releases it without reaching the driver
  return open_device(address, pool_bytes, true); // the fresh device opens with its outputs off before any other call reaches it
}

LifecycleState Engine::state(std::string_view address) const {
  std::scoped_lock const lock{mutex};
  auto const found = entries.find(address);
  return found == entries.end() ? LifecycleState::closed : visible(found->second);
}

void Engine::shutdown() {
  std::vector<std::string> waiting; // addresses whose open or close another thread runs: shutdown waits for them to free
  std::vector<std::tuple<std::uint64_t, std::string, std::shared_ptr<InstrumentControl>>> closing;
  {
    std::scoped_lock const lock{mutex};
    shutting_down = true; // later opens are refused
    for(auto &[address, entry] : entries) {
      if(entry.phase == Phase::open) {
        closing.emplace_back(entry.sequence, address, entry.control);
      } else {
        if(entry.phase == Phase::opening) {
          entry.close_requested = true; // the opening thread closes the instrument when its open completes
        }
        waiting.push_back(address);
      }
    }
  }
  std::ranges::sort(closing, [](auto const &left, auto const &right) {
    return std::get<0>(left) > std::get<0>(right);
  }); // reverse of opening, by the sequence number each open took
  for(auto const &item : closing) {
    close(std::get<1>(item)); // waits out a close another thread started; outputs go off before the driver closes
  }
  std::unique_lock lock{mutex};
  for(std::string const &address : waiting) {
    settled.wait(lock, [this, &address] { return !entries.contains(address); }); // an open or close in progress frees its address
  }
}

void Engine::wait_settled(std::unique_lock<std::mutex> &lock, std::string_view address) {
  settled.wait(lock, [this, address] {
    auto const found = entries.find(address);
    return found == entries.end() || found->second.phase == Phase::open;
  });
}

} // namespace rfbench
