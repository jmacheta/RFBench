#ifndef RFBENCH_INSTRUMENT_LIFECYCLE_HPP
#define RFBENCH_INSTRUMENT_LIFECYCLE_HPP

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "rfbench/plugin.h"

// The instrument lifecycle of plan §2.6: the states an instrument goes through and the outcome of every user call in every state.
// The transition table here is the single source: InstrumentControl and Engine enforce it, and a test walks every pair of it.
// A permitted call still answers its own runtime errors (a driver refusal, RFBENCH_ERROR_ABORTED, and for acquire, TIMEOUT).

namespace rfbench {

// The lifecycle states of plan §2.6.
enum class LifecycleState : std::uint8_t {
  closed,       // no instrument: it was never opened, or it is closed
  opening,      // the driver opened the device and the engine reads its settings
  open,         // idle
  busy,         // a driver call of a request runs
  streaming,    // the instrument sweeps for subscribers or an acquire
  disconnected, // the device is gone; the handle lives and only close and abort have an effect
  hung,         // a driver call did not return within its watchdog limit; the device is unreachable like Disconnected, the control thread is
                // abandoned and the driver instance leaked, so close and exit do not wait for it and its outputs cannot be switched off
  closing,      // close runs: outputs off, threads joined, the driver closing
};

// The kinds of user call the lifecycle distinguishes; InstrumentControl and Engine map their public calls onto these.
enum class LifecycleCall : std::uint8_t {
  open,        // Engine::open of an address
  reopen,      // Engine::reopen of a disconnected instrument
  read,        // a call that reads the instrument: limits, settings, describe, get_setting, source reads
  configure,   // a call that changes the instrument: configure, update_settings, set_setting, configure_source
  acquire,     // a request for the next trace
  subscribe,   // add_subscriber
  unsubscribe, // remove_subscriber: cleanup, allowed in every state
  outputs_off, // the engine's own outputs-off request
  take,        // a request for control
  release,     // giving control back
  abort,       // abort, of all or of one client: cleanup, allowed in every state
  close,       // close: allowed in every state, also a second time
};

// One (state, call) pair of the transition table.
struct LifecycleRule {
  LifecycleState from;
  LifecycleCall call;
  RfbenchStatus outcome;            // RFBENCH_OK when the call may run; otherwise the status it answers at once
  std::optional<LifecycleState> to; // the state a permitted call brings the instrument into, nothing when it stays
};

/**
 * The whole transition table: exactly one rule for every (state, call) pair.
 *
 * @return the rules, one state after the other, the calls in the order of LifecycleCall
 */
[[nodiscard]] std::span<LifecycleRule const> lifecycle_table() noexcept;

/**
 * Finds the rule of one pair.
 *
 * @param from the state the call meets
 * @param call the kind of call
 *
 * @return its rule: the table covers every pair
 */
[[nodiscard]] LifecycleRule const &lifecycle_rule(LifecycleState from, LifecycleCall call) noexcept;

/**
 * Names the state, for test IDs and log lines.
 *
 * @param state the state
 *
 * @return its name
 */
[[nodiscard]] std::string_view to_string(LifecycleState state) noexcept;

/**
 * Names the call kind, for test IDs and log lines.
 *
 * @param call the call kind
 *
 * @return its name
 */
[[nodiscard]] std::string_view to_string(LifecycleCall call) noexcept;

} // namespace rfbench

#endif
