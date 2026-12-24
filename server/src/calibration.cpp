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

#include "calibration_internal.hpp"

#include "rfbench/device/helpers.hpp"

namespace rfbench::server {
namespace {

// The request's fields, or why they are not the protocol's.
std::optional<Request> parse_request(nlohmann::json const &params, unsigned vna_ports, std::size_t ecal_ports, std::string &why) {
  Request request;
  request.ports.assign(vna_ports, std::nullopt);
  request.automatic.assign(vna_ports, true);
  if(auto const ports = params.find("ports"); ports != params.end()) {
    if(!ports->is_object()) {
      why = "ports is not an object";
      return std::nullopt;
    }
    for(auto const &[key, value] : ports->items()) {
      unsigned port = 0;
      for(unsigned candidate = 1; candidate <= vna_ports; ++candidate) {
        if(key == std::to_string(candidate)) {
          port = candidate;
        }
      }
      if(port == 0) {
        why = "the VNA has no port " + key;
        return std::nullopt;
      }
      if(value.is_number_integer() && value.get<std::int64_t>() >= 1 && std::cmp_less_equal(value.get<std::int64_t>(), ecal_ports)) {
        request.ports[port - 1] = static_cast<unsigned>(value.get<std::uint64_t>());
        request.automatic[port - 1] = false;
      } else if(value == "unused") {
        request.automatic[port - 1] = false;
      } else if(value != "auto") {
        why = "port " + key + " is not auto, unused or a port of the calibration module";
        return std::nullopt;
      }
    }
  }
  if(auto const set = params.find("set"); set != params.end()) {
    if(!set->is_string()) {
      why = "set is not a string";
      return std::nullopt;
    }
    request.set = set->get<std::string>();
  }
  if(auto const stimulus = params.find("stimulus_dbm"); stimulus != params.end()) {
    if(!stimulus->is_number()) {
      why = "stimulus_dbm is not a number";
      return std::nullopt;
    }
    request.stimulus_dbm = stimulus->get<double>();
  }
  if(auto const allow = params.find("allow_unstable"); allow != params.end()) {
    if(!allow->is_boolean()) {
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
  auto const *const type = device::find_value(raw.provenance, "sweep.type");
  if(auto const *const name = type == nullptr ? nullptr : std::get_if<std::string>(type); name != nullptr && *name == "power") {
    return number_in(raw.provenance, "sweep.stimulus_frequency");
  }
  auto const *const start = device::find_tagged(schema.parameters, "spectrum.start");
  return start == nullptr ? std::nullopt : number_in(raw.provenance, start->id);
}

// The `calibration.active` value of a device: the active calibration's label, or what the plugin last reported. The
// cache takes it, and `values`, the values about to go out, get it when they hold the parameter or `announce` asks.
void DeviceManager::Impl::label_calibration(DeviceEntry &entry, device::Values &values, bool announce) {
  auto const *const parameter = device::find_tagged(entry.cache.schema.parameters, "vna.calibration");
  if(parameter == nullptr) {
    return;
  }
  auto const outgoing = std::ranges::find(values, parameter->id, &std::pair<device::Id, device::Value>::first);
  if(outgoing != values.end()) {
    entry.cache.plugin_calibration = outgoing->second;
  }
  if(entry.calibration == nullptr && !announce) {
    return;
  }
  device::Value value = entry.cache.plugin_calibration;
  if(entry.calibration != nullptr) {
    auto const *const level = device::find_tagged(entry.cache.schema.parameters, "generator.level");
    value = label_of(*entry.calibration, level == nullptr ? std::nullopt : number_in(entry.cache.values, level->id));
  }
  auto const cached = std::ranges::find(entry.cache.values, parameter->id, &std::pair<device::Id, device::Value>::first);
  bool const differs = cached == entry.cache.values.end() || device::to_json(cached->second) != device::to_json(value);
  merge_values(entry.cache, {{parameter->id, value}}, 0);
  if(outgoing != values.end()) {
    outgoing->second = value;
  } else if(differs || announce) {
    values.emplace_back(parameter->id, value);
  }
}

// Tells the watchers that the correction of a device changed.
void DeviceManager::Impl::publish_calibration(DeviceEntry &entry) {
  device::Values values;
  label_calibration(entry, values, true);
  if(!values.empty()) {
    push_to_watchers(entry, values_event(entry, values, entry.cache.settings_sequence));
  }
}

// The frame the clients get: a running calibration collects the raw one; an active calibration corrects it.
std::shared_ptr<device::Frame const> DeviceManager::Impl::calibrate_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &raw) {
  if(entry.calibrating != nullptr && entry.calibrating->vna == entry.id) {
    std::scoped_lock const lock{entry.calibrating->mutex};
    if(entry.calibrating->stream.empty()) {
      entry.calibrating->frame = raw;
      entry.calibrating->arrived = std::chrono::steady_clock::now();
    } else if(raw->stream == entry.calibrating->stream) {
      constexpr std::size_t held_blocks = 256;
      entry.calibrating->frames.push_back(raw);
      if(entry.calibrating->frames.size() > held_blocks) {
        entry.calibrating->frames.pop_front();
      }
    }
    entry.calibrating->changed.notify_all();
  }
  if(entry.calibration == nullptr || raw->channels.empty() || !std::holds_alternative<std::vector<std::complex<float>>>(raw->channels.front().data)) {
    return raw;
  }
  auto const provenance = [&](std::string_view tag) -> std::optional<double> {
    auto const *const parameter = device::find_tagged(entry.cache.schema.parameters, tag);
    return parameter == nullptr ? std::nullopt : number_in(raw->provenance, parameter->id);
  };
  std::optional<double> const fixed = fixed_frequency(*raw, entry.cache.schema);
  auto corrected = std::make_shared<device::Frame>(*raw);
  auto const what = entry.calibration->correction.apply(*corrected, fixed);
  if(auto const *const parameter = device::find_tagged(entry.cache.schema.parameters, "vna.calibration"); parameter != nullptr) {
    std::string label = label_of(*entry.calibration, provenance("generator.level"));
    if(what == measure::Corrected::missing_parameter || what == measure::Corrected::no_frequency) {
      label += " · not applied";
    }
    auto const held = std::ranges::find(corrected->provenance, parameter->id, &std::pair<device::Id, device::Value>::first);
    if(held == corrected->provenance.end()) {
      corrected->provenance.emplace_back(parameter->id, device::Value{std::move(label)});
    } else {
      held->second = std::move(label);
    }
  }
  return corrected;
}

// calibration.save: the file of the active calibration; the server keeps a copy for the VNA's serial.
Answer DeviceManager::Impl::calibration_save(DeviceEntry const &entry) {
  if(entry.calibration == nullptr) {
    return refused("bad_request", "there is no calibration");
  }
  std::string const &file = entry.calibration->file;
  if(!entry.serial.empty()) {
    std::ofstream saved{saved_path(entry.serial), std::ios::binary | std::ios::trunc};
    saved << file;
    if(!saved.flush()) {
      return refused("io_error", "the calibration could not be written to " + saved_path(entry.serial).string());
    }
  }
  device::Bytes bytes;
  std::ranges::transform(file, std::back_inserter(bytes), [](char byte) { return static_cast<std::byte>(byte); });
  return nlohmann::json{{"file", device::to_json(device::Value{std::move(bytes)})}};
}

Answer DeviceManager::Impl::calibration_clear(DeviceEntry &entry) {
  entry.calibration.reset();
  publish_calibration(entry);
  return nlohmann::json::object();
}

// calibration.load: the request's file, or the server's copy for the VNA.
Answer DeviceManager::Impl::calibration_load(DeviceEntry &entry, nlohmann::json const &params) {
  std::string text;
  if(auto const file = params.find("file"); file != params.end()) {
    auto const decoded = device::value_from_json(*file, device::Type::bytes);
    if(!decoded.has_value()) {
      return refused("bad_request", decoded.error().message);
    }
    for(std::byte const byte : std::get<device::Bytes>(decoded.value())) {
      text += static_cast<char>(byte);
    }
  } else {
    std::error_code missing;
    auto const path = saved_path(entry.serial);
    auto const size = std::filesystem::file_size(path, missing);
    if(entry.serial.empty() || missing) {
      return refused("bad_request", "there is no saved calibration of " + entry.id);
    }
    if(size <= max_file_bytes) {
      std::ifstream saved{path, std::ios::binary};
      text.assign(std::istreambuf_iterator<char>{saved}, {});
    } else {
      text.resize(size);
    }
  }
  if(text.size() > max_file_bytes) {
    return refused("bad_request", "the calibration file is too large");
  }
  auto const json = nlohmann::json::parse(text, nullptr, false);
  auto const level = json.is_object() ? json.find("level_dbm") : json.end();
  auto const serial = json.is_object() ? json.find("vna_serial") : json.end();
  if(!json.is_object() || json.value("format", nlohmann::json()) != nlohmann::json(file_format) || json.value("version", nlohmann::json()) != 1 ||
     level == json.end() || !level->is_number() || serial == json.end() || !serial->is_string()) {
    return refused("bad_request", "the file is not a calibration");
  }
  bool const force = params.value("force", nlohmann::json()) == true;
  if(*serial != entry.serial && !force) {
    return refused("bad_request", "the calibration belongs to the VNA " + serial->get<std::string>());
  }
  auto const input = read_input(json);
  if(!input.has_value()) {
    return refused("bad_request", "the calibration file is damaged");
  }
  auto correction = measure::Calibration::solve(*input);
  if(!correction) {
    return refused("bad_request", correction.error());
  }
  entry.calibration = std::make_unique<ActiveCalibration>(
      ActiveCalibration{.correction = std::move(*correction), .level_dbm = level->get<double>(), .file = std::move(text)});
  publish_calibration(entry);
  return nlohmann::json{{"calibration", label_of(*entry.calibration, std::nullopt)}};
}

// calibration.detect and calibration.run: checks the module and starts the thread.
Answer DeviceManager::Impl::calibration_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, Vna const &vna,
                                              std::string const &method, nlohmann::json const &params) {
  auto const named = params.find("ecal");
  if(named == params.end() || !named->is_string()) {
    return refused("bad_request", "there is no ecal");
  }
  auto const other = find_entry(named->get<std::string>());
  if(!other.has_value()) {
    return std::unexpected(other.error());
  }
  auto const &module = *other;
  auto const ecal = Ecal::of(module->cache.schema);
  if(!ecal.has_value()) {
    return refused("unsupported", module->id + " is not a calibration module");
  }
  if(module->controller != client) {
    return refused("not_controller", "the caller does not control " + module->id);
  }
  if(module->calibrating != nullptr) {
    return refused("busy", module->id + " is in use by a calibration");
  }
  std::string why;
  auto request = parse_request(params, vna.ports, ecal->ports.size(), why);
  if(!request.has_value()) {
    return refused("bad_request", why);
  }
  request->detect_only = method == "calibration.detect";

  auto run = new_run(client, entry);
  module->calibrating = run;
  // The thread needs the mutex for its first progress event, so the answer is queued before that.
  calibrations.emplace_back(run, std::jthread{Sequence{*this, run, entry, module, vna, *ecal, std::move(*request)}});
  return nlohmann::json{{"operation", run->operation}};
}

// The run of a new operation on a VNA, listed for cancel; the VNA is watched for its sweeps.
std::shared_ptr<CalibrationRun> DeviceManager::Impl::new_run(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry) {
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
  entry->runner->watch(); // the sweeps run while the device is watched
  return run;
}

// The calibration requests; `device` is the VNA. The refusals come in the order the protocol gives them.
// ponytail: save and load do their file, JSON and solving under the manager mutex, a few ten ms for 4501 points; on the
// worker pool if frames of other devices must not wait for it
void DeviceManager::Impl::do_calibration(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
                                         std::string const &method, // NOLINT(bugprone-easily-swappable-parameters)
                                         std::string const &device_id, nlohmann::json const &params, RequestLog const &log) {
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    std::erase_if(calibrations, [](auto const &held) { return held.first->finished.load(); });
    answered = answer(
        who, id,
        [&]() -> Answer {
          auto const found = find_entry(device_id);
          if(!found.has_value()) {
            return std::unexpected(found.error());
          }
          auto const &entry = *found;
          auto const vna = Vna::of(entry->cache.schema);
          if(!vna.has_value()) {
            return refused("unsupported", device_id + " is not a network analyzer in its current mode");
          }
          if(method == "calibration.save") {
            return calibration_save(*entry);
          }
          if(entry->controller != client) {
            return refused("not_controller", "the caller does not control " + device_id);
          }
          if(method.starts_with("calibration.manual.")) {
            return calibration_manual(client, entry, *vna, method, params);
          }
          if(entry->calibrating != nullptr) {
            return refused("busy", device_id + " is being calibrated");
          }
          if(method == "calibration.clear") {
            return calibration_clear(*entry);
          }
          if(method == "calibration.load") {
            return calibration_load(*entry, params);
          }
          if(entry->manual != nullptr) {
            return refused("busy", "a manual calibration of " + device_id + " is under way; finish or cancel it");
          }
          return calibration_start(client, entry, *vna, method, params);
        }(),
        log);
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
  for(auto const &[run, thread] : running) {
    run->cancel();
  }
}

} // namespace rfbench::server
