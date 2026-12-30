#ifndef RFBENCH_PLUGINS_SIM_TESTS_SIM_FIXTURES_HPP
#define RFBENCH_PLUGINS_SIM_TESTS_SIM_FIXTURES_HPP

// What the conformance suite asks of the simulated analyzer and VNA, however they are reached: each file adds the label and `open`.

#include <cstdint>
#include <optional>
#include <string>

#include "rfbench/conformance/suite.hpp"

namespace rfbench::plugins::sim {

inline conformance::Fixture analyzer_fixture() {
  using device::Value;
  conformance::Fixture analyzer;
  analyzer.x_units = {{"spectrum", "Hz"}};
  analyzer.running = conformance::Running{.values = {{"continuous", Value{true}}}, .action = std::nullopt};
  analyzer.safe_writes = {
      {"sweep.points", Value{std::int64_t{201}}, Value{std::int64_t{1}}, "the device accepts it and coerces out-of-range values"},
      {"rbw", Value{10000.0}, Value{1.0e12}, "the device accepts it and coerces out-of-range values"},
      {"trace[1].mode", Value{std::string{"max_hold"}}, std::nullopt, "an in-range write the device accepts"},
      {"continuous", Value{false}, std::nullopt, "an in-range write the device accepts"},
      {"unit.power", Value{std::string{"dBmV"}}, std::nullopt, "a write that changes the schema"},
      {"ref_level", Value{-30.0}, std::nullopt, "an in-range write the device accepts"},
  };
  analyzer.shapes_data_deviations = {{"ref_level", false}};
  analyzer.cancel_action = conformance::CancelAction{.id = "self_test", .arguments = {}};
  return analyzer;
}

inline conformance::Fixture vna_fixture() {
  conformance::Fixture vna;
  vna.x_units = {{"s_parameters", "Hz"}};
  vna.opt_outs = {{conformance::Check::stop, "cancel", "sim:vna has no cancellable action"}};
  return vna;
}

} // namespace rfbench::plugins::sim

#endif
