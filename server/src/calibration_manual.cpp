// A session lives until it is solved, cancelled or a setting it holds changes.

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <utility>

#include "calibration_internal.hpp"

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::server {
namespace {

using measure::StandardKind;
using nlohmann::json;

constexpr std::array<std::string_view, 4> kind_names{"open", "short", "load", "through"}; // by StandardKind

std::string name_of(StandardKind kind) { return std::string{kind_names.at(std::to_underlying(kind))}; }

std::vector<ManualStep> steps_of(std::vector<unsigned> const &ports) {
  std::vector<ManualStep> steps;
  for(unsigned const port : ports) {
    for(auto const kind : {StandardKind::open, StandardKind::shorted, StandardKind::load}) {
      steps.push_back({.id = name_of(kind) + ":" + std::to_string(port), .kind = kind, .first = port});
    }
  }
  for(auto [index, first] : enumerate(ports)) {
    for(unsigned const second : ports | std::views::drop(index + 1)) {
      steps.push_back({.id = std::format("through:{}-{}", first, second), .kind = StandardKind::through, .first = first, .second = second});
    }
  }
  return steps;
}

// From the server's cache.
Values held_settings(Values const &cached, Vna const &vna) {
  Values held;
  for(auto const *const parameter : {&vna.start, &vna.stop, &vna.points, &vna.bandwidth, &vna.level}) {
    if(auto const *const value = device::find_value(cached, parameter->id); value != nullptr) {
      held.emplace_back(parameter->id, *value);
    }
  }
  if(vna.average.has_value()) {
    if(auto const *const value = device::find_value(cached, vna.average->id); value != nullptr) {
      held.emplace_back(vna.average->id, *value);
    }
  }
  return held;
}

std::expected<measure::CalibrationInput, std::string> input_of(ManualCalibration const &session) {
  for(auto const &step : session.steps) {
    if(!session.measured.contains(step.id)) {
      return std::unexpected(step.id + " is not measured");
    }
  }
  auto const standard = [&](measure::KitStandard const &model, StandardKind kind) {
    return measure::standard_coefficient(model, kind, session.frequencies);
  };
  auto const raw = [&](StandardKind kind, unsigned port) { return session.measured.at(name_of(kind) + ":" + std::to_string(port)).front(); };
  measure::CalibrationInput input;
  input.frequencies_hz = session.frequencies;
  for(auto const [index, port] : enumerate(session.ports)) {
    measure::Kit const &kit = session.kits.at(static_cast<std::size_t>(index));
    // The port numbers stand for a box's: they order a through, whose port 1 is the lower VNA port.
    input.ports.push_back({.vna_port = port,
                           .ecal_port = port,
                           .open = standard(kit.open, StandardKind::open),
                           .shorted = standard(kit.shorted, StandardKind::shorted),
                           .load = standard(kit.load, StandardKind::load),
                           .raw_open = raw(StandardKind::open, port),
                           .raw_short = raw(StandardKind::shorted, port),
                           .raw_load = raw(StandardKind::load, port)});
  }
  for(auto const &step : session.steps) {
    if(step.kind == StandardKind::through) {
      auto const &sweeps = session.measured.at(step.id);
      auto const place = std::ranges::find(session.ports, step.first) - session.ports.begin();
      input.throughs.push_back({.first = step.first,
                                .second = step.second,
                                .through = standard(session.kits.at(static_cast<std::size_t>(place)).through, StandardKind::through),
                                .raw_s11 = sweeps.at(0),
                                .raw_s21 = sweeps.at(1),
                                .raw_s12 = sweeps.at(2),
                                .raw_s22 = sweeps.at(3)});
    }
  }
  return input;
}

} // namespace

json DeviceManager::Impl::manual_event(DeviceEntry const &entry, std::string const &ended) {
  json session; // null without one
  if(entry.manual != nullptr) {
    json steps = json::array();
    for(auto const &step : entry.manual->steps) {
      json ports = json::array({step.first});
      if(step.second != 0) {
        ports.push_back(step.second);
      }
      steps.push_back(
          {{"step", step.id}, {"standard", name_of(step.kind)}, {"ports", std::move(ports)}, {"done", entry.manual->measured.contains(step.id)}});
    }
    session = {{"ports", entry.manual->ports},
               {"kits", entry.manual->kit_names},
               {"unknown_through", entry.manual->unknown_through},
               {"steps", std::move(steps)}};
  }
  json params{{"device", entry.id}, {"session", std::move(session)}};
  if(!ended.empty()) {
    params["reason"] = ended;
  }
  return event("calibration.manual", std::move(params));
}

void DeviceManager::Impl::publish_manual(DeviceEntry &entry, std::string const &ended) { push_to_watchers(entry, manual_event(entry, ended)); }

void DeviceManager::Impl::check_manual(DeviceEntry &entry) {
  if(entry.manual == nullptr) {
    return;
  }
  for(auto const &[id, value] : entry.manual->held) {
    auto const *const now = device::find_value(entry.cache.values, id);
    if(now != nullptr && device::to_json(*now) == device::to_json(value)) {
      continue;
    }
    auto const *const parameter = device::find_parameter(entry.cache.schema.parameters, id);
    std::string const reason = (parameter == nullptr || parameter->label.empty() ? id : parameter->label) + " changed";
    entry.manual.reset();
    if(entry.calibrating != nullptr) {
      entry.calibrating->cancel(); // only a step of the session can be running
    }
    logging::server_log(device::Level::info, "manual calibration of " + entry.id + " ended: " + reason);
    publish_manual(entry, reason);
    return;
  }
}

Answer DeviceManager::Impl::manual_start(DeviceEntry &entry, Vna const &vna, json const &params) {
  if(entry.manual != nullptr) {
    return refused("busy", "a manual calibration of " + entry.id + " is under way; finish or cancel it");
  }
  auto const asked = params.find("ports");
  std::vector<unsigned> ports;
  if(asked != params.end() && asked->is_array()) {
    for(auto const &item : *asked) {
      if(!item.is_number_integer() || item.get<std::int64_t>() < 1 || std::cmp_greater(item.get<std::int64_t>(), vna.ports)) {
        return refused("bad_request", "ports names a port the VNA does not have");
      }
      ports.push_back(static_cast<unsigned>(item.get<std::uint64_t>()));
    }
  }
  auto const kits = params.value("kits", json(json::array()));
  if(!kits.is_array() || (!kits.empty() && kits.size() != ports.size()) ||
     !std::ranges::all_of(kits, [](json const &kit) { return kit.is_string(); })) {
    return refused("bad_request", "kits is not a list of one kit name per port");
  }
  std::map<unsigned, std::string> names; // by port, so ascending as the ports below
  auto const unknown = params.value("unknown_through", json(false));
  if(!unknown.is_boolean()) {
    return refused("bad_request", "unknown_through is not true or false");
  }
  for(auto const [index, port] : enumerate(ports)) {
    names[port] = kits.empty() ? "" : kits[static_cast<std::size_t>(index)].get<std::string>();
  }
  std::ranges::sort(ports);
  if(ports.empty() || std::ranges::adjacent_find(ports) != ports.end()) {
    return refused("bad_request", "ports is not a list of different VNA ports");
  }
  if(choice_with(vna.select, ports) == nullptr) {
    return refused("unsupported", "the VNA measures no set of S-parameters of these ports");
  }
  std::vector<measure::Kit> held_kits;
  for(auto const &name : names | std::views::values) {
    auto kit = stored_kit(name);
    if(!kit.has_value()) {
      return std::unexpected(kit.error());
    }
    held_kits.push_back(std::move(*kit));
  }
  entry.manual = std::make_shared<ManualCalibration>(ManualCalibration{.ports = ports,
                                                                       .kit_names = names | std::views::values | std::ranges::to<std::vector>(),
                                                                       .kits = std::move(held_kits),
                                                                       .unknown_through = unknown.get<bool>(),
                                                                       .steps = steps_of(ports),
                                                                       .held = held_settings(entry.cache.values, vna),
                                                                       .frequencies = {},
                                                                       .measured = {}});
  publish_manual(entry);
  return json::object();
}

Answer DeviceManager::Impl::manual_measure(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, Vna const &vna, json const &params) {
  RFBENCH_ASSERT(entry->manual != nullptr);
  auto const step = params.value("step", json());
  if(!step.is_string() || !std::ranges::contains(entry->manual->steps, step.get<std::string>(), &ManualStep::id)) {
    return refused("bad_request", "step is no step of the calibration");
  }
  auto run = new_run(client, entry);
  Request request;
  request.session = entry->manual;
  request.step = step.get<std::string>();
  // The thread needs the mutex for its first progress event, so the answer is queued before that.
  calibrations.emplace_back(run, std::jthread{Sequence{*this, run, entry, nullptr, vna, Ecal{}, std::move(request)}});
  return json{{"operation", run->operation}};
}

Answer DeviceManager::Impl::manual_solve(DeviceEntry &entry) {
  auto input = input_of(*entry.manual);
  if(!input.has_value()) {
    return refused("bad_request", input.error());
  }
  RFBENCH_ASSERT(input->ports.size() == entry.manual->ports.size());
  if(auto const problem = unseen_port(*input); problem.has_value()) {
    return refused("device_error", *problem);
  }
  if(entry.manual->unknown_through) {
    if(auto const found = measure::find_throughs(*input); !found.has_value()) {
      return refused("device_error", found.error());
    }
  }
  double level = 0;
  if(auto const *const parameter = device::find_tagged(entry.cache.schema.parameters, "generator.level"); parameter != nullptr) {
    level = number_in(entry.manual->held, parameter->id).value_or(0);
  }
  auto active = make_calibration(*input, level, {{"vna_serial", entry.serial}, {"ecal_serial", ""}, {"set", ""}, {"kits", entry.manual->kit_names}});
  if(!active.has_value()) {
    return refused("device_error", active.error());
  }
  entry.calibration = std::move(*active);
  entry.manual.reset();
  publish_calibration(entry);
  publish_manual(entry);
  return json{{"calibration", label_of(*entry.calibration, std::nullopt)}};
}

Answer DeviceManager::Impl::calibration_manual(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, Vna const &vna,
                                               std::string const &method, json const &params) {
  bool const abandon = method == "calibration.manual.abandon";
  if(entry->calibrating != nullptr && !(abandon && entry->manual != nullptr)) {
    return refused("busy", entry->id + " is being calibrated");
  }
  if(method == "calibration.manual.start") {
    return manual_start(*entry, vna, params);
  }
  if(entry->manual == nullptr) {
    return refused("bad_request", "there is no manual calibration of " + entry->id);
  }
  if(method == "calibration.manual.measure") {
    return manual_measure(client, entry, vna, params);
  }
  if(method == "calibration.manual.solve") {
    return manual_solve(*entry);
  }
  if(entry->calibrating != nullptr) {
    entry->calibrating->cancel();
  }
  entry->manual.reset();
  publish_manual(*entry);
  return json::object();
}

// These name no device.
void DeviceManager::Impl::do_kits(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &method,
                                  json const &params, RequestLog const &log) {
  QueuedAnswer answered;
  {
    device::Lock const lock{mutex}; // one writer of the kits file at a time
    Answer const answer = kit_request(method, params);
    answered = answer.has_value() ? queue_answer(queue_of(who), client, id, *answer, log)
                                  : refuse(who, id, answer.error().code, answer.error().message, log);
  }
  write_answer(answered);
}

} // namespace rfbench::server
