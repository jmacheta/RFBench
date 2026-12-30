#ifndef RFBENCH_SERVER_CALIBRATION_INTERNAL_HPP
#define RFBENCH_SERVER_CALIBRATION_INTERNAL_HPP

#include <algorithm>
#include <chrono>
#include <complex>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "job_internal.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::server {

using measure::Complex;

constexpr double detection_frequency_hz = 100e3; // where the device's lowest frequency is 0
constexpr double detection_if_bandwidth_hz = 100;
constexpr double level_tolerance_db = 0.005;
// An open and a short that never differ by more than this are not on the port: a fraction of what detection asks for.
constexpr double standards_seen = 0.02;
constexpr std::size_t max_file_bytes = 16U << 20U; // 4501 points of two ports take about 3 MB
constexpr std::size_t max_calibration_ports = 4;
constexpr std::string_view file_format = "rfbench-vna-calibration";

/** The `vna.parameters` choice that measures every S_ji of the given ports, or null. */
device::Choice const *choice_with(device::Parameter const &select, std::vector<unsigned> const &ports);

// The highest N whose S_11..S_NN a `vna.parameters` choice measures.
unsigned port_count(device::Parameter const &select);

// By tag.
struct Vna {
  device::Parameter select, start, stop, points, bandwidth, level, continuous, label;
  std::optional<device::Parameter> average;
  std::string single_sweep;
  unsigned ports = 0;

  static std::optional<Vna> of(device::Schema const &schema) {
    Vna out;
    for(auto const &[slot, tag] :
        {std::pair{&out.select, "vna.parameters"}, std::pair{&out.start, "spectrum.start"}, std::pair{&out.stop, "spectrum.stop"},
         std::pair{&out.points, "spectrum.points"}, std::pair{&out.bandwidth, "vna.if_bandwidth"}, std::pair{&out.level, "generator.level"},
         std::pair{&out.continuous, "spectrum.continuous"}, std::pair{&out.label, "vna.calibration"}}) {
      auto const *const found = device::find_tagged(schema.parameters, tag);
      if(found == nullptr) {
        return std::nullopt;
      }
      *slot = *found;
    }
    if(auto const *found = device::find_tagged(schema.parameters, "spectrum.average_count"); found != nullptr) {
      out.average = *found;
    }
    auto const action = std::ranges::find(schema.actions, std::string_view{"spectrum.single_sweep"}, &device::Action::tag);
    out.ports = port_count(out.select);
    if(action == schema.actions.end() || out.ports == 0) {
      return std::nullopt;
    }
    out.single_sweep = action->id;
    return out;
  }
};

// By tag.
struct Ecal {
  std::vector<device::Id> ports;  // `ecal.port_standard`, port 1 first
  std::vector<device::Id> tables; // `ecal.coefficients`
  device::Id set;
  std::optional<device::Id> stable;

  static std::optional<Ecal> of(device::Schema const &schema) {
    Ecal out;
    for(auto const &parameter : schema.parameters) {
      if(parameter.tag == "ecal.port_standard") {
        out.ports.push_back(parameter.id);
      } else if(parameter.tag == "ecal.coefficients") {
        out.tables.push_back(parameter.id);
      }
    }
    auto const *const set = device::find_tagged(schema.parameters, "ecal.coefficient_set");
    if(out.ports.empty() || out.tables.empty() || set == nullptr) {
      return std::nullopt;
    }
    out.set = set->id;
    if(auto const *stable = device::find_tagged(schema.parameters, "ecal.stable"); stable != nullptr) {
      out.stable = stable->id;
    }
    return out;
  }

  // "...p<port>_<standard>" or "...p<low><high>_through"
  [[nodiscard]] std::optional<device::Id> table(std::string const &name) const {
    auto const found = std::ranges::find_if(tables, [&](device::Id const &id) { return id.ends_with(name); });
    return found == tables.end() ? std::nullopt : std::optional{*found};
  }
};

// `SOLT 1,2 · 100 kHz–6 GHz`, with a note when the stimulus level is not the calibration's.
std::string label_of(ActiveCalibration const &calibration, std::optional<double> level_dbm);
nlohmann::json input_json(measure::CalibrationInput const &input);
// Nothing for a damaged file.
std::optional<measure::CalibrationInput> read_input(nlohmann::json const &from);
// Or why there is none. `about` names the devices and the standards.
std::expected<std::unique_ptr<ActiveCalibration>, std::string> make_calibration(measure::CalibrationInput const &input, double level_dbm,
                                                                                nlohmann::json const &about);
// An open and a short that read the same are not on their port. Nothing when they differ.
std::optional<std::string> unseen_port(measure::CalibrationInput const &input);
// The ideal kit for an empty name.
std::expected<measure::Kit, Refusal> stored_kit(std::string const &name);
// calibration.kit.list, save and delete.
[[nodiscard]] Answer kit_list(nlohmann::json const &params);
[[nodiscard]] Answer kit_save(nlohmann::json const &params);
[[nodiscard]] Answer kit_delete(nlohmann::json const &params);
std::filesystem::path saved_path(std::string const &serial);

// "s<receiving><driven>"; empty when the frame has none.
std::vector<Complex> channel_of(device::Frame const &frame, unsigned receiving, unsigned driven);
std::vector<double> frequencies_of(device::Frame const &frame, std::size_t points);

// Of a calibration or port detection with a calibration module.
struct ModuleRequest {
  bool detect_only = false;
  std::vector<std::optional<unsigned>> ports; // per VNA port: the module's port, nothing for an unused or automatic one
  std::vector<bool> automatic;
  std::optional<std::string> set;
  std::optional<double> stimulus_dbm; // of the detection; the device's maximum without
  bool allow_unstable = false;
};

using Frame = std::shared_ptr<device::Frame const>;

} // namespace rfbench::server

#endif
