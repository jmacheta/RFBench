#include <algorithm>
#include <cmath>
#include <complex>
#include <format>
#include <ranges>
#include <utility>
#include <variant>

#include "calibration_internal.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::server {

// What both calibration sequences do on the VNA: its settings held and put back, progress and single sweeps.
class DeviceManager::Impl::VnaSweeps {
public:
  using Entry = JobCalls::Entry;

  VnaSweeps(DeviceManager::Impl &manager, std::shared_ptr<Job> run, Entry vna_entry, Vna vna)
      : calls(manager, std::move(run)), vna_entry(std::move(vna_entry)), vna(std::move(vna)) {}

  // The values restore() writes back; what the device cannot say cannot be written back.
  void keep(Values held) {
    std::erase_if(held, [](auto const &one) { return std::holds_alternative<std::monostate>(one.second); });
    before = std::move(held);
  }

  // The progress event of the step that starts.
  void progress(std::string const &note) {
    calls.tell_client(
        "operation.progress",
        {{"operation", calls.run->operation}, {"fraction", static_cast<double>(steps_done) / static_cast<double>(steps)}, {"note", note}});
    ++steps_done;
  }

  // A sweep that was under way is discarded and armed again.
  Result<Frame> sweep() {
    auto const settings = calls.read(vna_entry, {vna.points.id, vna.bandwidth.id});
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
        device::Lock const lock{calls.run->mutex};
        calls.run->frame.reset();
      }
      auto const armed = calls.call<Values>(vna_entry, When::running,
                                            [&](device::DeviceRunner &runner, auto done) { runner.run(vna.single_sweep, {}, std::move(done)); });
      if(!armed) {
        return std::unexpected(armed.error());
      }
      device::Lock lock{calls.run->mutex};
      if(!calls.run->changed.wait_until(lock, deadline, [&]() RFBENCH_REQUIRES(calls.run->mutex) {
           return calls.run->frame != nullptr || calls.stopped_locked().has_value();
         })) {
        return failed(Code::timeout, "the VNA delivered no sweep");
      }
      if(auto error = calls.stopped_locked(); error.has_value()) {
        return std::unexpected(std::move(*error));
      }
      Frame frame = std::exchange(calls.run->frame, nullptr);
      // The frame's times may be another machine's clock, so only their difference counts.
      auto const lasted = std::max(frame->time - frame->time_start, std::chrono::system_clock::duration::zero());
      if(calls.run->arrived - lasted < answered) {
        continue;
      }
      if(!frame->complete) {
        return failed(Code::device_error, "the VNA's sweep is incomplete");
      }
      return frame;
    }
  }

  // Writes the VNA's settings back, through calls.restore_with().
  void restore(auto const &report) {
    if(!before.empty()) {
      report(calls.write(vna_entry, before, Accept::exact, When::restoring));
    }
  }

  JobCalls calls;
  Entry const vna_entry;
  Vna const vna;
  Values before;
  double average = 1; // sweeps per frame
  std::size_t steps = 1;

private:
  std::size_t steps_done = 0;
};

class DeviceManager::Impl::EcalSequence {
public:
  using Entry = JobCalls::Entry;

  EcalSequence(VnaSweeps sweeps, Entry ecal_entry, Ecal ecal, ModuleRequest request)
      : sweeps(std::move(sweeps)), ecal_entry(std::move(ecal_entry)), ecal(std::move(ecal)), request(std::move(request)) {}

  void operator()();

private:
  // A through names its lower port only, the other follows.
  Result<void> switch_ports(std::map<unsigned, std::string> const &standards) {
    Values changes;
    for(auto const &[port, standard] : standards) {
      RFBENCH_ASSERT(port >= 1 && port <= ecal.ports.size());
      changes.emplace_back(ecal.ports[port - 1], Value{standard});
    }
    return taken(sweeps.calls.write(ecal_entry, std::move(changes), Accept::exact));
  }

  // The temperature, then the progress event of the step that starts.
  Result<void> step(std::string const &note) {
    if(ecal.stable.has_value() && !request.allow_unstable) {
      auto const values = sweeps.calls.read(ecal_entry, {*ecal.stable});
      if(!values) {
        return std::unexpected(values.error());
      }
      Value const *const stable = device::find_value(*values, *ecal.stable);
      auto const *const held = stable == nullptr ? nullptr : std::get_if<bool>(stable);
      if(held == nullptr || !*held) {
        return failed(Code::busy, "the calibration module's temperature is not stable");
      }
    }
    sweeps.progress(note);
    return {};
  }

  Result<void> detect();
  Result<measure::Coefficient> coefficient(std::string const &name, std::size_t width);
  Result<void> read_coefficients(measure::CalibrationInput &input);
  Result<Frame> take(std::string const &note, std::map<unsigned, std::string> const &standards, measure::CalibrationInput const &input);
  Result<void> measure_reflections(measure::CalibrationInput &input);
  Result<void> measure_throughs(measure::CalibrationInput &input);
  Result<measure::CalibrationInput> measure_standards();
  Result<nlohmann::json> calibrate();
  [[nodiscard]] std::string restore();

  VnaSweeps sweeps;
  Entry ecal_entry;
  Ecal ecal;
  ModuleRequest request;

  bool switched = false; // the module's standards were touched
  nlohmann::json deviations = nlohmann::json::object();
};

// One standard of a manual calibration, which the user has connected.
class DeviceManager::Impl::ManualStepSequence {
public:
  ManualStepSequence(VnaSweeps sweeps, std::shared_ptr<ManualCalibration> session, std::string step)
      : sweeps(std::move(sweeps)), session(std::move(session)), step(std::move(step)) {}

  void operator()();

private:
  Result<nlohmann::json> measure_step();

  VnaSweeps sweeps;
  std::shared_ptr<ManualCalibration> session;
  std::string step;
};

// NOLINTNEXTLINE(readability-function-cognitive-complexity): the steps of one sequence, each with its error return
Result<void> DeviceManager::Impl::EcalSequence::detect() {
  auto const count = static_cast<unsigned>(ecal.ports.size());
  std::vector<unsigned> all;
  for(unsigned port = 1; port <= sweeps.vna.ports; ++port) {
    all.push_back(port);
  }
  device::Choice const *choice = choice_with(sweeps.vna.select, all);
  if(choice == nullptr) { // no choice excites every port: each is measured by the choice with the most parameters
    choice = &*std::ranges::max_element(sweeps.vna.select.choices, {}, [](auto const &one) { return one.tag_value.size(); });
  }
  double const lowest = sweeps.vna.start.ranges.empty() ? 0 : sweeps.vna.start.ranges.front().min;
  double const frequency = lowest > 0 ? lowest : detection_frequency_hz;
  double const level = request.stimulus_dbm.value_or(sweeps.vna.level.ranges.empty() ? 0 : sweeps.vna.level.ranges.front().max);
  Values settings{{sweeps.vna.select.id, Value{choice->id}},
                  {sweeps.vna.start.id, Value{frequency}},
                  {sweeps.vna.stop.id, Value{frequency}},
                  {sweeps.vna.points.id, Value{std::int64_t{2}}},
                  {sweeps.vna.bandwidth.id, Value{detection_if_bandwidth_hz}},
                  {sweeps.vna.level.id, Value{level}}};
  if(sweeps.vna.average.has_value()) {
    settings.emplace_back(sweeps.vna.average->id, Value{std::int64_t{1}});
  }
  double const user_average = std::exchange(sweeps.average, 1.0);
  if(auto const written = sweeps.calls.write(sweeps.vna_entry, std::move(settings), Accept::exact); !written) {
    return taken(written);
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
    auto const frame = sweeps.sweep();
    if(!frame) {
      return std::unexpected(frame.error());
    }
    auto &measurement = measurements.emplace_back(sweeps.vna.ports);
    for(unsigned port = 1; port <= sweeps.vna.ports; ++port) {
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
  logging::server_log(device::Level::info, "calibration " + sweeps.calls.run->operation + ": port deviations " + deviations.dump());
  sweeps.average = user_average;
  return {};
}

Result<measure::Coefficient> DeviceManager::Impl::EcalSequence::coefficient(std::string const &name, std::size_t width) {
  auto const id = ecal.table(name);
  if(!id.has_value()) {
    return failed(Code::unsupported, "the calibration module has no coefficient " + name);
  }
  auto const values = sweeps.calls.read(ecal_entry, {*id});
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

// Each port's one-port standards, then each pair's through.
Result<void> DeviceManager::Impl::EcalSequence::read_coefficients(measure::CalibrationInput &input) {
  if(auto const ready = step("reading coefficients"); !ready) {
    return ready;
  }
  if(request.set.has_value()) {
    if(auto const done = sweeps.calls.write(ecal_entry, {{ecal.set, Value{*request.set}}}, Accept::exact); !done) {
      return taken(done);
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

// The sweep has every S-parameter between the calibrated ports.
Result<Frame> DeviceManager::Impl::EcalSequence::take(std::string const &note, std::map<unsigned, std::string> const &standards,
                                                      measure::CalibrationInput const &input) {
  if(auto const ready = step(note); !ready) {
    return std::unexpected(ready.error());
  }
  switched = true;
  if(auto const done = switch_ports(standards); !done) {
    return std::unexpected(done.error());
  }
  auto frame = sweeps.sweep();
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

// On every port at once; a port that reads open and short alike is not connected.
Result<void> DeviceManager::Impl::EcalSequence::measure_reflections(measure::CalibrationInput &input) {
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

// The other ports of the module are switched off.
Result<void> DeviceManager::Impl::EcalSequence::measure_throughs(measure::CalibrationInput &input) {
  for(auto &thru : input.throughs) {
    auto const ecal_of = [&](unsigned vna_port) { return std::ranges::find(input.ports, vna_port, &measure::PortStandards::vna_port)->ecal_port; };
    unsigned const low = std::min(ecal_of(thru.first), ecal_of(thru.second));
    unsigned const high = std::max(ecal_of(thru.first), ecal_of(thru.second));
    RFBENCH_ASSERT(low < high && high <= ecal.ports.size());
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

Result<measure::CalibrationInput> DeviceManager::Impl::EcalSequence::measure_standards() {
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
Result<nlohmann::json> DeviceManager::Impl::EcalSequence::calibrate() {
  RFBENCH_ASSERT(ecal_entry != nullptr && request.automatic.size() == request.ports.size());
  std::vector<device::Id> ids{sweeps.vna.select.id,    sweeps.vna.start.id, sweeps.vna.stop.id,      sweeps.vna.points.id,
                              sweeps.vna.bandwidth.id, sweeps.vna.level.id, sweeps.vna.continuous.id};
  if(sweeps.vna.average.has_value()) {
    ids.push_back(sweeps.vna.average->id);
  }
  auto held = sweeps.calls.read(sweeps.vna_entry, ids);
  if(!held) {
    return std::unexpected(held.error());
  }
  sweeps.keep(std::move(*held));
  if(sweeps.vna.average.has_value()) {
    sweeps.average = number_in(sweeps.before, sweeps.vna.average->id).value_or(1);
  }

  bool const automatic = std::ranges::contains(request.automatic, true);
  auto const assigned = static_cast<std::size_t>(std::ranges::count_if(
      iota(std::size_t{0}, request.ports.size()), [&](std::size_t port) { return request.automatic[port] || request.ports[port].has_value(); }));
  std::size_t const measuring = request.detect_only ? 0 : 4 + (assigned * (assigned - (assigned > 0 ? 1 : 0)) / 2);
  sweeps.steps = std::max<std::size_t>((automatic ? ecal.ports.size() + 1 : 0) + measuring, 1);
  if(auto const written = sweeps.calls.write(sweeps.vna_entry, {{sweeps.vna.continuous.id, Value{false}}}, Accept::exact); !written) {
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
  device::Choice const *const choice = choice_with(sweeps.vna.select, used);
  if(choice == nullptr) {
    return failed(Code::unsupported, "the VNA measures no set of S-parameters of these ports");
  }
  Values settings;
  for(auto const &[id, value] : sweeps.before) {
    if(id != sweeps.vna.continuous.id) {
      settings.emplace_back(id, id == sweeps.vna.select.id ? Value{choice->id} : value);
    }
  }
  if(auto const written = sweeps.calls.write(sweeps.vna_entry, std::move(settings), Accept::exact); !written) {
    return std::unexpected(written.error());
  }

  auto input = measure_standards();
  if(!input) {
    return std::unexpected(input.error());
  }
  double const level = number_in(sweeps.before, sweeps.vna.level.id).value_or(0);
  nlohmann::json about{{"set", request.set.value_or("")}};
  {
    device::Lock const lock{sweeps.calls.manager.mutex};
    about.update({{"vna_serial", sweeps.vna_entry->serial}, {"ecal_serial", ecal_entry->serial}});
  }
  auto active = make_calibration(*input, level, about);
  if(!active) {
    return failed(Code::device_error, active.error());
  }
  result["calibration"] = label_of(**active, std::nullopt);
  {
    device::Lock const lock{sweeps.calls.manager.mutex};
    if(!sweeps.vna_entry->ready()) {
      return failed(Code::disconnected, sweeps.vna_entry->id + " was lost");
    }
    sweeps.vna_entry->calibration = std::move(*active);
    sweeps.calls.manager.publish_calibration(*sweeps.vna_entry);
  }
  return result;
}

// The user has connected it; the VNA sweeps it once.
Result<nlohmann::json> DeviceManager::Impl::ManualStepSequence::measure_step() {
  std::vector<device::Id> ids{sweeps.vna.select.id, sweeps.vna.continuous.id};
  if(sweeps.vna.average.has_value()) {
    ids.push_back(sweeps.vna.average->id);
  }
  auto held = sweeps.calls.read(sweeps.vna_entry, ids);
  if(!held) {
    return std::unexpected(held.error());
  }
  if(sweeps.vna.average.has_value()) {
    sweeps.average = number_in(*held, sweeps.vna.average->id).value_or(1);
  }
  Values kept;
  for(auto const &[id, value] : *held) {
    if(id == sweeps.vna.select.id || id == sweeps.vna.continuous.id) {
      kept.emplace_back(id, value);
    }
  }
  sweeps.keep(std::move(kept));
  auto const step_of = std::ranges::find(session->steps, step, &ManualStep::id);
  RFBENCH_ASSERT(step_of != session->steps.end()); // manual_measure() refuses any other
  device::Choice const *const choice = choice_with(sweeps.vna.select, session->ports);
  if(choice == nullptr) {
    return failed(Code::unsupported, "the VNA measures no set of S-parameters of these ports");
  }
  if(auto const written =
         sweeps.calls.write(sweeps.vna_entry, {{sweeps.vna.continuous.id, Value{false}}, {sweeps.vna.select.id, Value{choice->id}}}, Accept::exact);
     !written) {
    return std::unexpected(written.error());
  }
  sweeps.progress("measuring " + step_of->id);
  auto const frame = sweeps.sweep();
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
  device::Lock const lock{sweeps.calls.manager.mutex};
  if(sweeps.vna_entry->manual != session) {
    return failed(Code::cancelled, "the manual calibration was ended");
  }
  session->frequencies = frequencies_of(**frame, raw.front().size());
  session->measured[step_of->id] = std::move(raw);
  return nlohmann::json{{"step", step_of->id}};
}

// Every port of the module `none`, the VNA's settings back. Returns what could not be restored.
std::string DeviceManager::Impl::EcalSequence::restore() {
  return sweeps.calls.restore_with([&](auto const &report) {
    if(switched) {
      Values changes;
      for(auto const &id : ecal.ports) {
        changes.emplace_back(id, Value{std::string{"none"}});
      }
      report(sweeps.calls.write(ecal_entry, std::move(changes), Accept::exact, When::restoring));
    }
    sweeps.restore(report);
  });
}

void DeviceManager::Impl::EcalSequence::operator()() {
  auto result = JobCalls::guarded([this] { return calibrate(); });
  std::string const problem = restore();
  sweeps.calls.finish(std::move(result), problem, {sweeps.vna_entry, ecal_entry});
}

void DeviceManager::Impl::ManualStepSequence::operator()() {
  auto result = JobCalls::guarded([this] { return measure_step(); });
  std::string const problem = sweeps.calls.restore_with([&](auto const &report) { sweeps.restore(report); });
  {
    device::Lock const lock{sweeps.calls.manager.mutex};
    if(sweeps.vna_entry->manual != nullptr && sweeps.vna_entry->manual == session) {
      sweeps.calls.manager.publish_manual(*sweeps.vna_entry); // the step's done mark, before `operation.done`
    }
  }
  sweeps.calls.finish(std::move(result), problem, {sweeps.vna_entry});
}

void DeviceManager::Impl::start_ecal(std::shared_ptr<Job> const &run, std::shared_ptr<DeviceEntry> const &entry,
                                     std::shared_ptr<DeviceEntry> const &module, Vna const &vna, Ecal const &ecal, ModuleRequest request) {
  jobs.emplace_back(run, std::jthread{EcalSequence{VnaSweeps{*this, run, entry, vna}, module, ecal, std::move(request)}});
}

void DeviceManager::Impl::start_manual_step(std::shared_ptr<Job> const &run, std::shared_ptr<DeviceEntry> const &entry, Vna const &vna,
                                            std::string step) {
  jobs.emplace_back(run, std::jthread{ManualStepSequence{VnaSweeps{*this, run, entry, vna}, entry->manual, std::move(step)}});
}

} // namespace rfbench::server
