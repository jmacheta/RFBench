#ifndef RFBENCH_ENGINE_HPP
#define RFBENCH_ENGINE_HPP

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/instrument.hpp"
#include "rfbench/instrument_control.hpp"
#include "rfbench/instrument_lifecycle.hpp"

// The engine's one place that opens and closes instruments. It holds each open address once, so an address is opened a single time and
// closed a single time, and it answers every open, close and reopen with the outcome the lifecycle table gives for the address' state:
// success, RFBENCH_ERROR_IN_USE for an address another opener holds (also while its open runs), RFBENCH_ERROR_BUSY for one whose close is
// still running, RFBENCH_ERROR_WRONG_STATE otherwise, or the driver's own error. shutdown closes every instrument in the reverse order of
// opening with every output off first, and refuses later opens. Every call on an Engine must return before the Engine is destroyed.

namespace rfbench {

class Engine {
public:
  Engine() = default;
  Engine(Engine const &) = delete;
  Engine &operator=(Engine const &) = delete;
  Engine(Engine &&) = delete;
  Engine &operator=(Engine &&) = delete;

  /** Closes every instrument still open, in the reverse order of opening. */
  ~Engine();

  /**
   * Opens the instrument at an address, the only place that opens one. A second open of a held or opening address is refused with
   * RFBENCH_ERROR_IN_USE, an open of an address whose close runs now with RFBENCH_ERROR_BUSY, and one after shutdown began with
   * RFBENCH_ERROR_WRONG_STATE; a failed driver open leaves the address free. The instrument starts Opening and reaches Open when its
   * control reads its settings; calls made meanwhile queue.
   *
   * @param address a device's address, e.g. "sim:spectrum"
   * @param buffer_pool_bytes the byte budget of the instrument's BufferPool, default_buffer_pool_bytes for 0, kept for a reopen
   *
   * @return the instrument's control, or why it was refused or could not be opened
   */
  [[nodiscard]] std::expected<std::shared_ptr<InstrumentControl>, Error> open(std::string_view address, std::size_t buffer_pool_bytes = 0);

  /**
   * Closes the instrument at an address, if one is open. Allowed in every state, idempotent: closing an address that is not open does
   * nothing, and a second close waits for the first. A close during an open closes the instrument as soon as the open completes.
   *
   * @param address the address
   */
  void close(std::string_view address);

  /**
   * Reopens the address of a disconnected instrument: it closes the dead handle and opens the address again with the instrument's
   * BufferPool budget, so the instrument that comes back has its outputs off before any other call reaches it. Hung cannot be reopened —
   * its library is stuck in the leaked call and a fresh open would wait behind it, so Hung is final for the instrument object and only a
   * process restart, or driver isolation, clears the address. Any other state answers RFBENCH_ERROR_WRONG_STATE, an address whose close
   * runs now RFBENCH_ERROR_BUSY.
   *
   * @param address the address of a disconnected instrument
   *
   * @return the new instrument's control, or the refusal
   */
  [[nodiscard]] std::expected<std::shared_ptr<InstrumentControl>, Error> reopen(std::string_view address);

  /**
   * Tells the lifecycle state of an address: its instrument's state, Opening until it reads its settings, or what an open or close in
   * progress shows; Closed when the address is not open.
   *
   * @param address the address
   *
   * @return the state
   */
  [[nodiscard]] LifecycleState state(std::string_view address) const;

  /**
   * Closes every open instrument, in the reverse order of opening; a reopened address keeps the place of its first opening. An instrument
   * whose open is still running closes itself as soon as that open completes.
   */
  void shutdown();

private:
  // How far an address has come in the engine: between Closed and Open, or between Open and Closed.
  enum class Phase : std::uint8_t { opening, open, closing };

  struct Entry {
    std::uint64_t sequence = 0;                 // the order of opening, for shutdown's reverse
    Phase phase = Phase::opening;               // where the address is now
    std::shared_ptr<InstrumentControl> control; // the instrument, null while Opening
    bool close_requested = false;               // a close arrived while the open ran
    std::size_t pool_bytes = 0;                 // the BufferPool budget the address was opened with, kept for a reopen
  };

  /**
   * The shared body of open and reopen: refuses by the address' state and reserves it; the device work is open_device.
   *
   * @param address the address
   * @param buffer_pool_bytes the byte budget of the instrument's BufferPool
   * @param outputs_off_first true for a reopen: switch the outputs off on the fresh handle before its control starts
   *
   * @return the control, or the refusal
   */
  [[nodiscard]] std::expected<std::shared_ptr<InstrumentControl>, Error> open_internal(std::string_view address, std::size_t buffer_pool_bytes,
                                                                                       bool outputs_off_first);

  /**
   * Opens the device for an address the caller has already reserved, then finishes the reservation or frees it.
   *
   * @param address the reserved address
   * @param pool_bytes the BufferPool budget for the instrument
   * @param outputs_off_first true to switch the outputs off on the fresh handle before its control starts
   *
   * @return the control, or why the open failed or was overtaken by a close or a shutdown
   */
  [[nodiscard]] std::expected<std::shared_ptr<InstrumentControl>, Error> open_device(std::string_view address, std::size_t pool_bytes,
                                                                                     bool outputs_off_first);

  /**
   * Waits until an address is neither opening nor closing: free again, or open with its control ready to close. The lock is held.
   *
   * @param lock the engine lock
   * @param address the address
   */
  void wait_settled(std::unique_lock<std::mutex> &lock, std::string_view address);

  /**
   * Tells the lifecycle state an entry shows for the transition table.
   *
   * @param entry the address' entry
   *
   * @return Opening or Closing while an engine call runs, the instrument's state while it is open
   */
  [[nodiscard]] static LifecycleState visible(Entry const &entry);

  /**
   * Says, for a refusal to open or reopen a held address, what the engine is doing with it.
   *
   * @param phase the address' phase in the engine
   * @param address the address
   *
   * @return the message for the person
   */
  [[nodiscard]] static std::string held_message(Phase phase, std::string_view address);

  mutable std::mutex mutex;                          // guards everything below
  std::condition_variable settled;                   // an address finished opening, closing, or freeing
  std::map<std::string, Entry, std::less<>> entries; // the addresses claimed, in address order
  std::uint64_t sequence = 0;                        // grows with every open, the order shutdown reverses
  bool shutting_down = false;                        // shutdown began: new opens are refused
};

} // namespace rfbench

#endif
