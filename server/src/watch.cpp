#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "calibration_internal.hpp"
#include "job_internal.hpp"
#include "jobs_internal.hpp"
#include "monitor_internal.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::server {
nlohmann::json input_warning_json(measure::InputWarning const &warning) {
  return nlohmann::json{
      {"input_warning", {{"state", warning.state == measure::InputState::over ? "over" : "near"}, {"level", warning.level}, {"max", warning.max}}}};
}

nlohmann::json DeviceManager::Impl::values_event(DeviceEntry const &entry, device::Values const &values, std::uint64_t sequence) {
  return event("device.values", {{"device", entry.id}, {"values", device::to_json(values)}, {"settings_sequence", sequence}});
}

// One entry per id.
void DeviceManager::Impl::merge_values(Cache &cache, device::Values const &values, std::uint64_t sequence) {
  for(auto const &[id, value] : values) {
    auto const found = std::ranges::find_if(cache.values, [&](auto const &held) { return held.first == id; });
    if(found == cache.values.end()) {
      cache.values.emplace_back(id, value);
    } else {
      found->second = value;
    }
  }
  if(sequence != 0) {
    cache.settings_sequence = sequence;
  }
}

// Unknown is null in the protocol. Not braces: they would build a one-element array.
nlohmann::json DeviceManager::Impl::fraction_json(double fraction) { return std::isnan(fraction) ? nlohmann::json{} : nlohmann::json(fraction); }

// null for time_point::max(), "no end in sight", and for no end at all.
nlohmann::json DeviceManager::Impl::until_json(std::optional<steady_time> until) const {
  if(!until || *until == steady_time::max()) {
    return nullptr;
  }
  auto const span = std::chrono::duration_cast<std::chrono::system_clock::duration>(*until - steady_base);
  return device::format_iso_utc(system_base + span); // as UTC
}

namespace {

std::optional<Delivery> delivery_of(std::string_view text) {
  if(text == "none") {
    return Delivery::none;
  }
  if(text == "latest") {
    return Delivery::latest;
  }
  return text == "all" ? std::optional{Delivery::all} : std::nullopt;
}

} // namespace

std::map<device::Id, Delivery> DeviceManager::Impl::default_modes(device::Schema const &schema) {
  std::map<device::Id, Delivery> modes;
  for(auto const &stream : schema.streams) {
    // IQ and the streams computed from it cost bandwidth or time: only on request
    bool const on_request = stream.kind == device::StreamKind::iq || !stream.source.empty();
    modes.emplace(stream.id, on_request ? Delivery::none : Delivery::latest);
  }
  return modes;
}

// The kind's default, then what the client asked for.
Parsed<std::map<device::Id, Delivery>> DeviceManager::Impl::watch_modes(DeviceEntry const &entry, nlohmann::json const &params) {
  auto modes = default_modes(entry.cache.schema);
  auto const streams = params.find("streams");
  if(streams == params.end()) {
    return modes;
  }
  if(!streams->is_object()) {
    return std::unexpected("streams is not an object");
  }
  for(auto const &[stream, mode] : streams->items()) {
    if(!mode.is_string()) {
      return std::unexpected("the mode of " + stream + " is not a string");
    }
    auto const delivery = delivery_of(mode.get<std::string>());
    if(!delivery.has_value()) {
      return std::unexpected("the mode of " + stream + " is not latest, all or none");
    }
    modes[stream] = *delivery;
  }
  return modes;
}

nlohmann::json DeviceManager::Impl::schema_event(DeviceEntry const &entry) {
  return event("device.schema", {{"device", entry.id}, {"schema", device::to_json(entry.cache.schema)}, {"jobs", jobs_of(entry.cache.schema)}});
}

void DeviceManager::Impl::push_state(DeviceEntry const &entry, SendQueue &queue) const {
  if(entry.cache.busy_until.has_value()) {
    queue.push_text(
        event("device.busy", {{"device", entry.id}, {"busy", true}, {"until", until_json(entry.cache.busy_until)}, {"note", entry.cache.busy_note}}));
  }
  if(entry.cache.unresponsive_since.has_value()) {
    queue.push_text(event("device.unresponsive", {{"device", entry.id}, {"since", until_json(entry.cache.unresponsive_since)}}));
  }
  if(entry.recording) {
    queue.push_text(recording_event(entry, entry.recorder->status()));
  }
}

void DeviceManager::Impl::do_watch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                                   nlohmann::json const &params, RequestLog const &log) {
  QueuedAnswer answered;
  {
    device::Lock const lock{mutex};
    answered = [&]() RFBENCH_REQUIRES(mutex) -> QueuedAnswer {
      auto const found = find_entry(device_id);
      if(!found.has_value()) {
        return refuse(who, id, found.error(), log);
      }
      DeviceEntry &entry = **found;
      auto const held = clients.find(client);
      if(held == clients.end()) {
        return {};
      }
      auto const modes = watch_modes(entry, params);
      if(!modes.has_value()) {
        return refuse(who, id, "bad_request", modes.error(), log);
      }
      std::shared_ptr<SendQueue> const &queue = held->second->queue;
      queue->set_streams(device_id, *modes);
      entry.users.insert(client);
      bool const first = entry.watchers.insert(client).second;
      auto const queued = queue_answer(queue, client, id, nlohmann::json::object(), log);
      if(first) {                            // a client that watches again only changes its stream choices
        entry.stats.new_window(clock.now()); // the frame statistics start with the first watcher
        if(entry.cache.has_schema) {
          queue->push_text(schema_event(entry));
          queue->push_text(run_event(entry));
          queue->push_text(values_event(entry, entry.cache.values, entry.cache.settings_sequence));
        }
        push_state(entry, *queue);
        if(entry.monitor != nullptr) {
          queue->push_text(monitor_event(entry));
        }
        if(entry.level != nullptr) {
          queue->push_text(level_event(entry));
        }
        if(entry.manual != nullptr) {
          queue->push_text(manual_event(entry));
        }
        entry.runner->watch(); // the runner reads every value and starts the acquire loop
      }
      send_result(entry, client); // for a new watcher of the result
      return queued;
    }();
  }
  write_answer(answered);
}

void DeviceManager::Impl::do_unwatch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                                     RequestLog const &log) {
  QueuedAnswer answered;
  {
    device::Lock const lock{mutex};
    answered = [&]() RFBENCH_REQUIRES(mutex) -> QueuedAnswer {
      auto const found = find_entry(device_id);
      if(!found.has_value()) {
        return refuse(who, id, found.error(), log);
      }
      DeviceEntry &entry = **found;
      if(entry.watchers.erase(client) > 0) {
        entry.runner->unwatch(); // the runner's watch count follows the watcher set, one per client
        queue_of(who)->forget(device_id);
      }
      drop_measures(entry, client);
      return queue_answer(queue_of(who), client, id, nlohmann::json::object(), log);
    }();
  }
  write_answer(answered);
}

} // namespace rfbench::server
