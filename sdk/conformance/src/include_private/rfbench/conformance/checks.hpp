#ifndef RFBENCH_CONFORMANCE_CHECKS_HPP
#define RFBENCH_CONFORMANCE_CHECKS_HPP

// The eight checks of the suite and the value helpers they share. Each check reports its failures with gtest; a check that
// its fixture opts out of is skipped before it runs.

#include <cmath>
#include <optional>
#include <string>
#include <variant>

#include "rfbench/conformance/suite.hpp"
#include "rfbench/device/device.hpp"

namespace rfbench::conformance {

/**
 * Check 1: the schema of the device against device model §3, §5 and §7; schema() sends no command.
 *
 * @param fixture the offline device
 */
void check_schema(Fixture const &fixture);
/**
 * Check 2: open and close send only the fixture's read-only commands.
 *
 * @param fixture the offline device
 */
void check_open_close(Fixture const &fixture);
/**
 * Check 3: every readable id reads a value of its type inside its ranges, allowed values or choices.
 *
 * @param fixture the offline device
 */
void check_read(Fixture const &fixture);
/**
 * Check 4: the safe writes read back, the settings sequence follows them, and the refused writes change nothing.
 *
 * @param fixture the offline device
 */
void check_write(Fixture const &fixture);
/**
 * Check 5: the frames of a running device carry the stream's channels, counts, units and settings sequence.
 *
 * @param fixture the offline device
 */
void check_acquire(Fixture const &fixture);
/**
 * Check 6: idle, pause, close and cancel end their calls within the stop limit.
 *
 * @param fixture the offline device
 */
void check_stop(Fixture const &fixture);
/**
 * Check 7: no exception leaves schema, read, write or run, and an unknown action is refused.
 *
 * @param fixture the offline device
 */
void check_errors(Fixture const &fixture);
/**
 * Check 8: the module loads, its driver reports the plugin's name, and discover with a passed deadline returns within 100 ms.
 *
 * @param fixture the offline device
 */
void check_module_abi(Fixture const &fixture);

/**
 * Whether two numbers agree within the tolerance: |a - b| <= absolute + relative * |a|.
 *
 * @param a the first number
 * @param b the second number
 * @param tolerance the tolerance of the fixture
 *
 * @return true when they agree
 */
inline bool close_enough(double a, double b, Tolerance const &tolerance) {
  return std::abs(a - b) <= tolerance.absolute + tolerance.relative * std::abs(a);
}

/**
 * The number a value holds, for the integer and real types.
 *
 * @param value the value
 *
 * @return the number, or nothing when the value is not a number
 */
inline std::optional<double> as_number(device::Value const &value) {
  if (std::holds_alternative<double>(value)) {
    return std::get<double>(value);
  }
  if (std::holds_alternative<std::int64_t>(value)) {
    return static_cast<double>(std::get<std::int64_t>(value));
  }
  return std::nullopt;
}

/**
 * Whether two values of the same type are equal; numbers within the tolerance.
 *
 * @param left the first value
 * @param right the second value
 * @param tolerance the tolerance of the fixture
 *
 * @return true when they are equal
 */
bool value_equal(device::Value const &left, device::Value const &right, Tolerance const &tolerance);

/**
 * The limit of a parameter nearest to a value, over its ranges and allowed values.
 *
 * @param parameter the parameter with ranges or allowed values
 * @param value the value that is out of range
 *
 * @return the nearest limit, or nothing when the parameter has no range and no allowed values
 */
std::optional<double> nearest_limit(device::Parameter const &parameter, double value);

} // namespace rfbench::conformance

#endif
