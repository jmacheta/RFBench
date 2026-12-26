#ifndef RFBENCH_CONFORMANCE_CHECKS_HPP
#define RFBENCH_CONFORMANCE_CHECKS_HPP

#include <cmath>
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
/** 5: the frames carry the stream's channels, counts, units and settings sequence. */
void check_acquire(Fixture const &fixture);
/** 6: idle, pause, close and cancel end their calls within the stop limit. */
void check_stop(Fixture const &fixture);
/** 7: no exception leaves schema, read, write or run, and an unknown action is refused. */
void check_errors(Fixture const &fixture);
/** 8: the module loads, its driver reports the plugin's name, and discover with a passed deadline returns within 100 ms. */
void check_module_abi(Fixture const &fixture);

/** |a - b| <= absolute + relative * |a| */
inline bool close_enough(double a, double b, Tolerance const &tolerance) {
  return std::abs(a - b) <= tolerance.absolute + tolerance.relative * std::abs(a);
}

/** False for different types. */
bool value_equal(device::Value const &left, device::Value const &right, Tolerance const &tolerance);

/** Nothing when the parameter has no range and no allowed values. */
std::optional<double> nearest_limit(device::Parameter const &parameter, double value);

} // namespace rfbench::conformance

#endif
