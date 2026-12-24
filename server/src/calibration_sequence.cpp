// The thread of one calibration operation. With a module it switches the standards, takes one sweep of the VNA per
// standard and computes the error terms; of a manual calibration it takes one standard's sweep. The devices are put back.

#include <algorithm>
#include <cmath>
#include <complex>
#include <format>
#include <mutex>
#include <ranges>
#include <utility>
#include <variant>

#include "calibration_internal.hpp"

#include "rfbench/device/helpers.hpp"

namespace rfbench::server {

// NOLINTNEXTLINE(readability-function-cognitive-complexity): the steps of one sequence, each with its error return
Result<void> DeviceManager::Impl::Sequence::detect() {
  auto const count = static_cast<unsigned>(ecal.ports.size());
  std::vector<unsigned> all;
  for(unsigned port = 1; port <= vna.ports; ++port) {
    all.push_back(port);
  }
  device::Choice const *choice = choice_with(vna.select, all);
  if(choice == nullptr) { // no choice excites every port: each is measured by the choice with the most parameters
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
  if(vna.average.has_value()) {
    settings.emplace_back(vna.average->id, Value{std::int64_t{1}});
  }
  double const user_average = std::exchange(average, 1.0);
  if(auto const written = write(vna_entry, std::move(settings)); !written) {
    return written;
  }

  std::vector<std::vector<std::optional<Complex>>> measurements;
  std::map<unsigned, std::string> standards;
  for(unsigned port = 1; port <= count; ++port) {
    standards[port] = "open";
  }
  for(unsigned shorted = 0; shorted <= count; ++shorted) {
    if(auto const ready =
           step(shorted == 0 ? std::string{"detecting ports: all open"} : std::format("detecting ports: calibration module port {} short", shorted));
       !ready) {
      return ready;
    }
    if(shorted > 0) {
      standards = {{shorted, "short"}};
      if(shorted > 1) {
        standards[shorted - 1] = "open";
      }
    }
    switched = true;
    if(auto const done = switch_ports(standards); !done) {
      return done;
    }
    auto const frame = sweep();
    if(!frame) {
      return std::unexpected(frame.error());
    }
    auto &measurement = measurements.emplace_back(vna.ports);
    for(unsigned port = 1; port <= vna.ports; ++port) {
      if(auto const values = channel_of(**frame, port, port); !values.empty()) {
        measurement[port - 1] = values.front();
      }
    }
  }
  standards.clear();
  for(unsigned port = 1; port <= count; ++port) {
    standards[port] = "none";
  }
  if(auto const done = switch_ports(standards); !done) {
    return done;
  }

  auto const detected = measure::detect_ports(measurements);
  for(auto [index, port] : enumerate(detected)) {
    auto const slot = static_cast<std::size_t>(index);
    if(request.automatic[slot]) {
      request.ports[slot] = port.ecal_port;
      deviations[std::to_string(index + 1)] = port.deviations;
    }
  }
  logging::server_log(device::Level::info, "calibration " + run->operation + ": port deviations " + deviations.dump());
  average = user_average;
  return {};
}

Result<measure::Coefficient> DeviceManager::Impl::Sequence::coefficient(std::string const &name, std::size_t width) {
  auto const id = ecal.table(name);
  if(!id.has_value()) {
    return failed(Code::unsupported, "the calibration module has no coefficient " + name);
  }
  auto const values = read(ecal_entry, {*id});
  if(!values) {
    return std::unexpected(values.error());
  }
  Value const *const value = device::find_value(*values, *id);
  auto const *const rows = value == nullptr ? nullptr : std::get_if<device::Table>(value);
  if(rows == nullptr || rows->rows.empty()) {
    return failed(Code::device_error, "the coefficient set has no " + name);
  }
  measure::Coefficient out;
  for(auto const &row : rows->rows) {
    std::vector<double> cells;
    for(auto const &cell : row) {
      if(auto const *number = std::get_if<double>(&cell); number != nullptr) {
        cells.push_back(*number);
      }
    }
    if(cells.size() != 1 + (2 * width)) {
      return failed(Code::device_error, "the coefficient " + name + " has another shape");
    }
    out.frequencies_hz.push_back(cells[0]);
    for(std::size_t index = 1; index < cells.size(); index += 2) {
      out.values.emplace_back(cells[index], cells[index + 1]);
    }
  }
  return out;
}

// The module's set is chosen and its tables are read: each port's one-port standards, then each pair's through.
Result<void> DeviceManager::Impl::Sequence::read_coefficients(measure::CalibrationInput &input) {
  if(auto const ready = step("reading coefficients"); !ready) {
    return ready;
  }
  if(request.set.has_value()) {
    if(auto const done = write(ecal_entry, {{ecal.set, Value{*request.set}}}); !done) {
      return done;
    }
  }
  for(auto &port : input.ports) {
    for(auto const &[slot, standard] : {std::pair{&port.open, "open"}, std::pair{&port.shorted, "short"}, std::pair{&port.load, "load"}}) {
      auto table = coefficient(std::format("p{}_{}", port.ecal_port, standard), 1);
      if(!table) {
        return std::unexpected(table.error());
      }
      *slot = std::move(*table);
    }
  }
  for(auto [first, port] : enumerate(input.ports)) {
    for(auto const &other : input.ports | std::views::drop(first + 1)) {
      auto table = coefficient(std::format("p{}{}_through", std::min(port.ecal_port, other.ecal_port), std::max(port.ecal_port, other.ecal_port)), 4);
      if(!table) {
        return std::unexpected(table.error());
      }
      input.throughs.push_back({.first = port.vna_port,
                                .second = other.vna_port,
                                .through = std::move(*table),
                                .raw_s11 = {},
                                .raw_s21 = {},
                                .raw_s12 = {},
                                .raw_s22 = {}});
    }
  }
  return {};
}

// The module is switched and the VNA sweeps once; the sweep has every S-parameter between the calibrated ports.
Result<Frame> DeviceManager::Impl::Sequence::take(std::string const &note, std::map<unsigned, std::string> const &standards,
                                                  measure::CalibrationInput const &input) {
  if(auto const ready = step(note); !ready) {
    return std::unexpected(ready.error());
  }
  switched = true;
  if(auto const done = switch_ports(standards); !done) {
    return std::unexpected(done.error());
  }
  auto frame = sweep();
  if(!frame) {
    return frame;
  }
  if((*frame)->x.unit != "Hz") {
    return failed(Code::invalid_argument, "the VNA is not sweeping over frequency");
  }
  for(auto const &receiving : input.ports) {
    for(auto const &driven : input.ports) {
      if(channel_of(**frame, receiving.vna_port, driven.vna_port).empty()) {
        return failed(Code::device_error, std::format("the VNA's sweep has no s{}{}", receiving.vna_port, driven.vna_port));
      }
    }
  }
  return frame;
}

// Open, short and load, each on every port at once; a port that reads open and short alike is not connected.
Result<void> DeviceManager::Impl::Sequence::measure_reflections(measure::CalibrationInput &input) {
  for(std::string const standard : {"open", "short", "load"}) {
    std::map<unsigned, std::string> standards;
    for(auto const &port : input.ports) {
      standards[port.ecal_port] = standard;
    }
    auto const frame = take("measuring " + standard, standards, input);
    if(!frame) {
      return std::unexpected(frame.error());
    }
    for(auto &port : input.ports) {
      std::vector<Complex> &raw = standard == "load"   ? port.raw_load
                                  : standard == "open" ? port.raw_open // NOLINT(readability-avoid-nested-conditional-operator): one of three
                                                       : port.raw_short;
      raw = channel_of(**frame, port.vna_port, port.vna_port);
      input.frequencies_hz = frequencies_of(**frame, raw.size());
    }
  }
  for(auto const &port : input.ports) {
    if(std::ranges::equal(port.raw_open, port.raw_short,
                          [](Complex const &open, Complex const &shorted) { return std::abs(open - shorted) < standards_seen; })) {
      return failed(Code::device_error,
                    std::format("VNA port {} does not see the standards of calibration module port {}", port.vna_port, port.ecal_port));
    }
  }
  return {};
}

// Each pair's through, the other ports of the module switched off.
Result<void> DeviceManager::Impl::Sequence::measure_throughs(measure::CalibrationInput &input) {
  for(auto &thru : input.throughs) {
    auto const ecal_of = [&](unsigned vna_port) { return std::ranges::find(input.ports, vna_port, &measure::PortStandards::vna_port)->ecal_port; };
    unsigned const low = std::min(ecal_of(thru.first), ecal_of(thru.second));
    unsigned const high = std::max(ecal_of(thru.first), ecal_of(thru.second));
    std::map<unsigned, std::string> standards;
    for(auto const &port : input.ports) {
      if(port.ecal_port != low && port.ecal_port != high) {
        standards[port.ecal_port] = "none";
      }
    }
    standards[low] = "through" + std::to_string(high);
    auto const frame = take(std::format("measuring through {}-{}", thru.first, thru.second), standards, input);
    if(!frame) {
      return std::unexpected(frame.error());
    }
    thru.raw_s11 = channel_of(**frame, thru.first, thru.first);
    thru.raw_s21 = channel_of(**frame, thru.second, thru.first);
    thru.raw_s12 = channel_of(**frame, thru.first, thru.second);
    thru.raw_s22 = channel_of(**frame, thru.second, thru.second);
  }
  return {};
}

Result<measure::CalibrationInput> DeviceManager::Impl::Sequence::measure_standards() {
  measure::CalibrationInput input;
  for(auto [index, port] : enumerate(request.ports)) {
    if(port.has_value()) {
      input.ports.push_back({.vna_port = static_cast<unsigned>(index + 1),
                             .ecal_port = *port,
                             .open = {},
                             .shorted = {},
                             .load = {},
                             .raw_open = {},
                             .raw_short = {},
                             .raw_load = {}});
    }
  }
  if(auto const read = read_coefficients(input); !read) {
    return std::unexpected(read.error());
  }
  if(auto const measured = measure_reflections(input); !measured) {
    return std::unexpected(measured.error());
  }
  if(auto const measured = measure_throughs(input); !measured) {
    return std::unexpected(measured.error());
  }
  return input;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): the steps of one sequence, each with its error return
Result<nlohmann::json> DeviceManager::Impl::Sequence::calibrate() {
  std::vector<device::Id> ids{vna.select.id, vna.start.id, vna.stop.id, vna.points.id, vna.bandwidth.id, vna.level.id, vna.continuous.id};
  if(vna.average.has_value()) {
    ids.push_back(vna.average->id);
  }
  auto held = read(vna_entry, ids);
  if(!held) {
    return std::unexpected(held.error());
  }
  before = std::move(*held);
  if(vna.average.has_value()) {
    average = number_in(before, vna.average->id).value_or(1);
  }

  bool const automatic = std::ranges::contains(request.automatic, true);
  auto const assigned = static_cast<std::size_t>(std::ranges::count_if(
      iota(std::size_t{0}, request.ports.size()), [&](std::size_t port) { return request.automatic[port] || request.ports[port].has_value(); }));
  std::size_t const measuring = request.detect_only ? 0 : 4 + (assigned * (assigned - (assigned > 0 ? 1 : 0)) / 2);
  steps = std::max<std::size_t>((automatic ? ecal.ports.size() + 1 : 0) + measuring, 1);
  if(auto const written = write(vna_entry, {{vna.continuous.id, Value{false}}}); !written) {
    return std::unexpected(written.error());
  }
  if(automatic) {
    if(auto const done = detect(); !done) {
      return std::unexpected(done.error());
    }
  }

  nlohmann::json ports = nlohmann::json::array();
  for(auto [index, port] : enumerate(request.ports)) {
    ports.push_back({{"port", index + 1}, {"ecal_port", port.has_value() ? nlohmann::json(*port) : nlohmann::json()}});
  }
  auto const problem = measure::check_assignment(request.ports);
  nlohmann::json result{
      {"ports", std::move(ports)}, {"deviations", deviations}, {"problem", problem.has_value() ? nlohmann::json(*problem) : nlohmann::json()}};
  if(request.detect_only) {
    return result;
  }
  if(problem.has_value()) {
    return failed(Code::invalid_argument, *problem);
  }

  // The user's sweep again, over every excitation the calibrated ports need.
  std::vector<unsigned> used;
  for(auto [index, port] : enumerate(request.ports)) {
    if(port.has_value()) {
      used.push_back(static_cast<unsigned>(index + 1));
    }
  }
  device::Choice const *const choice = choice_with(vna.select, used);
  if(choice == nullptr) {
    return failed(Code::unsupported, "the VNA measures no set of S-parameters of these ports");
  }
  Values settings;
  for(auto const &[id, value] : before) {
    if(id != vna.continuous.id) {
      settings.emplace_back(id, id == vna.select.id ? Value{choice->id} : value);
    }
  }
  if(auto const written = write(vna_entry, std::move(settings)); !written) {
    return std::unexpected(written.error());
  }

  auto input = measure_standards();
  if(!input) {
    return std::unexpected(input.error());
  }
  double const level = number_in(before, vna.level.id).value_or(0);
  nlohmann::json about{{"set", request.set.value_or("")}};
  {
    std::scoped_lock const lock{manager.mutex};
    about.update({{"vna_serial", vna_entry->serial}, {"ecal_serial", ecal_entry->serial}});
  }
  auto active = make_calibration(*input, level, about);
  if(!active) {
    return failed(Code::device_error, active.error());
  }
  result["calibration"] = label_of(**active, std::nullopt);
  {
    std::scoped_lock const lock{manager.mutex};
    if(!vna_entry->ready()) {
      return failed(Code::disconnected, vna_entry->id + " was lost");
    }
    vna_entry->calibration = std::move(*active);
    manager.publish_calibration(*vna_entry);
  }
  return result;
}

// One standard of a manual calibration: the user has connected it, the VNA sweeps it once.
Result<nlohmann::json> DeviceManager::Impl::Sequence::measure_step() {
  std::vector<device::Id> ids{vna.select.id, vna.continuous.id};
  if(vna.average.has_value()) {
    ids.push_back(vna.average->id);
  }
  auto held = read(vna_entry, ids);
  if(!held) {
    return std::unexpected(held.error());
  }
  if(vna.average.has_value()) {
    average = number_in(*held, vna.average->id).value_or(1);
  }
  for(auto const &[id, value] : *held) {
    if(id == vna.select.id || id == vna.continuous.id) {
      before.emplace_back(id, value);
    }
  }
  auto const &session = *request.session;
  auto const step_of = std::ranges::find(session.steps, request.step, &ManualStep::id);
  device::Choice const *const choice = choice_with(vna.select, session.ports);
  if(choice == nullptr) {
    return failed(Code::unsupported, "the VNA measures no set of S-parameters of these ports");
  }
  if(auto const written = write(vna_entry, {{vna.continuous.id, Value{false}}, {vna.select.id, Value{choice->id}}}); !written) {
    return std::unexpected(written.error());
  }
  if(auto const ready = step("measuring " + step_of->id); !ready) {
    return std::unexpected(ready.error());
  }
  auto const frame = sweep();
  if(!frame) {
    return std::unexpected(frame.error());
  }
  if((*frame)->x.unit != "Hz") {
    return failed(Code::invalid_argument, "the VNA is not sweeping over frequency");
  }
  unsigned const first = step_of->first;
  unsigned const second = step_of->second;
  std::vector<std::vector<Complex>> raw;
  if(second == 0) {
    raw = {channel_of(**frame, first, first)};
  } else {
    raw = {channel_of(**frame, first, first), channel_of(**frame, second, first), channel_of(**frame, first, second),
           channel_of(**frame, second, second)};
  }
  if(std::ranges::any_of(raw, [](auto const &one) { return one.empty(); })) {
    return failed(Code::device_error, "the VNA's sweep lacks an S-parameter of " + step_of->id);
  }
  std::scoped_lock const lock{manager.mutex};
  if(vna_entry->manual != request.session) {
    return failed(Code::cancelled, "the manual calibration was ended");
  }
  request.session->frequencies = frequencies_of(**frame, raw.front().size());
  request.session->measured[step_of->id] = std::move(raw);
  return nlohmann::json{{"step", step_of->id}};
}

// Both devices as they were: every port of the module `none`, the VNA's settings back. A lost device is skipped.
// Returns what could not be restored, empty when both are back.
std::string DeviceManager::Impl::Sequence::restore() {
  std::string problem;
  auto const report = [&](Result<void> const &done) {
    if(!done && done.error().code != Code::disconnected) {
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
  if(switched) {
    Values changes;
    for(auto const &id : ecal.ports) {
      changes.emplace_back(id, Value{std::string{"none"}});
    }
    report(write(ecal_entry, std::move(changes), true));
  }
  if(!before.empty()) {
    report(write(vna_entry, before, true));
  }
  return problem;
}

void DeviceManager::Impl::Sequence::operator()() {
  auto result = request.session == nullptr ? calibrate() : measure_step();
  std::string const problem = restore();
  nlohmann::json done{{"operation", run->operation}};
  if(result) {
    done["result"] = std::move(*result);
  } else {
    done["error"] = device::to_json(result.error());
  }
  if(!problem.empty()) {
    done["restore_problem"] = problem;
  }
  logging::server_log(result ? device::Level::info : device::Level::warning,
                      "calibration " + run->operation + ": " + (result ? "done" : result.error().message));
  {
    std::scoped_lock const lock{manager.mutex};
    for(auto const &entry : {vna_entry, ecal_entry}) {
      if(entry != nullptr && entry->calibrating == run) {
        entry->calibrating.reset();
      }
    }
    if(vna_entry->runner != nullptr && !vna_entry->dead) {
      vna_entry->runner->unwatch();
    }
    manager.operations.erase(run->operation);
    if(vna_entry->manual != nullptr && vna_entry->manual == request.session) {
      manager.publish_manual(*vna_entry); // the step's done mark
    }
    if(auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
      client->second->queue->push_text(event("operation.done", std::move(done)));
    }
  }
  run->finished = true;
}

} // namespace rfbench::server
