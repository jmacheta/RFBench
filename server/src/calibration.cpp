// VNA calibration with an electronic calibration module (calibration.detect, run, clear, save, load) and the correction
// of the VNA's frames. The server runs the sequence because it is the only one that sees both devices: a thread per
// operation switches the module's standards, takes one sweep of the VNA per standard and computes the error terms. Both
// devices are recognised by their parameters' tags.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "server_internal.hpp"

namespace rfbench::server {
namespace {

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

std::unexpected<Error> failed(Code code, std::string message) {
  return std::unexpected(Error{.code = code, .message = std::move(message), .id = ""});
}

// --- schema and values ---------------------------------------------------------------------------------------------

device::Parameter const *tagged(device::Schema const &schema, std::string_view tag) {
  auto const found = std::ranges::find(schema.parameters, tag, &device::Parameter::tag);
  return found == schema.parameters.end() ? nullptr : &*found;
}

Value const *value_in(Values const &values, std::string_view id) {
  auto const found = std::ranges::find(values, id, &std::pair<device::Id, Value>::first);
  return found == values.end() ? nullptr : &found->second;
}

std::optional<double> number_in(Values const &values, std::string_view id) {
  Value const *const value = value_in(values, id);
  if (value == nullptr) {
    return std::nullopt;
  }
  if (auto const *real = std::get_if<double>(value); real != nullptr) {
    return *real;
  }
  if (auto const *integer = std::get_if<std::int64_t>(value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

// The `vna.parameters` choice that measures every S_ji of the given ports, or null.
device::Choice const *choice_with(device::Parameter const &select, std::vector<unsigned> const &ports) {
  auto const found = std::ranges::find_if(select.choices, [&](device::Choice const &choice) {
    std::string const listed = "," + choice.tag_value + ",";
    return std::ranges::all_of(ports, [&](unsigned receiving) {
      return std::ranges::all_of(ports, [&](unsigned driven) {
        return listed.contains(std::format(",s{}{},", receiving, driven));
      });
    });
  });
  return found == select.choices.end() ? nullptr : &*found;
}

// The VNA's ports: the highest N whose S_11..S_NN a `vna.parameters` choice measures.
unsigned port_count(device::Parameter const &select) {
  unsigned count = 0;
  while (count < max_calibration_ports && choice_with(select, {count + 1}) != nullptr) {
    ++count;
  }
  return count;
}

// What the calibration needs of a VNA, by tag.
struct Vna {
  device::Parameter select, start, stop, points, bandwidth, level, continuous;
  std::optional<device::Parameter> average;
  std::string single_sweep;
  unsigned ports = 0;

  static std::optional<Vna> of(device::Schema const &schema) {
    Vna out;
    for (auto const &[slot, tag] : {std::pair{&out.select, "vna.parameters"}, std::pair{&out.start, "spectrum.start"},
                                    std::pair{&out.stop, "spectrum.stop"}, std::pair{&out.points, "spectrum.points"},
                                    std::pair{&out.bandwidth, "vna.if_bandwidth"}, std::pair{&out.level, "generator.level"},
                                    std::pair{&out.continuous, "spectrum.continuous"}}) {
      auto const *const found = tagged(schema, tag);
      if (found == nullptr) {
        return std::nullopt;
      }
      *slot = *found;
    }
    if (auto const *found = tagged(schema, "spectrum.average_count"); found != nullptr) {
      out.average = *found;
    }
    auto const action = std::ranges::find(schema.actions, std::string_view{"spectrum.single_sweep"}, &device::Action::tag);
    out.ports = port_count(out.select);
    if (action == schema.actions.end() || out.ports == 0) {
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
    for (auto const &parameter : schema.parameters) {
      if (parameter.tag == "ecal.port_standard") {
        out.ports.push_back(parameter.id);
      } else if (parameter.tag == "ecal.coefficients") {
        out.tables.push_back(parameter.id);
      }
    }
    auto const *const set = tagged(schema, "ecal.coefficient_set");
    if (out.ports.empty() || out.tables.empty() || set == nullptr) {
      return std::nullopt;
    }
    out.set = set->id;
    if (auto const *stable = tagged(schema, "ecal.stable"); stable != nullptr) {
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

// --- the label and the file ----------------------------------------------------------------------------------------

std::string frequency_text(double hertz) {
  for (auto const &[scale, unit] : {std::pair{1e9, "GHz"}, std::pair{1e6, "MHz"}, std::pair{1e3, "kHz"}}) {
    if (hertz >= scale) {
      return std::format("{:.6g} {}", hertz / scale, unit);
    }
  }
  return std::format("{:.6g} Hz", hertz);
}

// `SOLT 1,2 · 100 kHz–6 GHz`, with a note when the stimulus level is not the calibration's.
std::string label_of(ActiveCalibration const &calibration, std::optional<double> level_dbm) {
  auto const &ports = calibration.correction.ports();
  std::string out = ports.size() == 1 ? "SOL " : "SOLT ";
  for (auto [index, port] : enumerate(ports)) {
    out += (index == 0 ? "" : ",") + std::to_string(port);
  }
  out += " · " + frequency_text(calibration.correction.start_hz()) + "–" + frequency_text(calibration.correction.stop_hz());
  if (level_dbm.has_value() && std::abs(*level_dbm - calibration.level_dbm) > level_tolerance_db) {
    out += std::format(" · level differs from {:g} dBm", calibration.level_dbm);
  }
  return out;
}

nlohmann::json complex_json(std::vector<Complex> const &values) {
  nlohmann::json out = nlohmann::json::array();
  for (Complex const &value : values) {
    out.push_back(value.real());
    out.push_back(value.imag());
  }
  return out;
}

nlohmann::json coefficient_json(measure::Coefficient const &coefficient) {
  return {{"frequencies", coefficient.frequencies_hz}, {"values", complex_json(coefficient.values)}};
}

nlohmann::json input_json(measure::CalibrationInput const &input) {
  nlohmann::json ports = nlohmann::json::array();
  for (auto const &port : input.ports) {
    ports.push_back({{"vna_port", port.vna_port}, {"ecal_port", port.ecal_port},
                     {"open", coefficient_json(port.open)}, {"short", coefficient_json(port.shorted)},
                     {"load", coefficient_json(port.load)}, {"raw_open", complex_json(port.raw_open)},
                     {"raw_short", complex_json(port.raw_short)}, {"raw_load", complex_json(port.raw_load)}});
  }
  nlohmann::json throughs = nlohmann::json::array();
  for (auto const &thru : input.throughs) {
    throughs.push_back({{"first", thru.first}, {"second", thru.second}, {"through", coefficient_json(thru.through)},
                        {"raw_s11", complex_json(thru.raw_s11)}, {"raw_s21", complex_json(thru.raw_s21)},
                        {"raw_s12", complex_json(thru.raw_s12)}, {"raw_s22", complex_json(thru.raw_s22)}});
  }
  return {{"frequencies", input.frequencies_hz}, {"ports", std::move(ports)}, {"throughs", std::move(throughs)}};
}

// The readers of a file: false for a missing member or one of another shape.
bool read_reals(nlohmann::json const &from, char const *key, std::vector<double> &out) {
  auto const found = from.find(key);
  if (found == from.end() || !found->is_array()) {
    return false;
  }
  out.reserve(found->size());
  for (auto const &item : *found) {
    if (!item.is_number()) {
      return false;
    }
    out.push_back(item.get<double>());
    if (!std::isfinite(out.back())) {
      return false;
    }
  }
  return true;
}

bool read_complex(nlohmann::json const &from, char const *key, std::vector<Complex> &out) {
  std::vector<double> reals;
  if (!read_reals(from, key, reals) || reals.size() % 2 != 0) {
    return false;
  }
  for (std::size_t index = 0; index < reals.size(); index += 2) {
    out.emplace_back(reals[index], reals[index + 1]);
  }
  return true;
}

bool read_coefficient(nlohmann::json const &from, char const *key, measure::Coefficient &out) {
  auto const found = from.find(key);
  return found != from.end() && found->is_object() && read_reals(*found, "frequencies", out.frequencies_hz) &&
         read_complex(*found, "values", out.values);
}

bool read_port_number(nlohmann::json const &from, char const *key, unsigned &out) {
  auto const found = from.find(key);
  if (found == from.end() || !found->is_number_unsigned()) {
    return false;
  }
  auto const value = found->get<std::uint64_t>();
  out = static_cast<unsigned>(value);
  return value >= 1 && value <= max_calibration_ports;
}

std::optional<measure::CalibrationInput> read_input(nlohmann::json const &from) {
  measure::CalibrationInput input;
  auto const ports = from.find("ports");
  auto const throughs = from.find("throughs");
  if (!read_reals(from, "frequencies", input.frequencies_hz) || ports == from.end() || !ports->is_array() ||
      ports->size() > max_calibration_ports || throughs == from.end() || !throughs->is_array() ||
      throughs->size() > max_calibration_ports * max_calibration_ports) {
    return std::nullopt;
  }
  for (auto const &item : *ports) {
    measure::PortStandards port;
    if (!item.is_object() || !read_port_number(item, "vna_port", port.vna_port) ||
        !read_port_number(item, "ecal_port", port.ecal_port) || !read_coefficient(item, "open", port.open) ||
        !read_coefficient(item, "short", port.shorted) || !read_coefficient(item, "load", port.load) ||
        !read_complex(item, "raw_open", port.raw_open) || !read_complex(item, "raw_short", port.raw_short) ||
        !read_complex(item, "raw_load", port.raw_load)) {
      return std::nullopt;
    }
    input.ports.push_back(std::move(port));
  }
  for (auto const &item : *throughs) {
    measure::ThroughStandard thru;
    if (!item.is_object() || !read_port_number(item, "first", thru.first) ||
        !read_port_number(item, "second", thru.second) || !read_coefficient(item, "through", thru.through) ||
        !read_complex(item, "raw_s11", thru.raw_s11) || !read_complex(item, "raw_s21", thru.raw_s21) ||
        !read_complex(item, "raw_s12", thru.raw_s12) || !read_complex(item, "raw_s22", thru.raw_s22)) {
      return std::nullopt;
    }
    input.throughs.push_back(std::move(thru));
  }
  return input;
}

std::filesystem::path saved_path(std::string const &serial) {
  std::string name;
  for (char const byte : serial) {
    bool const plain = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || byte == '-';
    name += plain ? byte : '_';
  }
  return user_data_directory("calibration") / (name + ".json");
}

// --- the sequence --------------------------------------------------------------------------------------------------

// What one request asked for.
struct Request {
  bool detect_only = false;
  std::vector<std::optional<unsigned>> ports; // per VNA port: the module's port, nothing for an unused or automatic one
  std::vector<bool> automatic;
  std::optional<std::string> set;
  std::optional<double> stimulus_dbm; // of the detection; the device's maximum without
  bool allow_unstable = false;
};

// One sweep of the VNA as the calibration takes it: the S-parameters by name.
using Frame = std::shared_ptr<device::Frame const>;

std::vector<Complex> channel_of(device::Frame const &frame, unsigned receiving, unsigned driven) {
  std::string const id = std::format("s{}{}", receiving, driven);
  auto const found = std::ranges::find(frame.channels, id, &device::Channel::id);
  if (found == frame.channels.end()) {
    return {};
  }
  auto const *const data = std::get_if<std::vector<std::complex<float>>>(&found->data);
  return data == nullptr ? std::vector<Complex>{} : std::vector<Complex>{data->begin(), data->end()};
}

std::vector<double> frequencies_of(device::Frame const &frame, std::size_t points) {
  if (auto const *list = std::get_if<std::vector<double>>(&frame.x.points); list != nullptr) {
    return *list;
  }
  auto const &grid = std::get<device::Grid>(frame.x.points);
  std::vector<double> out(points);
  double const step = points > 1 ? (grid.stop - grid.start) / static_cast<double>(points - 1) : 0;
  for (auto index : iota(std::size_t{0}, points)) {
    out[index] = grid.start + (step * static_cast<double>(index));
  }
  return out;
}

} // namespace

// The thread's side of one operation: blocking calls on the two devices that a cancel or a lost device end.
class DeviceManager::Impl::Sequence {
public:
  using Entry = std::shared_ptr<DeviceManager::Impl::DeviceEntry>;

  Sequence(DeviceManager::Impl &manager, std::shared_ptr<CalibrationRun> run, Entry vna_entry, Entry ecal_entry, Vna vna,
           Ecal ecal, Request request)
    : manager(manager), run(std::move(run)), vna_entry(std::move(vna_entry)), ecal_entry(std::move(ecal_entry)),
      vna(std::move(vna)), ecal(std::move(ecal)), request(std::move(request)) {}

  // Runs the operation, restores both devices and reports the end.
  void operator()();

private:
  // Why the run must stop now; nothing while it goes on. The restoring calls only stop for a lost device.
  [[nodiscard]] std::optional<Error> stopped_locked() const {
    if (!run->lost.empty()) {
      return Error{.code = Code::disconnected, .message = run->lost + " was lost", .id = ""};
    }
    if (run->cancelled) {
      return Error{.code = Code::cancelled, .message = "the calibration was cancelled", .id = ""};
    }
    return std::nullopt;
  }

  [[nodiscard]] std::optional<Error> stopped() const {
    std::scoped_lock const lock{run->mutex};
    return stopped_locked();
  }

  // Queues one call on a device's runner and waits for its result.
  template <class T, class Enqueue> Result<T> call(Entry const &entry, bool restoring, Enqueue enqueue) {
    if (!restoring) {
      if (auto error = stopped(); error.has_value()) {
        return std::unexpected(std::move(*error));
      }
    }
    auto const held = std::make_shared<std::optional<Result<T>>>();
    {
      std::scoped_lock const lock{manager.mutex};
      if (!entry->ready()) {
        return failed(Code::disconnected, entry->id + " was lost");
      }
      enqueue(*entry->runner, [held, run = run](Result<T> result) {
        std::scoped_lock const guard{run->mutex};
        *held = std::move(result);
        run->changed.notify_all();
      });
    }
    std::unique_lock lock{run->mutex};
    bool const ended = run->changed.wait_for(lock, call_timeout, [&] {
      return held->has_value() || (!restoring && stopped_locked().has_value());
    });
    // A lost device's runner answers what it still held as cancelled: the loss is what to report.
    if (auto &result = *held; result.has_value() && (restoring || run->lost.empty())) {
      return std::move(*result);
    }
    if (auto error = stopped_locked(); ended && error.has_value()) {
      return std::unexpected(std::move(*error));
    }
    return failed(Code::timeout, entry->id + " did not answer");
  }

  Result<Values> read(Entry const &entry, std::vector<device::Id> ids, bool restoring = false) {
    return call<Values>(entry, restoring, [&](device::DeviceRunner &runner, auto done) {
      runner.read(std::move(ids), std::move(done));
    });
  }

  // A write whose every entry the device must take.
  Result<void> write(Entry const &entry, Values changes, bool restoring = false) {
    auto report = call<device::WriteReport>(entry, restoring, [&](device::DeviceRunner &runner, auto done) {
      runner.write(std::move(changes), std::move(done));
    });
    if (!report) {
      return std::unexpected(report.error());
    }
    for (auto const &result : report->results) {
      if (result.outcome != device::Outcome::applied) {
        return failed(Code::device_error, entry->id + " did not take " + result.id + ": " + result.message);
      }
    }
    return {};
  }

  // The module's standards, by port number; a through names its lower port only, the other follows.
  Result<void> switch_ports(std::map<unsigned, std::string> const &standards) {
    Values changes;
    for (auto const &[port, standard] : standards) {
      changes.emplace_back(ecal.ports.at(port - 1), Value{standard});
    }
    return write(ecal_entry, std::move(changes));
  }

  // The temperature, then the progress event of the step that starts.
  Result<void> step(std::string const &note) {
    if (ecal.stable.has_value() && !request.allow_unstable) {
      auto const values = read(ecal_entry, {*ecal.stable});
      if (!values) {
        return std::unexpected(values.error());
      }
      Value const *const stable = value_in(*values, *ecal.stable);
      auto const *const held = stable == nullptr ? nullptr : std::get_if<bool>(stable);
      if (held == nullptr || !*held) {
        return failed(Code::busy, "the calibration module's temperature is not stable");
      }
    }
    std::scoped_lock const lock{manager.mutex};
    if (auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
      client->second->queue->push_text(event("operation.progress",
                                             {{"operation", run->operation},
                                              {"fraction", static_cast<double>(steps_done) / static_cast<double>(steps)},
                                              {"note", note}}));
    }
    ++steps_done;
    return {};
  }

  // One complete sweep that started after this call: a sweep that was under way is discarded and armed again.
  Result<Frame> sweep() {
    auto const settings = read(vna_entry, {vna.points.id, vna.bandwidth.id});
    if (!settings) {
      return std::unexpected(settings.error());
    }
    // The read's round trip also covers the way a relayed frame takes.
    auto const answered = std::chrono::steady_clock::now();
    double const points = number_in(*settings, vna.points.id).value_or(0);
    double const bandwidth = std::max(number_in(*settings, vna.bandwidth.id).value_or(1), 1.0);
    auto const limit = call_timeout + std::chrono::duration_cast<std::chrono::seconds>(
                                          std::chrono::duration<double>(8 * points * average / bandwidth));
    auto const deadline = std::chrono::steady_clock::now() + limit;
    for (;;) {
      {
        std::scoped_lock const lock{run->mutex};
        run->frame.reset();
      }
      auto const armed = call<Values>(vna_entry, false, [&](device::DeviceRunner &runner, auto done) {
        runner.run(vna.single_sweep, {}, std::move(done));
      });
      if (!armed) {
        return std::unexpected(armed.error());
      }
      std::unique_lock lock{run->mutex};
      if (!run->changed.wait_until(lock, deadline,
                                   [&] { return run->frame != nullptr || stopped_locked().has_value(); })) {
        return failed(Code::timeout, "the VNA delivered no sweep");
      }
      if (auto error = stopped_locked(); error.has_value()) {
        return std::unexpected(std::move(*error));
      }
      Frame frame = std::exchange(run->frame, nullptr);
      // The frame's times may be another machine's clock, so only their difference counts: the sweep started that long
      // before the frame arrived, or earlier.
      auto const lasted = std::max(frame->time - frame->time_start, std::chrono::system_clock::duration::zero());
      if (run->arrived - lasted < answered) {
        continue;
      }
      if (!frame->complete) {
        return failed(Code::device_error, "the VNA's sweep is incomplete");
      }
      return frame;
    }
  }

  Result<void> detect();
  Result<measure::CalibrationInput> measure_standards();
  Result<nlohmann::json> calibrate();
  [[nodiscard]] std::string restore();

  DeviceManager::Impl &manager; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): it joins the threads
  std::shared_ptr<CalibrationRun> run;
  Entry vna_entry;
  Entry ecal_entry;
  Vna vna;
  Ecal ecal;
  Request request;

  Values before;              // the VNA's settings to put back
  double average = 1;         // sweeps per frame
  bool switched = false;      // the module's standards were touched
  std::size_t steps = 1;
  std::size_t steps_done = 0;
  nlohmann::json deviations = nlohmann::json::object();
};

// NOLINTNEXTLINE(readability-function-cognitive-complexity): the steps of one sequence, each with its error return
Result<void> DeviceManager::Impl::Sequence::detect() {
  auto const count = static_cast<unsigned>(ecal.ports.size());
  std::vector<unsigned> all;
  for (unsigned port = 1; port <= vna.ports; ++port) {
    all.push_back(port);
  }
  device::Choice const *choice = choice_with(vna.select, all);
  if (choice == nullptr) { // no choice excites every port: each is measured by the choice with the most parameters
    choice = &*std::ranges::max_element(vna.select.choices, {}, [](auto const &one) { return one.tag_value.size(); });
  }
  double const lowest = vna.start.ranges.empty() ? 0 : vna.start.ranges.front().min;
  double const frequency = lowest > 0 ? lowest : detection_frequency_hz;
  double const level = request.stimulus_dbm.value_or(vna.level.ranges.empty() ? 0 : vna.level.ranges.front().max);
  Values settings{{vna.select.id, Value{choice->id}},
                  {vna.start.id, Value{frequency}},
                  {vna.stop.id, Value{frequency}},
                  {vna.points.id, Value{std::int64_t{2}}},
                  {vna.bandwidth.id, Value{detection_if_bandwidth_hz}},
                  {vna.level.id, Value{level}}};
  if (vna.average.has_value()) {
    settings.emplace_back(vna.average->id, Value{std::int64_t{1}});
  }
  double const user_average = std::exchange(average, 1.0);
  if (auto const written = write(vna_entry, std::move(settings)); !written) {
    return written;
  }

  std::vector<std::vector<std::optional<Complex>>> measurements;
  std::map<unsigned, std::string> standards;
  for (unsigned port = 1; port <= count; ++port) {
    standards[port] = "open";
  }
  for (unsigned shorted = 0; shorted <= count; ++shorted) {
    if (auto const ready = step(shorted == 0 ? std::string{"detecting ports: all open"}
                                             : std::format("detecting ports: LibreCAL port {} short", shorted));
        !ready) {
      return ready;
    }
    if (shorted > 0) {
      standards = {{shorted, "short"}};
      if (shorted > 1) {
        standards[shorted - 1] = "open";
      }
    }
    switched = true;
    if (auto const done = switch_ports(standards); !done) {
      return done;
    }
    auto const frame = sweep();
    if (!frame) {
      return std::unexpected(frame.error());
    }
    auto &measurement = measurements.emplace_back(vna.ports);
    for (unsigned port = 1; port <= vna.ports; ++port) {
      if (auto const values = channel_of(**frame, port, port); !values.empty()) {
        measurement[port - 1] = values.front();
      }
    }
  }
  standards.clear();
  for (unsigned port = 1; port <= count; ++port) {
    standards[port] = "none";
  }
  if (auto const done = switch_ports(standards); !done) {
    return done;
  }

  auto const detected = measure::detect_ports(measurements);
  for (auto [index, port] : enumerate(detected)) {
    auto const slot = static_cast<std::size_t>(index);
    if (request.automatic[slot]) {
      request.ports[slot] = port.ecal_port;
      deviations[std::to_string(index + 1)] = port.deviations;
    }
  }
  logging::server_log(device::Level::info,
                      "calibration " + run->operation + ": port deviations " + deviations.dump());
  average = user_average;
  return {};
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): the steps of one sequence, each with its error return
Result<measure::CalibrationInput> DeviceManager::Impl::Sequence::measure_standards() {
  measure::CalibrationInput input;
  std::vector<unsigned> used;
  for (auto [index, port] : enumerate(request.ports)) {
    if (port.has_value()) {
      used.push_back(static_cast<unsigned>(index + 1));
      input.ports.push_back({.vna_port = used.back(), .ecal_port = *port, .open = {}, .shorted = {}, .load = {},
                             .raw_open = {}, .raw_short = {}, .raw_load = {}});
    }
  }
  if (auto const ready = step("reading coefficients"); !ready) {
    return std::unexpected(ready.error());
  }
  if (request.set.has_value()) {
    if (auto const done = write(ecal_entry, {{ecal.set, Value{*request.set}}}); !done) {
      return std::unexpected(done.error());
    }
  }

  auto const table = [&](std::string const &name, std::size_t width) -> Result<measure::Coefficient> {
    auto const id = ecal.table(name);
    if (!id.has_value()) {
      return failed(Code::unsupported, "the calibration module has no coefficient " + name);
    }
    auto const values = read(ecal_entry, {*id});
    if (!values) {
      return std::unexpected(values.error());
    }
    Value const *const value = value_in(*values, *id);
    auto const *const rows = value == nullptr ? nullptr : std::get_if<device::Table>(value);
    if (rows == nullptr || rows->rows.empty()) {
      return failed(Code::device_error, "the coefficient set has no " + name);
    }
    measure::Coefficient out;
    for (auto const &row : rows->rows) {
      std::vector<double> cells;
      for (auto const &cell : row) {
        if (auto const *number = std::get_if<double>(&cell); number != nullptr) {
          cells.push_back(*number);
        }
      }
      if (cells.size() != 1 + (2 * width)) {
        return failed(Code::device_error, "the coefficient " + name + " has another shape");
      }
      out.frequencies_hz.push_back(cells[0]);
      for (std::size_t index = 1; index < cells.size(); index += 2) {
        out.values.emplace_back(cells[index], cells[index + 1]);
      }
    }
    return out;
  };
  for (auto &port : input.ports) {
    for (auto const &[slot, standard] : {std::pair{&port.open, "open"}, std::pair{&port.shorted, "short"},
                                         std::pair{&port.load, "load"}}) {
      auto read_table = table(std::format("p{}_{}", port.ecal_port, standard), 1);
      if (!read_table) {
        return std::unexpected(read_table.error());
      }
      *slot = std::move(*read_table);
    }
  }
  for (auto [first, port] : enumerate(input.ports)) {
    for (auto const &other : input.ports | std::views::drop(first + 1)) {
      auto read_table = table(std::format("p{}{}_through", std::min(port.ecal_port, other.ecal_port),
                                          std::max(port.ecal_port, other.ecal_port)),
                              4);
      if (!read_table) {
        return std::unexpected(read_table.error());
      }
      input.throughs.push_back({.first = port.vna_port, .second = other.vna_port, .through = std::move(*read_table),
                                .raw_s11 = {}, .raw_s21 = {}, .raw_s12 = {}, .raw_s22 = {}});
    }
  }

  auto const take = [&](std::string const &note, std::map<unsigned, std::string> const &standards) -> Result<Frame> {
    if (auto const ready = step(note); !ready) {
      return std::unexpected(ready.error());
    }
    switched = true;
    if (auto const done = switch_ports(standards); !done) {
      return std::unexpected(done.error());
    }
    auto frame = sweep();
    if (!frame) {
      return frame;
    }
    if ((*frame)->x.unit != "Hz") {
      return failed(Code::invalid_argument, "the VNA is not sweeping over frequency");
    }
    for (unsigned receiving : used) {
      for (unsigned driven : used) {
        if (channel_of(**frame, receiving, driven).empty()) {
          return failed(Code::device_error, std::format("the VNA's sweep has no s{}{}", receiving, driven));
        }
      }
    }
    return frame;
  };

  for (std::string const standard : {"open", "short", "load"}) {
    std::map<unsigned, std::string> standards;
    for (auto const &port : input.ports) {
      standards[port.ecal_port] = standard;
    }
    auto const frame = take("measuring " + standard, standards);
    if (!frame) {
      return std::unexpected(frame.error());
    }
    for (auto &port : input.ports) {
      std::vector<Complex> &raw = standard == "load" ? port.raw_load
                                  : standard == "open" ? port.raw_open // NOLINT(readability-avoid-nested-conditional-operator): one of three
                                                       : port.raw_short;
      raw = channel_of(**frame, port.vna_port, port.vna_port);
      input.frequencies_hz = frequencies_of(**frame, raw.size());
    }
  }
  for (auto const &port : input.ports) {
    if (std::ranges::equal(port.raw_open, port.raw_short, [](Complex const &open, Complex const &shorted) {
          return std::abs(open - shorted) < standards_seen;
        })) {
      return failed(Code::device_error, std::format("VNA port {} does not see the standards of LibreCAL port {}",
                                                    port.vna_port, port.ecal_port));
    }
  }
  for (auto &thru : input.throughs) {
    auto const ecal_of = [&](unsigned vna_port) {
      return std::ranges::find(input.ports, vna_port, &measure::PortStandards::vna_port)->ecal_port;
    };
    unsigned const low = std::min(ecal_of(thru.first), ecal_of(thru.second));
    unsigned const high = std::max(ecal_of(thru.first), ecal_of(thru.second));
    std::map<unsigned, std::string> standards;
    for (auto const &port : input.ports) {
      if (port.ecal_port != low && port.ecal_port != high) {
        standards[port.ecal_port] = "none";
      }
    }
    standards[low] = "through" + std::to_string(high);
    auto const frame = take(std::format("measuring through {}-{}", thru.first, thru.second), standards);
    if (!frame) {
      return std::unexpected(frame.error());
    }
    thru.raw_s11 = channel_of(**frame, thru.first, thru.first);
    thru.raw_s21 = channel_of(**frame, thru.second, thru.first);
    thru.raw_s12 = channel_of(**frame, thru.first, thru.second);
    thru.raw_s22 = channel_of(**frame, thru.second, thru.second);
  }
  return input;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): the steps of one sequence, each with its error return
Result<nlohmann::json> DeviceManager::Impl::Sequence::calibrate() {
  std::vector<device::Id> ids{vna.select.id, vna.start.id, vna.stop.id, vna.points.id, vna.bandwidth.id,
                              vna.level.id, vna.continuous.id};
  if (vna.average.has_value()) {
    ids.push_back(vna.average->id);
  }
  auto held = read(vna_entry, ids);
  if (!held) {
    return std::unexpected(held.error());
  }
  before = std::move(*held);
  if (vna.average.has_value()) {
    average = number_in(before, vna.average->id).value_or(1);
  }

  bool const automatic = std::ranges::contains(request.automatic, true);
  auto const assigned = static_cast<std::size_t>(std::ranges::count_if(
      iota(std::size_t{0}, request.ports.size()), [&](std::size_t port) {
        return request.automatic[port] || request.ports[port].has_value();
      }));
  std::size_t const measuring = request.detect_only ? 0 : 4 + (assigned * (assigned - (assigned > 0 ? 1 : 0)) / 2);
  steps = std::max<std::size_t>((automatic ? ecal.ports.size() + 1 : 0) + measuring, 1);
  if (auto const written = write(vna_entry, {{vna.continuous.id, Value{false}}}); !written) {
    return std::unexpected(written.error());
  }
  if (automatic) {
    if (auto const done = detect(); !done) {
      return std::unexpected(done.error());
    }
  }

  nlohmann::json ports = nlohmann::json::array();
  for (auto [index, port] : enumerate(request.ports)) {
    ports.push_back({{"port", index + 1}, {"ecal_port", port.has_value() ? nlohmann::json(*port) : nlohmann::json()}});
  }
  auto const problem = measure::check_assignment(request.ports);
  nlohmann::json result{{"ports", std::move(ports)}, {"deviations", deviations},
                        {"problem", problem.has_value() ? nlohmann::json(*problem) : nlohmann::json()}};
  if (request.detect_only) {
    return result;
  }
  if (problem.has_value()) {
    return failed(Code::invalid_argument, *problem);
  }

  // The user's sweep again, over every excitation the calibrated ports need.
  std::vector<unsigned> used;
  for (auto [index, port] : enumerate(request.ports)) {
    if (port.has_value()) {
      used.push_back(static_cast<unsigned>(index + 1));
    }
  }
  device::Choice const *const choice = choice_with(vna.select, used);
  if (choice == nullptr) {
    return failed(Code::unsupported, "the VNA measures no set of S-parameters of these ports");
  }
  Values settings;
  for (auto const &[id, value] : before) {
    if (id != vna.continuous.id) {
      settings.emplace_back(id, id == vna.select.id ? Value{choice->id} : value);
    }
  }
  if (auto const written = write(vna_entry, std::move(settings)); !written) {
    return std::unexpected(written.error());
  }

  auto input = measure_standards();
  if (!input) {
    return std::unexpected(input.error());
  }
  auto correction = measure::Calibration::solve(*input);
  if (!correction) {
    return failed(Code::device_error, correction.error());
  }
  double const level = number_in(before, vna.level.id).value_or(0);
  nlohmann::json file = input_json(*input);
  {
    std::scoped_lock const lock{manager.mutex};
    file.update({{"format", file_format}, {"version", 1}, {"vna_serial", vna_entry->serial},
                 {"ecal_serial", ecal_entry->serial}, {"level_dbm", level},
                 {"set", request.set.value_or("")},
                 {"time", device::format_iso_utc(std::chrono::system_clock::now())}});
  }
  auto active = std::make_unique<ActiveCalibration>(
      ActiveCalibration{.correction = std::move(*correction), .level_dbm = level, .file = file.dump()});
  result["calibration"] = label_of(*active, std::nullopt);
  {
    std::scoped_lock const lock{manager.mutex};
    if (!vna_entry->ready()) {
      return failed(Code::disconnected, vna_entry->id + " was lost");
    }
    vna_entry->calibration = std::move(active);
    manager.publish_calibration(*vna_entry);
  }
  return result;
}

// Both devices as they were: every port of the module `none`, the VNA's settings back. A lost device is skipped.
// Returns what could not be restored, empty when both are back.
std::string DeviceManager::Impl::Sequence::restore() {
  std::string problem;
  auto const report = [&](Result<void> const &done) {
    if (!done && done.error().code != Code::disconnected) {
      logging::server_log(device::Level::warning, "calibration " + run->operation + ": restoring: " + done.error().message);
      problem += (problem.empty() ? "" : "; ") + done.error().message;
    }
  };
  // The restoring calls must run although the run was cancelled or the other device is gone.
  {
    std::scoped_lock const lock{run->mutex};
    run->cancelled = false;
    run->lost.clear();
  }
  if (switched) {
    Values changes;
    for (auto const &id : ecal.ports) {
      changes.emplace_back(id, Value{std::string{"none"}});
    }
    report(write(ecal_entry, std::move(changes), true));
  }
  if (!before.empty()) {
    report(write(vna_entry, before, true));
  }
  return problem;
}

void DeviceManager::Impl::Sequence::operator()() {
  auto result = calibrate();
  std::string const problem = restore();
  nlohmann::json done{{"operation", run->operation}};
  if (result) {
    done["result"] = std::move(*result);
    if (!problem.empty()) {
      done["restore_problem"] = problem;
    }
  } else {
    if (!problem.empty()) {
      result.error().message += "; restoring the devices failed: " + problem;
    }
    done["error"] = device::to_json(result.error());
  }
  logging::server_log(result ? device::Level::info : device::Level::warning,
                      "calibration " + run->operation + ": " + (result ? "done" : result.error().message));
  {
    std::scoped_lock const lock{manager.mutex};
    for (auto const &entry : {vna_entry, ecal_entry}) {
      if (entry->calibrating == run) {
        entry->calibrating.reset();
      }
    }
    if (vna_entry->runner != nullptr && !vna_entry->dead) {
      vna_entry->runner->unwatch();
    }
    manager.operations.erase(run->operation);
    if (auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
      client->second->queue->push_text(event("operation.done", std::move(done)));
    }
  }
  run->finished = true;
}

namespace {

// The request's fields, or why they are not the protocol's.
std::optional<Request> parse_request(nlohmann::json const &params, unsigned vna_ports, std::size_t ecal_ports,
                                     std::string &why) {
  Request request;
  request.ports.assign(vna_ports, std::nullopt);
  request.automatic.assign(vna_ports, true);
  if (auto const ports = params.find("ports"); ports != params.end()) {
    if (!ports->is_object()) {
      why = "ports is not an object";
      return std::nullopt;
    }
    for (auto const &[key, value] : ports->items()) {
      unsigned port = 0;
      for (unsigned candidate = 1; candidate <= vna_ports; ++candidate) {
        if (key == std::to_string(candidate)) {
          port = candidate;
        }
      }
      if (port == 0) {
        why = "the VNA has no port " + key;
        return std::nullopt;
      }
      if (value.is_number_integer() && value.get<std::int64_t>() >= 1 && std::cmp_less_equal(value.get<std::int64_t>(), ecal_ports)) {
        request.ports[port - 1] = static_cast<unsigned>(value.get<std::uint64_t>());
        request.automatic[port - 1] = false;
      } else if (value == "unused") {
        request.automatic[port - 1] = false;
      } else if (value != "auto") {
        why = "port " + key + " is not auto, unused or a port of the calibration module";
        return std::nullopt;
      }
    }
  }
  if (auto const set = params.find("set"); set != params.end()) {
    if (!set->is_string()) {
      why = "set is not a string";
      return std::nullopt;
    }
    request.set = set->get<std::string>();
  }
  if (auto const stimulus = params.find("stimulus_dbm"); stimulus != params.end()) {
    if (!stimulus->is_number()) {
      why = "stimulus_dbm is not a number";
      return std::nullopt;
    }
    request.stimulus_dbm = stimulus->get<double>();
  }
  if (auto const allow = params.find("allow_unstable"); allow != params.end()) {
    if (!allow->is_boolean()) {
      why = "allow_unstable is not a boolean";
      return std::nullopt;
    }
    request.allow_unstable = allow->get<bool>();
  }
  return request;
}

} // namespace

std::optional<double> fixed_frequency(device::Frame const &raw, device::Schema const &schema) {
  // By the sweep type, not by the axis: a power sweep with equal end levels is zero span, its axis in seconds.
  auto const *const type = value_in(raw.provenance, "sweep.type");
  if (auto const *const name = type == nullptr ? nullptr : std::get_if<std::string>(type); name != nullptr && *name == "power") {
    return number_in(raw.provenance, "sweep.stimulus_frequency");
  }
  auto const *const start = tagged(schema, "spectrum.start");
  return start == nullptr ? std::nullopt : number_in(raw.provenance, start->id);
}

// The `calibration.active` value of a device: the active calibration's label, or what the plugin last reported. The
// cache takes it, and `values`, the values about to go out, get it when they hold the parameter or `announce` asks.
void DeviceManager::Impl::label_calibration(DeviceEntry &entry, device::Values &values, bool announce) {
  auto const *const parameter = tagged(entry.cache.schema, "vna.calibration");
  if (parameter == nullptr) {
    return;
  }
  auto const outgoing = std::ranges::find(values, parameter->id, &std::pair<device::Id, device::Value>::first);
  if (outgoing != values.end()) {
    entry.cache.plugin_calibration = outgoing->second;
  }
  if (entry.calibration == nullptr && !announce) {
    return;
  }
  device::Value value = entry.cache.plugin_calibration;
  if (entry.calibration != nullptr) {
    auto const *const level = tagged(entry.cache.schema, "generator.level");
    value = label_of(*entry.calibration,
                     level == nullptr ? std::nullopt : number_in(entry.cache.values, level->id));
  }
  auto const cached = std::ranges::find(entry.cache.values, parameter->id, &std::pair<device::Id, device::Value>::first);
  bool const differs = cached == entry.cache.values.end() || device::to_json(cached->second) != device::to_json(value);
  merge_values(entry.cache, {{parameter->id, value}}, 0);
  if (outgoing != values.end()) {
    outgoing->second = value;
  } else if (differs || announce) {
    values.emplace_back(parameter->id, value);
  }
}

// Tells the watchers that the correction of a device changed.
void DeviceManager::Impl::publish_calibration(DeviceEntry &entry) {
  device::Values values;
  label_calibration(entry, values, true);
  if (!values.empty()) {
    push_to_watchers(entry, values_event(entry, values, entry.cache.settings_sequence));
  }
}

// The frame the clients get: a running calibration collects the raw one; an active calibration corrects it.
std::shared_ptr<device::Frame const> DeviceManager::Impl::calibrate_frame(DeviceEntry &entry,
                                                                          std::shared_ptr<device::Frame const> const &raw) {
  if (entry.calibrating != nullptr && entry.calibrating->vna == entry.id) {
    std::scoped_lock const lock{entry.calibrating->mutex};
    entry.calibrating->frame = raw;
    entry.calibrating->arrived = std::chrono::steady_clock::now();
    entry.calibrating->changed.notify_all();
  }
  if (entry.calibration == nullptr || raw->channels.empty() ||
      !std::holds_alternative<std::vector<std::complex<float>>>(raw->channels.front().data)) {
    return raw;
  }
  auto const provenance = [&](std::string_view tag) -> std::optional<double> {
    auto const *const parameter = tagged(entry.cache.schema, tag);
    return parameter == nullptr ? std::nullopt : number_in(raw->provenance, parameter->id);
  };
  std::optional<double> const fixed = fixed_frequency(*raw, entry.cache.schema);
  auto corrected = std::make_shared<device::Frame>(*raw);
  auto const what = entry.calibration->correction.apply(*corrected, fixed);
  if (auto const *const parameter = tagged(entry.cache.schema, "vna.calibration"); parameter != nullptr) {
    std::string label = label_of(*entry.calibration, provenance("generator.level"));
    if (what == measure::Corrected::missing_parameter || what == measure::Corrected::no_frequency) {
      label += " · not applied";
    }
    auto const held = std::ranges::find(corrected->provenance, parameter->id, &std::pair<device::Id, device::Value>::first);
    if (held == corrected->provenance.end()) {
      corrected->provenance.emplace_back(parameter->id, device::Value{std::move(label)});
    } else {
      held->second = std::move(label);
    }
  }
  return corrected;
}

// calibration.detect, run, clear, save and load; `device` is the VNA.
// ponytail: save and load do their file, JSON and solving under the manager mutex, a few ten ms for 4501 points; on the
// worker pool if frames of other devices must not wait for it
// One handler, the refusals in the order the protocol gives them.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void DeviceManager::Impl::do_calibration(ClientId const &client, std::weak_ptr<Client> const &who,
                                         nlohmann::json const &id, std::string const &method, // NOLINT(bugprone-easily-swappable-parameters)
                                         std::string const &device_id, nlohmann::json const &params,
                                         RequestLog const &log) {
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    std::erase_if(calibrations, [](auto const &held) { return held.first->finished.load(); });
    auto const found = devices.find(device_id);
    auto const refuse_with = [&](std::string const &code, std::string message) {
      answered = refuse(who, id, code, std::move(message), log);
    };
    auto const answer = [&](nlohmann::json result) {
      answered = queue_answer(queue_of(who), client, id, std::move(result), log);
    };
    [&] { // NOLINT(readability-function-cognitive-complexity): one request, a return per refusal
      if (found == devices.end() || !found->second->ready()) {
        refuse_with("no_such_device", "there is no device " + device_id);
        return;
      }
      auto const entry = found->second;
      auto const vna = Vna::of(entry->cache.schema);
      if (!vna.has_value()) {
        refuse_with("unsupported", device_id + " is not a network analyzer in its current mode");
        return;
      }
      if (method == "calibration.save") {
        if (entry->calibration == nullptr) {
          refuse_with("bad_request", "there is no calibration");
          return;
        }
        std::string const &file = entry->calibration->file;
        if (!entry->serial.empty()) {
          std::ofstream saved{saved_path(entry->serial), std::ios::binary | std::ios::trunc};
          saved << file;
          if (!saved.flush()) {
            refuse_with("io_error", "the calibration could not be written to " + saved_path(entry->serial).string());
            return;
          }
        }
        device::Bytes bytes;
        std::ranges::transform(file, std::back_inserter(bytes), [](char byte) { return static_cast<std::byte>(byte); });
        answer({{"file", device::to_json(device::Value{std::move(bytes)})}});
        return;
      }

      if (entry->controller != client) {
        refuse_with("not_controller", "the caller does not control " + device_id);
        return;
      }
      if (entry->calibrating != nullptr) {
        refuse_with("busy", device_id + " is being calibrated");
        return;
      }
      if (method == "calibration.clear") {
        entry->calibration.reset();
        publish_calibration(*entry);
        answer(nlohmann::json::object());
        return;
      }
      if (method == "calibration.load") {
        std::string text;
        if (auto const file = params.find("file"); file != params.end()) {
          auto const decoded = device::value_from_json(*file, device::Type::bytes);
          if (!decoded.has_value()) {
            refuse_with("bad_request", decoded.error().message);
            return;
          }
          for (std::byte const byte : std::get<device::Bytes>(decoded.value())) {
            text += static_cast<char>(byte);
          }
        } else {
          std::error_code missing;
          auto const path = saved_path(entry->serial);
          auto const size = std::filesystem::file_size(path, missing);
          if (entry->serial.empty() || missing) {
            refuse_with("bad_request", "there is no saved calibration of " + device_id);
            return;
          }
          if (size <= max_file_bytes) {
            std::ifstream saved{path, std::ios::binary};
            text.assign(std::istreambuf_iterator<char>{saved}, {});
          } else {
            text.resize(size);
          }
        }
        if (text.size() > max_file_bytes) {
          refuse_with("bad_request", "the calibration file is too large");
          return;
        }
        auto const json = nlohmann::json::parse(text, nullptr, false);
        auto const level = json.is_object() ? json.find("level_dbm") : json.end();
        auto const serial = json.is_object() ? json.find("vna_serial") : json.end();
        if (!json.is_object() || json.value("format", nlohmann::json()) != nlohmann::json(file_format) ||
            json.value("version", nlohmann::json()) != 1 || level == json.end() || !level->is_number() ||
            serial == json.end() || !serial->is_string()) {
          refuse_with("bad_request", "the file is not a calibration");
          return;
        }
        bool const force = params.value("force", nlohmann::json()) == true;
        if (*serial != entry->serial && !force) {
          refuse_with("bad_request", "the calibration belongs to the VNA " + serial->get<std::string>());
          return;
        }
        auto const input = read_input(json);
        if (!input.has_value()) {
          refuse_with("bad_request", "the calibration file is damaged");
          return;
        }
        auto correction = measure::Calibration::solve(*input);
        if (!correction) {
          refuse_with("bad_request", correction.error());
          return;
        }
        entry->calibration = std::make_unique<ActiveCalibration>(ActiveCalibration{
            .correction = std::move(*correction), .level_dbm = level->get<double>(), .file = std::move(text)});
        publish_calibration(*entry);
        answer({{"calibration", label_of(*entry->calibration, std::nullopt)}});
        return;
      }

      auto const named = params.find("ecal");
      if (named == params.end() || !named->is_string()) {
        refuse_with("bad_request", "there is no ecal");
        return;
      }
      auto const other = devices.find(named->get<std::string>());
      if (other == devices.end() || !other->second->ready()) {
        refuse_with("no_such_device", "there is no device " + named->get<std::string>());
        return;
      }
      auto const module = other->second;
      auto const ecal = Ecal::of(module->cache.schema);
      if (!ecal.has_value()) {
        refuse_with("unsupported", module->id + " is not a calibration module");
        return;
      }
      if (module->controller != client) {
        refuse_with("not_controller", "the caller does not control " + module->id);
        return;
      }
      if (module->calibrating != nullptr) {
        refuse_with("busy", module->id + " is in use by a calibration");
        return;
      }
      std::string why;
      auto request = parse_request(params, vna->ports, ecal->ports.size(), why);
      if (!request.has_value()) {
        refuse_with("bad_request", why);
        return;
      }
      request->detect_only = method == "calibration.detect";

      auto run = std::make_shared<CalibrationRun>();
      run->client = client;
      run->vna = entry->id;
      run->operation = "o" + std::to_string(next_operation++);
      auto operation = std::make_shared<Operation>();
      operation->id = run->operation;
      operation->client = client;
      operation->device = entry->id;
      operation->calibration = run;
      operations.emplace(operation->id, std::move(operation));
      entry->calibrating = run;
      module->calibrating = run;
      entry->runner->watch(); // the sweeps run while the device is watched
      // The answer is queued before the thread can report progress: the thread needs the mutex for that.
      answer({{"operation", run->operation}});
      calibrations.emplace_back(
          run, std::jthread{Sequence{*this, run, entry, module, *vna, *ecal, std::move(*request)}});
    }();
  }
  write_answer(answered);
}

// Cancels every running calibration and waits for its thread, which restores the devices.
void DeviceManager::Impl::stop_calibrations() {
  decltype(calibrations) running;
  {
    std::scoped_lock const lock{mutex};
    running.swap(calibrations);
  }
  for (auto const &[run, thread] : running) {
    run->cancel();
  }
}

} // namespace rfbench::server
