#ifndef RFBENCH_CONFORMANCE_CHECKS_HPP
#define RFBENCH_CONFORMANCE_CHECKS_HPP

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>

#include "rfbench/conformance/suite.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/device/helpers.hpp"

namespace rfbench::conformance {

/** 1: the schema follows the device model's rules, and schema() sends no command. */
void check_schema(Fixture const &fixture);
/** 2: open and close send only the fixture's read-only commands. */
void check_open_close(Fixture const &fixture);
/** 3: every readable id reads a value of its type inside its limits. */
void check_read(Fixture const &fixture);
/** 4: the safe writes read back, the settings sequence follows them, and the refused writes change nothing. */
void check_write(Fixture const &fixture);
/** 5: the frames carry the stream's channels, counts, units and settings sequence, and follow a write. */
void check_acquire(Fixture const &fixture);
/** 6: idle, pause, close and cancel end their calls within the stop limit, and acquire asks for a stop that often. */
void check_stop(Fixture const &fixture);
/** 7: no exception leaves schema, read, write or run, and an unknown action is refused. */
void check_errors(Fixture const &fixture);
/** 8: the module loads, its driver reports the plugin's name, and discover with a passed deadline returns within 100 ms. */
void check_module_abi(Fixture const &fixture);
/**
 * 9: after any write the device holds exactly what it reported, inside the limits of its schema. RFBENCH_RANDOM_SEED and
 * RFBENCH_RANDOM_WRITES change the seed and the number of writes.
 */
void check_random_writes(Fixture const &fixture);

/** The value has the parameter's type and lies inside its limits. */
void check_value(device::Parameter const &parameter, device::Value const &value);
/**
 * applied: the device holds what was asked; coerced: something else, or an edge of a window that moved the rest of it
 * (`changed`: what the write changed).
 */
void check_outcome(device::Value const &asked, device::WriteResult const &result, device::Values const &changed);
/** Everything of a frame but its x unit. */
void check_frame_layout(device::Frame const &frame, device::Schema const &schema, std::uint64_t latest_sequence);

// the device model states no float tolerance
inline constexpr double absolute_tolerance = 1e-6;
inline constexpr double relative_tolerance = 1e-9;

/** |a - b| <= absolute + relative * |a| */
inline bool close_enough(double a, double b) { return std::abs(a - b) <= absolute_tolerance + relative_tolerance * std::abs(a); }

/** False for different types. */
bool value_equal(device::Value const &left, device::Value const &right);

/** Nothing when the parameter has no range and no allowed values. */
std::optional<double> nearest_limit(device::Parameter const &parameter, double value);

} // namespace rfbench::conformance

#endif
