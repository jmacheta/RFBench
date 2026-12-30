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

constexpr std::array<std::string_view, 5> kind_names{"open", "short", "load", "through", "line"}; // by StandardKind

constexpr double ps_per_s = 1e12;

std::string name_of(StandardKind kind) { return std::string{kind_names.at(std::to_underlying(kind))}; }

std::vector<ManualStep> steps_of(std::vector<unsigned> const &ports, bool trl) {
  std::vector<ManualStep> steps;
  for(unsigned const port : ports) {
    for(auto const kind : {StandardKind::open, StandardKind::shorted, StandardKind::load}) {
      if(trl && kind != StandardKind::shorted) {
        continue;
      }
      steps.push_back({.id = name_of(kind) + ":" + std::to_string(port), .kind = kind, .first = port});
    }
  }
  for(auto [index, first] : enumerate(ports)) {
    for(unsigned const second : ports | std::views::drop(index + 1)) {
      steps.push_back({.id = std::format("through:{}-{}", first, second), .kind = StandardKind::through, .first = first, .second = second});
      if(trl) {
        steps.push_back({.id = std::format("line:{}-{}", first, second), .kind = StandardKind::line, .first = first, .second = second});
      }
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

measure::ThroughStandard two_port(ManualStep const &step, std::vector<std::vector<Complex>> const &sweeps, measure::Coefficient table) {
  return {.first = step.first,
          .second = step.second,
          .through = std::move(table),
          .raw_s11 = sweeps.at(0),
          .raw_s21 = sweeps.at(1),
          .raw_s12 = sweeps.at(2),
          .raw_s22 = sweeps.at(3)};
}

std::expected<measure::CalibrationInput, std::string> trl_input_of(ManualCalibration const &session) {
  measure::TrlInput input;
  input.frequencies_hz = session.frequencies;
  input.reflect = measure::standard_coefficient(session.kits.front().shorted, StandardKind::shorted, session.frequencies);
  input.line_delay_s = session.line_delay_s.value_or(0);
  for(auto const &step : session.steps) {
    auto const &sweeps = session.measured.at(step.id);
    if(step.kind == StandardKind::through) {
      input.through = two_port(step, sweeps, {});
    } else if(step.kind == StandardKind::line) {
      input.line = two_port(step, sweeps, {});
    } else {
      (step.first == session.ports.front() ? input.raw_first : input.raw_second) = sweeps.front();
    }
  }
  return measure::solve_trl(input);
}

measure::CalibrationInput input_of(ManualCalibration const &session) {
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
      input.throughs.push_back(two_port(step, sweeps, standard(session.kits.at(static_cast<std::size_t>(place)).through, StandardKind::through)));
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
               {"line_delay_ps", entry.manual->line_delay_s.has_value() ? json(*entry.manual->line_delay_s * ps_per_s) : json()},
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
    if(now != nullptr && device::same_value(*now, value)) {
      continue;
    }
    auto const *const parameter = device::find_parameter(entry.cache.schema.parameters, id);
    std::string const reason = (parameter == nullptr || parameter->label.empty() ? id : parameter->label) + " changed";
    entry.manual.reset();
    if(entry.job != nullptr) {
      entry.job->cancel(); // only a step of the session can be running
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
  auto const line = params.value("line_delay_ps", json());
  if(!line.is_null() && (!line.is_number() || !(line.get<double>() > 0) || ports.size() != 2)) {
    return refused("bad_request", "line_delay_ps is not the delay of a line between two ports");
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
  entry.manual = std::make_shared<ManualCalibration>(
      ManualCalibration{.ports = ports,
                        .kit_names = names | std::views::values | std::ranges::to<std::vector>(),
                        .kits = std::move(held_kits),
                        .unknown_through = unknown.get<bool>(),
                        .line_delay_s = line.is_null() ? std::nullopt : std::optional{line.get<double>() / ps_per_s},
                        .steps = steps_of(ports, !line.is_null()),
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
  auto run = new_job(client, entry, {.kind = "calibration"});
  Request request;
  request.session = entry->manual;
  request.step = step.get<std::string>();
  // The thread needs the mutex for its first progress event, so the answer is queued before that.
  jobs.emplace_back(run, std::jthread{Sequence{*this, run, entry, nullptr, vna, Ecal{}, std::move(request)}});
  return json{{"operation", run->operation}};
}

Answer DeviceManager::Impl::manual_solve(DeviceEntry &entry) {
  for(auto const &step : entry.manual->steps) {
    if(!entry.manual->measured.contains(step.id)) {
      return refused("bad_request", step.id + " is not measured");
    }
  }
  bool const trl = entry.manual->line_delay_s.has_value();
  auto input = trl ? trl_input_of(*entry.manual) : input_of(*entry.manual);
  if(!input.has_value()) {
    return refused("device_error", input.error());
  }
  RFBENCH_ASSERT(input->ports.size() == entry.manual->ports.size());
  if(auto const problem = unseen_port(*input); problem.has_value()) {
    return refused("device_error", *problem);
  }
  if(entry.manual->unknown_through && !trl) {
    if(auto const found = measure::find_throughs(*input); !found.has_value()) {
      return refused("device_error", found.error());
    }
  }
  double level = 0;
  if(auto const *const parameter = device::find_tagged(entry.cache.schema.parameters, "generator.level"); parameter != nullptr) {
    level = number_in(entry.manual->held, parameter->id).value_or(0);
  }
  json const about{
      {"vna_serial", entry.serial}, {"ecal_serial", ""}, {"set", ""}, {"kits", entry.manual->kit_names}, {"method", trl ? "trl" : "solt"}};
  auto active = make_calibration(*input, level, about);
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
  if(entry->job != nullptr && !(abandon && entry->manual != nullptr)) {
    return refused("busy", entry->id + " is in use by a " + entry->job->kind);
  }
  if(entry->recording && (method == "calibration.manual.start" || method == "calibration.manual.measure")) {
    return refused("busy", entry->id + " is recording");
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
  if(entry->job != nullptr) {
    entry->job->cancel();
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
