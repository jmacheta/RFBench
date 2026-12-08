#ifndef RFBENCH_SIM_SCENARIO_HPP
#define RFBENCH_SIM_SCENARIO_HPP

#include <atomic>
#include <cstdint>
#include <string_view>

#include "rfbench/driver.hpp"
#include "rfbench/plugin.h"

// The scenario-driven part of the sim driver: an instrument whose capabilities, signals and faults come from a scenario, as JSON
// in the address, in a file named by the address, or as one of the built-in scenarios.

namespace rfbench::sim {

// How often the engine switched simulated outputs off in this process, counted by every sim instrument; sim.outputs_off_count reads it.
inline std::atomic<std::int64_t> outputs_off_count = 0;

// How often a scenario IQ stream was stopped in this process, close and the mode's pause among them; a test counts it to see a stream
// the mode left unpolled go.
inline std::atomic<std::int64_t> iq_stop_count = 0;

// Whether the process's scenario IQ stream runs at the moment, set by its start and cleared by its stop; a test reads it to tell a stream
// the engine stopped from a stop that was only the derived spectrum restarting its stream.
inline std::atomic<bool> iq_stream_running = false;

// The release token a scenario's `hang_calls` fault blocks on: a blocked call waits until it changes. A test calls release_hangs() to let
// a call the engine abandoned return, so the process ends cleanly under the sanitizers. The token is shared because the builtin plugin and
// its test link the same inline definition.
inline std::atomic<std::int64_t> hang_release_token = 0;

/** Lets every driver call parked by a scenario's hang fault return; a test calls this to release a call the engine gave up on. */
inline void release_hangs() { ++hang_release_token; }

/**
 * Tells whether the part of a sim address after "sim:" describes a scenario: inline JSON, a file path, or a built-in scenario name.
 *
 * @param rest the address without its "sim:" prefix
 *
 * @return true when open() can serve it
 */
[[nodiscard]] bool is_scenario(std::string_view rest);

/**
 * Opens the instrument a scenario describes.
 *
 * @param host the engine's services for the instrument, kept while it is open
 * @param rest the address without its "sim:" prefix
 *
 * @return the instrument, or why the scenario was refused, naming the key it refuses
 */
[[nodiscard]] rfbench::driver::Outcome<RfbenchInstrument> open(RfbenchHost const &host, std::string_view rest);

} // namespace rfbench::sim

#endif
