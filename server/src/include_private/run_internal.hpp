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

enum class StepState : std::uint8_t { off, waiting, running, measured, failed };
enum class RunState : std::uint8_t { running, stopping, stopped, done, failed };

struct RunWindow {
  measure::Interval span;
  measure::Trace trace;                            // as far as it was swept, dBm
  std::vector<std::optional<double>> margins = {}; // per limit of the run
  std::optional<measure::Finding> worst;
  double rbw = 0;
};

struct RunStep {
  bool chosen = true;
  StepState state = StepState::waiting;
  std::vector<RunWindow> windows;
  std::size_t sweep = 0;
  std::size_t sweeps = 0;
  bool covered = true;            // the device swept all of every window
  std::string clipped;            // the plan's warning where the device cannot sweep a window whole
  std::optional<double> power;    // dBm, of a power step
  std::optional<double> occupied; // Hz, of an obw step
  std::optional<bool> fits;       // the occupied bandwidth in what `inside` names
  nlohmann::json used = nlohmann::json::object();
  std::vector<std::string> warnings;

  /** Drops what was measured, for a repeat. */
  void reset() {
    state = StepState::waiting;
    sweep = 0;
    power.reset();
    occupied.reset();
    fits.reset();
    covered = clipped.empty();
    warnings = covered ? std::vector<std::string>{} : std::vector<std::string>{clipped};
    for(RunWindow &window : windows) {
      window.trace = {};
      window.worst.reset();
      window.margins.clear();
    }
  }
};

struct RunEmission {
  std::uint32_t id = 0;
  std::size_t step = 0; // the sweep step that found it
  measure::Finding found;
  double prescan_margin = 0; // what a remeasure step selects by
  bool final = false;        // measured again
  std::uint32_t harmonic = 0;
};

/** dBm for a unit that converts to no power: such a run has limits in dBc alone. */
inline measure::LevelUnit level_unit(std::string_view unit) {
  return *measure::LevelUnit::of(unit).or_else([] { return measure::LevelUnit::of("dBm"); }); // NOLINT(bugprone-unchecked-optional-access)
}

// One device's run and its result. The manager mutex guards what changes while its thread runs.
struct MeasurementRun {
  // Of run.start.
  measure::Profile profile;
  nlohmann::json profile_json;
  nlohmann::json inputs_json;
  measure::RunInputs inputs;
  std::vector<measure::RunLimit> limits;
  device::Id stream;
  std::string unit;        // of the stream's levels
  measure::Settings layer; // of the client that started it, for the corrections

  RunState state = RunState::running;
  std::string problem;
  std::vector<RunStep> steps;
  std::vector<RunEmission> emissions;
  std::uint32_t next_emission = 1;
  std::optional<double> seconds_left;
  std::vector<std::string> warnings;
  std::uint64_t frames = 0;
  steady_time status_sent{};
  steady_time frame_sent{};

  /** The dBm the limits in dBc count from. */
  [[nodiscard]] std::optional<double> reference() const {
    for(std::size_t index = 0; index < steps.size(); ++index) {
      if(profile.steps[index].action == measure::StepAction::power && steps[index].power) {
        return steps[index].power;
      }
    }
    return std::nullopt;
  }

  /** Whether the profile measures emissions again and that is still to come for one of this step. */
  [[nodiscard]] bool awaits_again(std::size_t step) const {
    for(std::size_t index = 0; index < steps.size(); ++index) {
      auto const &one = profile.steps[index];
      if(one.action != measure::StepAction::remeasure || !steps[index].chosen) {
        continue;
      }
      if(std::ranges::any_of(emissions, [&](RunEmission const &emission) {
           return emission.step == step && !emission.final && emission.prescan_margin < one.within;
         })) {
        return true;
      }
    }
    return false;
  }

  /** The smallest margin of a sweep step: of its emissions, else of its traces. */
  [[nodiscard]] std::optional<measure::Finding> worst(std::size_t step) const {
    std::optional<measure::Finding> out;
    auto const take = [&out](measure::Finding const &one) {
      if(!out || one.margin < out->margin) {
        out = one;
      }
    };
    for(RunEmission const &emission : emissions) {
      if(emission.step == step) {
        take(emission.found);
      }
    }
    if(!out) {
      for(RunWindow const &window : steps[step].windows) {
        if(window.worst) {
          take(*window.worst);
        }
      }
    }
    return out;
  }

  /** dB under a limit from which an emission is listed and measured again. */
  [[nodiscard]] double within() const {
    auto const found = std::ranges::find(profile.steps, measure::StepAction::remeasure, &measure::ProfileStep::action);
    return found == profile.steps.end() ? measure::ProfileStep{}.within : found->within;
  }

  /** Whether the step gives a verdict. */
  [[nodiscard]] bool judges(std::size_t step) const {
    auto const &one = profile.steps[step];
    return one.action == measure::StepAction::sweep || (one.action == measure::StepAction::obw && !one.inside.empty());
  }

  /** nullopt: not judged, or not yet. */
  [[nodiscard]] std::optional<bool> passed(std::size_t step) const {
    if(!judges(step) || steps[step].state != StepState::measured || awaits_again(step)) {
      return std::nullopt;
    }
    if(profile.steps[step].action == measure::StepAction::obw) {
      return steps[step].fits;
    }
    auto const found = worst(step);
    if(found && found->margin < 0) {
      return false;
    }
    return found && steps[step].covered ? std::optional{true} : std::nullopt;
  }
};

} // namespace rfbench::server

#endif
