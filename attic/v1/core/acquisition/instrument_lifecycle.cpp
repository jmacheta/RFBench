#include "rfbench/instrument_lifecycle.hpp"

#include <algorithm>
#include <array>

namespace rfbench {

namespace {

// The number of lifecycle states and of call kinds, the width and height of the table.
constexpr std::size_t state_count = 8;
constexpr std::size_t call_count = 12;

// The lifecycle states, in the order the table lists them.
constexpr std::array<LifecycleState, state_count> states{LifecycleState::closed, LifecycleState::opening,   LifecycleState::open,
                                                         LifecycleState::busy,   LifecycleState::streaming, LifecycleState::disconnected,
                                                         LifecycleState::hung,   LifecycleState::closing};

// The table as data: the outcome of every call kind in every state (the arrays are indexed by the order of states above),
// and the state a permitted call enters. RFBENCH_ERROR_IN_USE is opening an address another opener holds, also one whose own open is
// still running; RFBENCH_ERROR_BUSY is one whose close is still running. For the void cleanup kinds abort, unsubscribe, release and
// close, RFBENCH_OK means the call is accepted and answers no error in any state: a release that cannot hand control back simply does
// nothing, which is why the release row is OK everywhere while take refuses the states that have no control to give.
struct CallRow {
  LifecycleCall call{};
  std::array<RfbenchStatus, state_count> outcome{};
  std::optional<LifecycleState> enters; // what an allowed call enters; close additionally enters closed from closed
};

// NOLINTBEGIN(modernize-use-designated-initializers): the rows are the transition table as a grid; writing them positionally keeps each
// call's per-state outcomes in one aligned row, which is the point of the table. The columns are the order of `states` above:
// closed, opening, open, busy, streaming, disconnected, hung, closing. Hung behaves like Disconnected for every call but one (§3.6 pt 3):
// the device is unreachable, the engine only refuses calls and lets close through without waiting for the abandoned control thread.
// Reopen is refused on Hung: its open would reach the library that is stuck in the leaked call, and a stuck open would hang the engine;
// Hung is final for the instrument object and clearing it takes a process restart, or the driver isolation of the plan's later step.
constexpr std::array<CallRow, call_count> rows{{
    {LifecycleCall::open,
     {RFBENCH_OK, RFBENCH_ERROR_IN_USE, RFBENCH_ERROR_IN_USE, RFBENCH_ERROR_IN_USE, RFBENCH_ERROR_IN_USE, RFBENCH_ERROR_IN_USE, RFBENCH_ERROR_IN_USE,
      RFBENCH_ERROR_BUSY},
     LifecycleState::opening},
    {LifecycleCall::reopen,
     {RFBENCH_ERROR_WRONG_STATE, RFBENCH_ERROR_WRONG_STATE, RFBENCH_ERROR_WRONG_STATE, RFBENCH_ERROR_WRONG_STATE, RFBENCH_ERROR_WRONG_STATE,
      RFBENCH_OK, RFBENCH_ERROR_WRONG_STATE, RFBENCH_ERROR_BUSY},
     LifecycleState::opening},
    {LifecycleCall::read,
     {RFBENCH_ERROR_WRONG_STATE, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_ERROR_DISCONNECTED, RFBENCH_ERROR_DISCONNECTED,
      RFBENCH_ERROR_WRONG_STATE},
     std::nullopt},
    {LifecycleCall::configure,
     {RFBENCH_ERROR_WRONG_STATE, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_ERROR_DISCONNECTED, RFBENCH_ERROR_DISCONNECTED,
      RFBENCH_ERROR_WRONG_STATE},
     std::nullopt},
    {LifecycleCall::acquire,
     {RFBENCH_ERROR_WRONG_STATE, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_ERROR_DISCONNECTED, RFBENCH_ERROR_DISCONNECTED,
      RFBENCH_ERROR_WRONG_STATE},
     std::nullopt},
    {LifecycleCall::subscribe,
     {RFBENCH_ERROR_WRONG_STATE, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_ERROR_DISCONNECTED, RFBENCH_ERROR_DISCONNECTED,
      RFBENCH_ERROR_WRONG_STATE},
     std::nullopt},
    {LifecycleCall::unsubscribe, {RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK}, std::nullopt},
    {LifecycleCall::outputs_off,
     {RFBENCH_ERROR_WRONG_STATE, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_ERROR_DISCONNECTED, RFBENCH_ERROR_DISCONNECTED,
      RFBENCH_ERROR_WRONG_STATE},
     std::nullopt},
    {LifecycleCall::take,
     {RFBENCH_ERROR_WRONG_STATE, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_ERROR_DISCONNECTED, RFBENCH_ERROR_DISCONNECTED,
      RFBENCH_ERROR_WRONG_STATE},
     std::nullopt},
    {LifecycleCall::release, {RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK}, std::nullopt},
    {LifecycleCall::abort, {RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK}, std::nullopt},
    {LifecycleCall::close, {RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK, RFBENCH_OK}, LifecycleState::closing},
}};
// NOLINTEND(modernize-use-designated-initializers)

/**
 * The state a permitted call leaves the instrument in.
 *
 * @param call the kind of call
 * @param enters the state the row names for an allowed call
 * @param state the state the call meets
 *
 * @return the state to enter, nothing when the call leaves it
 */
[[nodiscard]] std::optional<LifecycleState> entered(LifecycleCall call, std::optional<LifecycleState> enters, LifecycleState state) {
  if(call == LifecycleCall::close && state == LifecycleState::closed) {
    return LifecycleState::closed; // the one case the row cannot carry: a close of a closed instrument keeps it closed
  }
  return enters; // the row's own target; for close this is Closing
}

// The expanded table: exactly one rule per (state, call) pair, built once.
std::array<LifecycleRule, states.size() * rows.size()> const &expanded() {
  static std::array<LifecycleRule, states.size() * rows.size()> const table = [] {
    std::array<LifecycleRule, states.size() * rows.size()> out{};
    std::size_t index = 0;
    for(std::size_t state_index = 0; state_index < states.size(); ++state_index) {
      LifecycleState const state = states[state_index];
      for(CallRow const &row : rows) {
        auto const outcome = row.outcome[state_index]; // the outcome arrays are laid out in the order of states
        out[index++] = LifecycleRule{
            .from = state,
            .call = row.call,
            .outcome = outcome,
            .to = outcome == RFBENCH_OK ? entered(row.call, row.enters, state) : std::nullopt,
        };
      }
    }
    return out;
  }();
  return table;
}

} // namespace

std::span<LifecycleRule const> lifecycle_table() noexcept { return expanded(); }

LifecycleRule const &lifecycle_rule(LifecycleState from, LifecycleCall call) noexcept {
  auto const &table = expanded();
  auto const *const found = std::ranges::find_if(table, [from, call](LifecycleRule const &rule) { return rule.from == from && rule.call == call; });
  return *found; // the table covers every pair
}

std::string_view to_string(LifecycleState state) noexcept {
  switch(state) {
  case LifecycleState::closed:
    return "closed";
  case LifecycleState::opening:
    return "opening";
  case LifecycleState::open:
    return "open";
  case LifecycleState::busy:
    return "busy";
  case LifecycleState::streaming:
    return "streaming";
  case LifecycleState::disconnected:
    return "disconnected";
  case LifecycleState::hung:
    return "hung";
  case LifecycleState::closing:
    return "closing";
  }
  return "?";
}

std::string_view to_string(LifecycleCall call) noexcept {
  switch(call) {
  case LifecycleCall::open:
    return "open";
  case LifecycleCall::reopen:
    return "reopen";
  case LifecycleCall::read:
    return "read";
  case LifecycleCall::configure:
    return "configure";
  case LifecycleCall::acquire:
    return "acquire";
  case LifecycleCall::subscribe:
    return "subscribe";
  case LifecycleCall::unsubscribe:
    return "unsubscribe";
  case LifecycleCall::outputs_off:
    return "outputs_off";
  case LifecycleCall::take:
    return "take";
  case LifecycleCall::release:
    return "release";
  case LifecycleCall::abort:
    return "abort";
  case LifecycleCall::close:
    return "close";
  }
  return "?";
}

} // namespace rfbench
