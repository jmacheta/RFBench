// Watch and the frame fan-out: device.watch adds a client to the watcher set and queues the cached schema, values and
// busy state; the runner's data events update the cache and push schema, values, frames and the busy and unresponsive
// state to the watchers.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "server_internal.hpp"

namespace rfbench::server {
namespace {

// A busy or unresponsive time: the UTC of a steady-clock point, null for "no end in sight".
nlohmann::json until_of(std::optional<steady_time> until, steady_time const &steady_base, std::chrono::system_clock::time_point const &system_base) {
  if(!until) {
    return nullptr;
  }
  if(*until == steady_time::max()) {
    return nullptr;
  }
  auto const span = std::chrono::duration_cast<std::chrono::system_clock::duration>(*until - steady_base);
  return device::format_iso_utc(system_base + span);
}

// Adds one frame to the statistics of a device: the interval to the last one and the time in acquire until it.
void count_frame(FrameStats &stats, steady_time now) {
  if(stats.has_last_frame) {
    auto const gap = std::chrono::duration<double, std::milli>(now - stats.last_frame).count();
    stats.interval_sum_ms += gap;
    stats.interval_max_ms = std::max(stats.interval_max_ms, gap);
  }
  stats.acquire_sum_ms += std::chrono::duration<double, std::milli>(now - stats.acquire_begin).count();
  stats.frames += 1;
  stats.last_frame = now;
  stats.has_last_frame = true;
  stats.acquire_begin = now; // the next frame of the same acquire measures from here
}

} // namespace

// The `input_warning` header field of one frame's warning.
nlohmann::json input_warning_json(measure::InputWarning const &warning) {
  return nlohmann::json{
      {"input_warning", {{"state", warning.state == measure::InputState::over ? "over" : "near"}, {"level", warning.level}, {"max", warning.max}}}};
}

// A device.values of the values given.
nlohmann::json DeviceManager::Impl::values_event(DeviceEntry const &entry, device::Values const &values, std::uint64_t sequence) {
  return event("device.values", {{"device", entry.id}, {"values", device::to_json(values)}, {"settings_sequence", sequence}});
}

// Puts the values into the cache, one entry per id, and moves the settings sequence with them.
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

// A fraction the plugin does not know is null in the protocol. The number is constructed directly: braces would
// build a one-element array.
nlohmann::json DeviceManager::Impl::fraction_json(double fraction) { return std::isnan(fraction) ? nlohmann::json{} : nlohmann::json(fraction); }

// A steady time of a plugin as the protocol's UTC, null for time_point::max() and for no end at all.
nlohmann::json DeviceManager::Impl::until_json(std::optional<steady_time> until) const { return until_of(until, steady_base, system_base); }

// The delivery modes a client wants: the kind's default, then what it asked for.
std::map<device::Id, std::string> DeviceManager::Impl::watch_modes(DeviceEntry const &entry, nlohmann::json const &params, std::string &why) {
  std::map<device::Id, std::string> modes;
  for(auto const &stream : entry.cache.schema.streams) {
    // IQ and the streams computed from it cost bandwidth or time: only on request
    bool const on_request = stream.kind == device::StreamKind::iq || !stream.source.empty();
    modes.emplace(stream.id, on_request ? std::string{"none"} : std::string{"latest"});
  }
  auto const streams = params.find("streams");
  if(streams == params.end()) {
    return modes;
  }
  if(!streams->is_object()) {
    why = "streams is not an object";
    return {};
  }
  for(auto const &[stream, mode] : streams->items()) {
    if(!mode.is_string()) {
      why = "the mode of " + stream + " is not a string";
      return {};
    }
    std::string const text = mode.get<std::string>();
    if(text != "latest" && text != "all" && text != "none") {
      why = "the mode of " + stream + " is not latest, all or none";
      return {};
    }
    modes[stream] = text;
  }
  return modes;
}

// What a client that starts watching hears beside the schema and the values; the mutex must be held.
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
    std::scoped_lock const lock{mutex};
    answered = [&]() -> QueuedAnswer {
      auto const found = find_entry(device_id);
      if(!found.has_value()) {
        return refuse(who, id, found.error(), log);
      }
      DeviceEntry &entry = **found;
      auto const held = clients.find(client);
      if(held == clients.end()) {
        return {};
      }
      std::string why;
      auto const modes = watch_modes(entry, params, why);
      if(!why.empty()) {
        return refuse(who, id, "bad_request", why, log);
      }
      std::shared_ptr<SendQueue> const &queue = held->second->queue;
      queue->set_streams(device_id, modes);
      entry.users.insert(client);
      bool const first = entry.watchers.insert(client).second;
      auto const queued = queue_answer(queue, client, id, nlohmann::json::object(), log);
      if(first) {                            // a client that watches again only changes its stream choices
        entry.stats.new_window(clock.now()); // the frame statistics start with the first watcher
        if(entry.cache.has_schema) {
          queue->push_text(event("device.schema", {{"device", device_id}, {"schema", device::to_json(entry.cache.schema)}}));
          queue->push_text(values_event(entry, entry.cache.values, entry.cache.settings_sequence));
        }
        push_state(entry, *queue);
        if(entry.level != nullptr) {
          queue->push_text(level_event(entry));
        }
        if(entry.manual != nullptr) {
          queue->push_text(manual_event(entry));
        }
        entry.runner->watch(); // the runner reads every value and starts the acquire loop
      }
      return queued;
    }();
  }
  write_answer(answered);
}

void DeviceManager::Impl::do_unwatch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                                     RequestLog const &log) {
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    answered = [&]() -> QueuedAnswer {
      auto const found = find_entry(device_id);
      if(!found.has_value()) {
        return refuse(who, id, found.error(), log);
      }
      DeviceEntry &entry = **found;
      if(entry.watchers.erase(client) > 0) {
        entry.runner->unwatch(); // the runner's watch count follows the watcher set, one per client
      }
      drop_measures(entry, client);
      return queue_answer(queue_of(who), client, id, nlohmann::json::object(), log);
    }();
  }
  write_answer(answered);
}

// The runner's schema event: the cache takes the schema and the values, and everyone who asked to open is answered.
void DeviceManager::Impl::on_schema(DeviceEntry &entry, device::Schema schema, device::Values const &values, std::uint64_t sequence) {
  std::vector<OpenWaiter> waiters;
  std::string opened;
  {
    std::scoped_lock const lock{mutex};
    bool const first_schema = !entry.cache.has_schema;
    measure::add_spectrum_streams(schema);
    measure::add_iq_view_streams(schema);
    entry.cache.schema_of_iq = std::make_shared<device::Schema const>(schema);
    entry.cache.spectrum_schema = std::make_shared<device::Schema const>(measure::spectrum_schema(schema));
    entry.cache.schema = std::move(schema);
    entry.cache.has_schema = true;
    // a parameter the new schema does not have (another mode's) has no value any more
    std::erase_if(entry.cache.values, [&entry](auto const &held) {
      return std::ranges::none_of(entry.cache.schema.parameters, [&held](auto const &parameter) { return parameter.id == held.first; });
    });
    merge_values(entry.cache, values, sequence);
    device::Values reported = values;
    label_calibration(entry, reported);
    check_manual(entry);
    autoload_level(entry);
    if(entry.label.empty()) {
      entry.label = entry.cache.schema.device_label;
    }
    if(first_schema) {
      opened = "opened " + entry.id + " " + entry.address + " " + entry.label;
    }
    waiters.swap(entry.opening);
    if(entry.recording && std::ranges::none_of(entry.cache.schema.streams, [&](device::Stream const &stream) {
         return stream.kind == device::StreamKind::iq && stream.id == entry.recorder->stream();
       })) {
      entry.recorder->stop("the device left the IQ mode");
    }
    std::string why;
    auto const defaults = watch_modes(entry, nlohmann::json::object(), why);
    for(auto const &client : entry.watchers) { // a schema with new streams: the watchers get their kind defaults
      auto const held = clients.find(client);
      if(held != clients.end()) {
        held->second->queue->set_streams(entry.id, defaults, true);
      }
    }
    push_to_watchers(entry, event("device.schema", {{"device", entry.id}, {"schema", device::to_json(entry.cache.schema)}}));
    push_to_watchers(entry, values_event(entry, entry.cache.values, entry.cache.settings_sequence));
  }
  if(!opened.empty()) {
    logging::server_log(device::Level::info, opened);
  }
  for(auto const &waiter : waiters) {
    reply(waiter.client, waiter.id, nlohmann::json{{"device", entry.id}}, waiter.log);
  }
}

void DeviceManager::Impl::on_values(DeviceEntry &entry, device::Values const &values, std::uint64_t sequence) {
  std::scoped_lock const lock{mutex};
  merge_values(entry.cache, values, sequence);
  device::Values reported = values;
  label_calibration(entry, reported);
  push_to_watchers(entry, values_event(entry, reported, entry.cache.settings_sequence));
  check_manual(entry);
}

// An acquire call began: its frames are timed from here.
void DeviceManager::Impl::on_acquire_started(DeviceEntry &entry) {
  std::scoped_lock const lock{mutex};
  entry.stats.acquire_begin = clock.now();
}

// One frame is encoded once and its bytes are shared by every client that receives the stream; a client with layer-2
// settings on it gets its own processed frame instead.
void DeviceManager::Impl::on_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &raw) {
  std::vector<std::shared_ptr<IqJob>> retired; // destroyed, and so joined, after the lock is released
  std::scoped_lock const lock{mutex};
  auto const frame = level_frame(entry, calibrate_frame(entry, raw));
  if(entry.recording && frame->stream == entry.recorder->stream()) {
    entry.recorder->push(frame, entry.cache.schema_of_iq); // the recording takes the stream whatever the clients watch
  }
  if(entry.calibrating != nullptr && entry.calibrating->corrected && frame->stream == entry.calibrating->stream) {
    entry.calibrating->queue(frame);
  }
  if(entry.watchers.empty()) {
    return;
  }
  count_frame(entry.stats, clock.now());
  entry.last_frames[frame->stream] = frame; // the device's last raw frame, for the measure.load check
  nlohmann::json extra;
  if(auto const warning = measure::input_warning(*frame, entry.cache.schema, entry.cache.values); warning.has_value()) {
    extra = input_warning_json(warning.value());
  }
  EncodedFrame shared;
  for(ClientId const &watcher : entry.watchers) {
    auto const client = clients.find(watcher);
    if(client == clients.end() || !client->second->queue->wants(entry.id, frame->stream)) {
      continue;
    }
    auto &memory = entry.memories[std::pair{watcher, frame->stream}];
    EncodedFrame bytes = measured_frame(entry, watcher, frame, memory, extra);
    if(bytes == nullptr) {
      if(shared == nullptr) {
        shared = std::make_shared<std::string const>(device::encode_frame(*frame, entry.id, extra));
      }
      bytes = shared;
    }
    client->second->queue->push_frame(entry.id, frame->stream, std::move(bytes));
  }
  feed_computed(entry, frame, retired);
}

void DeviceManager::Impl::on_busy(DeviceEntry &entry, std::optional<steady_time> until, std::string note) {
  std::scoped_lock const lock{mutex};
  entry.cache.busy_until = until;
  entry.cache.busy_note = std::move(note);
  push_to_watchers(entry, event("device.busy",
                                {{"device", entry.id}, {"busy", until.has_value()}, {"until", until_json(until)}, {"note", entry.cache.busy_note}}));
}

void DeviceManager::Impl::on_unresponsive(DeviceEntry &entry, std::optional<steady_time> since) {
  std::string note;
  {
    std::scoped_lock const lock{mutex};
    entry.cache.unresponsive_since = since;
    push_to_watchers(entry, event("device.unresponsive", {{"device", entry.id}, {"since", until_json(since)}}));
    note = since.has_value() ? entry.id + " unresponsive since " + until_json(since).get<std::string>() : entry.id + " responsive again";
  }
  logging::server_log(device::Level::info, note);
}

// The progress of an action goes to the client that started it; the sweep's progress goes to the watchers.
void DeviceManager::Impl::on_progress(DeviceEntry &entry, device::OperationId operation, double fraction, std::string note) {
  std::scoped_lock const lock{mutex};
  if(operation == 0) {
    push_to_watchers(entry, event("device.progress", {{"device", entry.id}, {"fraction", fraction_json(fraction)}, {"note", std::move(note)}}));
    return;
  }
  for(auto const &[id, held] : operations) {
    if(held->entry.lock().get() != &entry || held->runner_op != operation) {
      continue;
    }
    auto const client = clients.find(held->client);
    if(client == clients.end()) {
      return;
    }
    client->second->queue->push_text(
        event("operation.progress", {{"operation", held->id}, {"fraction", fraction_json(fraction)}, {"note", std::move(note)}}));
    return;
  }
}

} // namespace rfbench::server
