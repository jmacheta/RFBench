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
Answer kit_request(std::string const &method, nlohmann::json const &params);
std::filesystem::path saved_path(std::string const &serial);

// "s<receiving><driven>"; empty when the frame has none.
std::vector<Complex> channel_of(device::Frame const &frame, unsigned receiving, unsigned driven);
std::vector<double> frequencies_of(device::Frame const &frame, std::size_t points);

struct Request {
  bool detect_only = false;
  std::vector<std::optional<unsigned>> ports; // per VNA port: the module's port, nothing for an unused or automatic one
  std::vector<bool> automatic;
  std::optional<std::string> set;
  std::optional<double> stimulus_dbm; // of the detection; the device's maximum without
  bool allow_unstable = false;
  std::shared_ptr<ManualCalibration> session; // of a manual calibration's step, without a module
  std::string step;                           // the step to measure
};

using Frame = std::shared_ptr<device::Frame const>;

class DeviceManager::Impl::Sequence : private DeviceManager::Impl::JobCalls {
public:
  Sequence(DeviceManager::Impl &manager, std::shared_ptr<Job> run, Entry vna_entry, Entry ecal_entry, Vna vna, Ecal ecal, Request request)
      : JobCalls(manager, std::move(run)), vna_entry(std::move(vna_entry)), ecal_entry(std::move(ecal_entry)), vna(std::move(vna)),
        ecal(std::move(ecal)), request(std::move(request)) {}

  void operator()();

private:
  // A through names its lower port only, the other follows.
  Result<void> switch_ports(std::map<unsigned, std::string> const &standards) {
    Values changes;
    for(auto const &[port, standard] : standards) {
      RFBENCH_ASSERT(port >= 1 && port <= ecal.ports.size());
      changes.emplace_back(ecal.ports[port - 1], Value{standard});
    }
    return write(ecal_entry, std::move(changes));
  }

  // The temperature, then the progress event of the step that starts.
  Result<void> step(std::string const &note) {
    if(ecal.stable.has_value() && !request.allow_unstable) {
      auto const values = read(ecal_entry, {*ecal.stable});
      if(!values) {
        return std::unexpected(values.error());
      }
      Value const *const stable = device::find_value(*values, *ecal.stable);
      auto const *const held = stable == nullptr ? nullptr : std::get_if<bool>(stable);
      if(held == nullptr || !*held) {
        return failed(Code::busy, "the calibration module's temperature is not stable");
      }
    }
    device::Lock const lock{manager.mutex};
    if(auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
      client->second->queue->push_text(
          event("operation.progress",
                {{"operation", run->operation}, {"fraction", static_cast<double>(steps_done) / static_cast<double>(steps)}, {"note", note}}));
    }
    ++steps_done;
    return {};
  }

  // A sweep that was under way is discarded and armed again.
  Result<Frame> sweep() {
    auto const settings = read(vna_entry, {vna.points.id, vna.bandwidth.id});
    if(!settings) {
      return std::unexpected(settings.error());
    }
    // The read's round trip also covers the way a relayed frame takes.
    auto const answered = std::chrono::steady_clock::now();
    double const points = number_in(*settings, vna.points.id).value_or(0);
    double const bandwidth = std::max(number_in(*settings, vna.bandwidth.id).value_or(1), 1.0);
    auto const limit =
        call_timeout + std::chrono::duration_cast<std::chrono::seconds>(std::chrono::duration<double>(8 * points * average / bandwidth));
    auto const deadline = std::chrono::steady_clock::now() + limit;
    for(;;) {
      {
        device::Lock const lock{run->mutex};
        run->frame.reset();
      }
      auto const armed =
          call<Values>(vna_entry, false, [&](device::DeviceRunner &runner, auto done) { runner.run(vna.single_sweep, {}, std::move(done)); });
      if(!armed) {
        return std::unexpected(armed.error());
      }
      device::Lock lock{run->mutex};
      if(!run->changed.wait_until(lock, deadline,
                                  [&]() RFBENCH_REQUIRES(run->mutex) { return run->frame != nullptr || stopped_locked().has_value(); })) {
        return failed(Code::timeout, "the VNA delivered no sweep");
      }
      if(auto error = stopped_locked(); error.has_value()) {
        return std::unexpected(std::move(*error));
      }
      Frame frame = std::exchange(run->frame, nullptr);
      // The frame's times may be another machine's clock, so only their difference counts.
      auto const lasted = std::max(frame->time - frame->time_start, std::chrono::system_clock::duration::zero());
      if(run->arrived - lasted < answered) {
        continue;
      }
      if(!frame->complete) {
        return failed(Code::device_error, "the VNA's sweep is incomplete");
      }
      return frame;
    }
  }

  Result<void> detect();
  Result<nlohmann::json> measure_step();
  Result<measure::Coefficient> coefficient(std::string const &name, std::size_t width);
  Result<void> read_coefficients(measure::CalibrationInput &input);
  Result<Frame> take(std::string const &note, std::map<unsigned, std::string> const &standards, measure::CalibrationInput const &input);
  Result<void> measure_reflections(measure::CalibrationInput &input);
  Result<void> measure_throughs(measure::CalibrationInput &input);
  Result<measure::CalibrationInput> measure_standards();
  Result<nlohmann::json> calibrate();
  [[nodiscard]] std::string restore();

  Entry vna_entry;
  Entry ecal_entry;
  Vna vna;
  Ecal ecal;
  Request request;

  Values before;         // the VNA's settings to put back
  double average = 1;    // sweeps per frame
  bool switched = false; // the module's standards were touched
  std::size_t steps = 1;
  std::size_t steps_done = 0;
  nlohmann::json deviations = nlohmann::json::object();
};

} // namespace rfbench::server

#endif
