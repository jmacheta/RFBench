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
