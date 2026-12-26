#ifndef RFBENCH_CONFORMANCE_SUITE_HPP
#define RFBENCH_CONFORMANCE_SUITE_HPP

// The plugin conformance suite: the fixture a plugin describes for its offline device, and the macro that expands the
// nine checks over the fixtures.

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/device.hpp"

namespace rfbench::conformance {

/** The checks of the suite, in run order. */
enum class Check { schema = 1, open_close, read, write, acquire, stop, errors, module_abi, random_writes };

/** A command that only reads or changes no state the user sees; doc notes why. */
struct ReadOnlyCommand {
  std::string command;
  std::string doc;
};

/** A value the suite writes to a safe id; out_of_range is tried for the limit check when the type has one. */
struct SafeWrite {
  device::Id id;
  device::Value value;
  std::optional<device::Value> out_of_range;
  std::string doc;
};

/** An out-of-range write the device answers with its own error; command is what it sends then. */
struct RejectedAfterSend {
  device::Id id;
  std::string command;
  std::string doc;
};

/** The values that put the device into its run state, and the action to run after them. */
struct Running {
  device::Values values;
  std::optional<device::Id> action;
};

/** The cancellable action of check 6 and its arguments. */
struct CancelAction {
  device::Id id;
  device::Values arguments;
};

/** The x unit of one stream's frames. */
struct StreamUnit {
  device::Id stream;
  std::string unit;
};

/** The level unit when the schema has no unit.power parameter. */
struct LevelUnit {
  std::string unit;
  std::string doc;
};

/** The float tolerance of check 3: |a - b| <= absolute + relative * |a|. */
struct Tolerance {
  double absolute = 1e-6;
  double relative = 1e-9;
  std::string doc = "suite default; the device model states none";
};

/** A shapes_data value that differs from the default for its tag. */
struct ShapesOverride {
  device::Id id;
  bool shapes_data = false;
  std::string doc;
};

/** An opt-out of one check, or of part of it ("cancel" in check 6), with its reason. */
struct OptOut {
  Check check;
  std::string part;
  std::string reason;
};

/** A mode the offline device cannot enter, so it has no golden schema. */
struct UnreachableMode {
  std::string mode;
  std::string reason;
};

/** One offline device of a plugin and what the checks need to drive it. */
struct Fixture {
  std::string label;            // the device's gtest name, e.g. sim_analyzer
  std::string name;             // the plugin's name, as its driver reports it
  std::filesystem::path module; // the built module (RFBENCH_UT_MODULE_<P>)
  /** Opens the device for one check; a replay picks the recording of that check's sequence. */
  std::function<device::Result<std::unique_ptr<device::Device>>(Check, device::Host &, device::Progress &)> open;
  /** The commands sent so far, with their arguments; empty when the device has no call log. */
  std::function<std::vector<std::string>()> sent;
  std::vector<ReadOnlyCommand> read_only;
  std::vector<SafeWrite> safe_writes;
  std::vector<RejectedAfterSend> rejected_after_send;
  std::optional<Running> running;
  std::uint64_t settings_sequence = 1; // the one the device holds after `open`; above 1 when `open` writes to it
  std::vector<StreamUnit> x_units;
  std::optional<LevelUnit> level_unit;
  Tolerance tolerance;
  std::vector<ShapesOverride> shapes_data_deviations;
  std::optional<CancelAction> cancel_action;
  std::chrono::milliseconds stop_limit{500};
  std::chrono::milliseconds first_frame_limit{30000};
  std::vector<OptOut> opt_outs;
  /** The name of the golden schema files, `<golden>[_<mode>].json`; empty when another fixture holds them. */
  std::string golden = {};
  /** Opens the device in a mode, for one that a write cannot reach after `open`; unset: the suite writes `mode`. */
  std::function<device::Result<std::unique_ptr<device::Device>>(std::string const &, device::Host &, device::Progress &)> open_mode = {};
  std::vector<UnreachableMode> unreachable_modes = {};
};

/**
 * Prints a fixture as its label, so the test list names each case by label. Without it gtest prints the object's bytes,
 * which change between runs and no ctest filter can match.
 *
 * @param fixture the fixture to print
 * @param os the stream it is printed to
 */
inline void PrintTo(Fixture const &fixture, std::ostream *os) { *os << fixture.label; }

/**
 * Runs one check on one fixture: the check is skipped with its opt-out reason when the fixture opts out of it.
 *
 * @param fixture the offline device
 * @param check the check to run
 */
void run(Fixture const &fixture, Check check);

} // namespace rfbench::conformance

/**
 * Expands the nine checks as value-parameterised tests over the fixtures; fixtures_fn is a function returning
 * std::vector<rfbench::conformance::Fixture>. The tests are named ConformanceSchema.Passes/<label>, and so on.
 */
#define RFBENCH_CONFORMANCE_CASE(suite, check, fixtures_fn)                                                                                          \
  class suite : public ::testing::TestWithParam<::rfbench::conformance::Fixture> {};                                                                 \
  TEST_P(suite, Passes) { ::rfbench::conformance::run(GetParam(), ::rfbench::conformance::Check::check); }                                           \
  INSTANTIATE_TEST_SUITE_P(Fixtures, suite, ::testing::ValuesIn(fixtures_fn()),                                                                      \
                           [](::testing::TestParamInfo<::rfbench::conformance::Fixture> const &info) { return info.param.label; });

#define RFBENCH_CONFORMANCE_SUITE(fixtures_fn)                                                                                                       \
  RFBENCH_CONFORMANCE_CASE(ConformanceSchema, schema, fixtures_fn)                                                                                   \
  RFBENCH_CONFORMANCE_CASE(ConformanceOpenClose, open_close, fixtures_fn)                                                                            \
  RFBENCH_CONFORMANCE_CASE(ConformanceRead, read, fixtures_fn)                                                                                       \
  RFBENCH_CONFORMANCE_CASE(ConformanceWrite, write, fixtures_fn)                                                                                     \
  RFBENCH_CONFORMANCE_CASE(ConformanceAcquire, acquire, fixtures_fn)                                                                                 \
  RFBENCH_CONFORMANCE_CASE(ConformanceStop, stop, fixtures_fn)                                                                                       \
  RFBENCH_CONFORMANCE_CASE(ConformanceErrors, errors, fixtures_fn)                                                                                   \
  RFBENCH_CONFORMANCE_CASE(ConformanceModuleAbi, module_abi, fixtures_fn)                                                                            \
  RFBENCH_CONFORMANCE_CASE(ConformanceRandomWrites, random_writes, fixtures_fn)

#endif
