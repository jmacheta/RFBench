#ifndef RFBENCH_SERVER_RUN_INTERNAL_HPP
#define RFBENCH_SERVER_RUN_INTERNAL_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/measure/measure.hpp"
#include "rfbench/measure/run.hpp"
#include "server_internal.hpp"

namespace rfbench::server {

using measure::RunEmission;
using measure::RunStep;
using measure::RunWindow;
using measure::StepState;
enum class RunState : std::uint8_t { running, stopping, stopped, done, failed };

/** dBm for a unit that converts to no power: such a run has limits in dBc alone. */
inline measure::LevelUnit level_unit(std::string_view unit) {
  return *measure::LevelUnit::of(unit).or_else([] { return measure::LevelUnit::of("dBm"); }); // NOLINT(bugprone-unchecked-optional-access)
}

// One device's run and its result. The manager mutex guards what changes while its thread runs.
struct MeasurementRun {
  measure::RunResult result;
  // Of run.start.
  nlohmann::json profile_json;
  nlohmann::json inputs_json;
  device::Id stream;
  std::string unit;        // of the stream's levels
  measure::Settings layer; // of the client that started it, for the corrections

  RunState state = RunState::running;
  std::string problem;
  std::uint32_t next_emission = 1;
  std::optional<double> seconds_left;
  std::vector<std::string> warnings;
  std::uint64_t frames = 0;
  steady_time status_sent{};
  steady_time frame_sent{};
};

} // namespace rfbench::server

#endif
