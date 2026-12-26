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

#include "server_internal.hpp"

// What the calibration's sources share: the views of a VNA and a calibration module by their parameters' tags, the
// calibration file, and the thread that runs one operation. calibration_file.cpp holds the views and the file,
// calibration_sequence.cpp the sequence, calibration.cpp the requests and the correction of the frames.

namespace rfbench::server {

using device::Code;
using device::Error;
using device::Value;
using device::Values;
using measure::Complex;
template <class T> using Result = std::expected<T, Error>;

constexpr auto call_timeout = std::chrono::seconds(30); // a write, or a read of coefficient tables
constexpr double detection_frequency_hz = 100e3;        // where the device's lowest frequency is 0
constexpr double detection_if_bandwidth_hz = 100;
constexpr double level_tolerance_db = 0.005;
// An open and a short that never differ by more than this are not on the port: a fraction of what detection asks for.
constexpr double standards_seen = 0.02;
constexpr std::size_t max_file_bytes = 16U << 20U; // 4501 points of two ports take about 3 MB
constexpr std::size_t max_calibration_ports = 4;
constexpr std::string_view file_format = "rfbench-vna-calibration";

std::unexpected<Error> failed(Code code, std::string message);
std::optional<double> number_in(Values const &values, std::string_view id);

/**
 * The `vna.parameters` choice that measures every S_ji of the given ports.
 *
 * @return the choice, or null
 */
device::Choice const *choice_with(device::Parameter const &select, std::vector<unsigned> const &ports);

// The VNA's ports: the highest N whose S_11..S_NN a `vna.parameters` choice measures.
unsigned port_count(device::Parameter const &select);

// What the calibration needs of a VNA, by tag.
struct Vna {
  device::Parameter select, start, stop, points, bandwidth, level, continuous;
  std::optional<device::Parameter> average;
  std::string single_sweep;
  unsigned ports = 0;

  static std::optional<Vna> of(device::Schema const &schema) {
    Vna out;
    for(auto const &[slot, tag] :
        {std::pair{&out.select, "vna.parameters"}, std::pair{&out.start, "spectrum.start"}, std::pair{&out.stop, "spectrum.stop"},
         std::pair{&out.points, "spectrum.points"}, std::pair{&out.bandwidth, "vna.if_bandwidth"}, std::pair{&out.level, "generator.level"},
         std::pair{&out.continuous, "spectrum.continuous"}}) {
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

// What the calibration needs of an electronic calibration module, by tag.
struct Ecal {
  std::vector<device::Id> ports;  // the `ecal.port_standard` parameters, port 1 first
  std::vector<device::Id> tables; // the `ecal.coefficients` parameters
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

  // The table of a standard, named "...p<port>_<standard>" or "...p<low><high>_through".
  [[nodiscard]] std::optional<device::Id> table(std::string const &name) const {
    auto const found = std::ranges::find_if(tables, [&](device::Id const &id) { return id.ends_with(name); });
    return found == tables.end() ? std::nullopt : std::optional{*found};
  }
};

// `SOLT 1,2 · 100 kHz–6 GHz`, with a note when the stimulus level is not the calibration's.
std::string label_of(ActiveCalibration const &calibration, std::optional<double> level_dbm);
// The sweeps and standards of a calibration as the file holds them.
nlohmann::json input_json(measure::CalibrationInput const &input);
// The other way; nothing for a damaged file.
std::optional<measure::CalibrationInput> read_input(nlohmann::json const &from);
// The calibration of these sweeps with its file, or why there is none. `about` names the devices and the standards.
std::expected<std::unique_ptr<ActiveCalibration>, std::string> make_calibration(measure::CalibrationInput const &input, double level_dbm,
                                                                                nlohmann::json const &about);
// Why the sweeps are not of standards on their ports: an open and a short that read the same. Nothing when they differ.
std::optional<std::string> unseen_port(measure::CalibrationInput const &input);
// The kit of this name in the user's data directory; the ideal kit for an empty name.
std::expected<measure::Kit, Refusal> stored_kit(std::string const &name);
// The calibration.kit.list, save and delete requests.
Answer kit_request(std::string const &method, nlohmann::json const &params);
// The server's copy of a VNA's saved calibration.
std::filesystem::path saved_path(std::string const &serial);

// The samples of the channel "s<receiving><driven>"; empty when the frame has none.
std::vector<Complex> channel_of(device::Frame const &frame, unsigned receiving, unsigned driven);
std::vector<double> frequencies_of(device::Frame const &frame, std::size_t points);

// What one request asked for.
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

// One sweep of the VNA as the calibration takes it.
using Frame = std::shared_ptr<device::Frame const>;

// The thread's side of one operation: blocking calls on the two devices that a cancel or a lost device end.
// The calls a calibration's thread makes on a device's runner, each waited for; a cancel or a lost device ends the wait.
class DeviceManager::Impl::RunCalls {
public:
  using Entry = std::shared_ptr<DeviceManager::Impl::DeviceEntry>;

protected:
  RunCalls(DeviceManager::Impl &manager, std::shared_ptr<CalibrationRun> run) : manager(manager), run(std::move(run)) {}

  // Why the run must stop now; nothing while it goes on. The restoring calls only stop for a lost device.
  [[nodiscard]] std::optional<Error> stopped_locked() const {
    if(!run->lost.empty()) {
      return Error{.code = Code::disconnected, .message = run->lost + " was lost", .id = ""};
    }
    if(run->cancelled) {
      return Error{.code = Code::cancelled, .message = "the " + run->kind + " was cancelled", .id = ""};
    }
    return std::nullopt;
  }

  [[nodiscard]] std::optional<Error> stopped() const {
    std::scoped_lock const lock{run->mutex};
    return stopped_locked();
  }

  // What a call may wait beyond its own time: some analyzers answer nothing until the sweep they are in has ended, and
  // the time they state for one is short of what it takes. The mutex is held.
  static std::chrono::steady_clock::duration running_sweep(DeviceEntry const &entry) {
    auto const *const sweep_time = device::find_tagged(entry.cache.schema.parameters, "spectrum.sweep_time");
    auto const *const value = sweep_time == nullptr ? nullptr : device::find_value(entry.cache.values, sweep_time->id);
    double const seconds = value == nullptr ? 0 : device::as_number(*value).value_or(0);
    return std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(2 * seconds));
  }

  // Queues one call on a device's runner and waits for its result.
  template <class T, class Enqueue> Result<T> call(Entry const &entry, bool restoring, Enqueue enqueue) {
    if(!restoring) {
      if(auto error = stopped(); error.has_value()) {
        return std::unexpected(std::move(*error));
      }
    }
    auto const held = std::make_shared<std::optional<Result<T>>>();
    std::chrono::steady_clock::duration patience = call_timeout;
    {
      std::scoped_lock const lock{manager.mutex};
      if(!entry->ready()) {
        return failed(Code::disconnected, entry->id + " was lost");
      }
      patience += running_sweep(*entry);
      enqueue(*entry->runner, [held, run = run](Result<T> result) {
        std::scoped_lock const guard{run->mutex};
        *held = std::move(result);
        run->changed.notify_all();
      });
    }
    std::unique_lock lock{run->mutex};
    bool const ended = run->changed.wait_for(lock, patience, [&] { return held->has_value() || (!restoring && stopped_locked().has_value()); });
    // A lost device's runner answers what it still held as cancelled: the loss is what to report.
    if(auto &result = *held; result.has_value() && (restoring || run->lost.empty())) {
      return std::move(*result);
    }
    if(auto error = stopped_locked(); ended && error.has_value()) {
      return std::unexpected(std::move(*error));
    }
    return failed(Code::timeout, entry->id + " did not answer");
  }

  Result<Values> read(Entry const &entry, std::vector<device::Id> ids, bool restoring = false) {
    return call<Values>(entry, restoring, [&](device::DeviceRunner &runner, auto done) { runner.read(std::move(ids), std::move(done)); });
  }

  // A write whose every entry the device must take.
  Result<void> write(Entry const &entry, Values changes, bool restoring = false) {
    auto report = call<device::WriteReport>(entry, restoring,
                                            [&](device::DeviceRunner &runner, auto done) { runner.write(std::move(changes), std::move(done)); });
    if(!report) {
      return std::unexpected(report.error());
    }
    for(auto const &result : report->results) {
      if(result.outcome != device::Outcome::applied) {
        return failed(Code::device_error, entry->id + " did not take " + result.id + ": " + result.message);
      }
    }
    return {};
  }

  // A write the device may coerce, but must not reject; `report` takes what it answered.
  Result<void> apply(Entry const &entry, Values changes, bool restoring = false, device::WriteReport *report = nullptr) {
    auto answered = call<device::WriteReport>(entry, restoring,
                                              [&](device::DeviceRunner &runner, auto done) { runner.write(std::move(changes), std::move(done)); });
    if(!answered) {
      return std::unexpected(answered.error());
    }
    for(auto const &result : answered->results) {
      if(result.outcome == device::Outcome::rejected) {
        return failed(Code::device_error, entry->id + " did not take " + result.id + ": " + result.message);
      }
    }
    if(report != nullptr) {
      *report = std::move(*answered);
    }
    return {};
  }

  // The frames queued since the last call, at least one: waits until the deadline. `what` names what did not come.
  Result<std::deque<std::shared_ptr<device::Frame const>>> take_frames(std::chrono::steady_clock::time_point deadline, std::string const &what) {
    std::unique_lock lock{run->mutex};
    // frames that keep coming do not move the deadline
    if(std::chrono::steady_clock::now() > deadline ||
       !run->changed.wait_until(lock, deadline, [&] { return !run->frames.empty() || stopped_locked().has_value(); })) {
      return failed(Code::timeout, what);
    }
    if(auto error = stopped_locked(); error.has_value()) {
      return std::unexpected(std::move(*error));
    }
    return std::exchange(run->frames, {});
  }

  // Sends the client that started the run an event.
  void tell_client(EventName name, nlohmann::json params) {
    std::scoped_lock const lock{manager.mutex};
    if(auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
      client->second->queue->push_text(event(name, std::move(params)));
    }
  }

  // The end of a run whose devices are restored: they are free again and `operation.done` goes out.
  void finish(Result<nlohmann::json> result, std::string const &restore_problem, std::initializer_list<Entry> entries) {
    nlohmann::json done{{"operation", run->operation}};
    logging::server_log(result ? device::Level::info : device::Level::warning,
                        run->kind + " " + run->operation + ": " + (result ? "done" : result.error().message));
    if(result) {
      done["result"] = std::move(*result);
    } else {
      done["error"] = device::to_json(result.error());
    }
    if(!restore_problem.empty()) {
      done["restore_problem"] = restore_problem;
    }
    {
      std::scoped_lock const lock{manager.mutex};
      for(auto const &entry : entries) {
        if(entry != nullptr && entry->calibrating == run) {
          entry->calibrating.reset();
        }
      }
      if(auto const &first = *entries.begin(); first->runner != nullptr && !first->dead) {
        first->runner->unwatch();
      }
      manager.operations.erase(run->operation);
      if(auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
        client->second->queue->push_text(event("operation.done", std::move(done)));
      }
    }
    run->finished = true;
  }

  DeviceManager::Impl &manager; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): it joins the threads
  std::shared_ptr<CalibrationRun> run;
};

class DeviceManager::Impl::Sequence : private DeviceManager::Impl::RunCalls {
public:
  Sequence(DeviceManager::Impl &manager, std::shared_ptr<CalibrationRun> run, Entry vna_entry, Entry ecal_entry, Vna vna, Ecal ecal, Request request)
      : RunCalls(manager, std::move(run)), vna_entry(std::move(vna_entry)), ecal_entry(std::move(ecal_entry)), vna(std::move(vna)),
        ecal(std::move(ecal)), request(std::move(request)) {}

  // Runs the operation, restores both devices and reports the end.
  void operator()();

private:
  // The module's standards, by port number; a through names its lower port only, the other follows.
  Result<void> switch_ports(std::map<unsigned, std::string> const &standards) {
    Values changes;
    for(auto const &[port, standard] : standards) {
      changes.emplace_back(ecal.ports.at(port - 1), Value{standard});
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
    std::scoped_lock const lock{manager.mutex};
    if(auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
      client->second->queue->push_text(
          event("operation.progress",
                {{"operation", run->operation}, {"fraction", static_cast<double>(steps_done) / static_cast<double>(steps)}, {"note", note}}));
    }
    ++steps_done;
    return {};
  }

  // One complete sweep that started after this call: a sweep that was under way is discarded and armed again.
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
        std::scoped_lock const lock{run->mutex};
        run->frame.reset();
      }
      auto const armed =
          call<Values>(vna_entry, false, [&](device::DeviceRunner &runner, auto done) { runner.run(vna.single_sweep, {}, std::move(done)); });
      if(!armed) {
        return std::unexpected(armed.error());
      }
      std::unique_lock lock{run->mutex};
      if(!run->changed.wait_until(lock, deadline, [&] { return run->frame != nullptr || stopped_locked().has_value(); })) {
        return failed(Code::timeout, "the VNA delivered no sweep");
      }
      if(auto error = stopped_locked(); error.has_value()) {
        return std::unexpected(std::move(*error));
      }
      Frame frame = std::exchange(run->frame, nullptr);
      // The frame's times may be another machine's clock, so only their difference counts: the sweep started that long
      // before the frame arrived, or earlier.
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
