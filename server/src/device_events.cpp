// What a device's runner tells: the schema, values, frames, busy and progress.

#include <algorithm>
#include <chrono>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "calibration_internal.hpp"
#include "job_internal.hpp"
#include "monitor_internal.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::server {

namespace {

// 0 keeps what the cache has.
void keep_sequence(auto &cache, std::uint64_t sequence) {
  if(sequence != 0) {
    cache.settings_sequence = sequence;
  }
}

void count_frame(FrameStats &stats, steady_time now) {
  if(stats.last_frame.has_value()) {
    auto const gap = std::chrono::duration<double, std::milli>(now - *stats.last_frame).count();
    stats.interval_sum_ms += gap;
    stats.interval_max_ms = std::max(stats.interval_max_ms, gap);
  }
  stats.acquire_sum_ms += std::chrono::duration<double, std::milli>(now - stats.acquire_begin).count();
  stats.frames += 1;
  stats.last_frame = now;
  stats.acquire_begin = now; // the next frame of the same acquire measures from here
}

/** The points a running sweep has not reached show the sweep before it. */
std::shared_ptr<device::Frame const> over_last(std::shared_ptr<device::Frame const> const &running, std::shared_ptr<device::Frame const> const &last)
    RFBENCH_PRE(running != nullptr && running->swept.has_value() && !running->complete) {
  auto const fits = [](device::Channel const &one, device::Channel const &other) {
    return one.id == other.id && one.unit == other.unit && one.data.index() == other.data.index() &&
           std::visit([](auto const &data) { return data.size(); }, one.data) == std::visit([](auto const &data) { return data.size(); }, other.data);
  };
  if(last == nullptr || !last->complete || last->settings_sequence != running->settings_sequence || last->x.unit != running->x.unit ||
     !std::ranges::equal(running->channels, last->channels, fits)) {
    return running;
  }
  auto merged = std::make_shared<device::Frame>(*last);
  for(auto const &[into, from] : std::views::zip(merged->channels, running->channels)) {
    std::visit(
        [&](auto &data) {
          auto const &fresh = std::get<std::remove_cvref_t<decltype(data)>>(from.data);
          RFBENCH_ASSERT(fresh.size() == data.size() && *running->swept <= data.size());
          std::ranges::copy(fresh | std::views::take(*running->swept), data.begin());
        },
        into.data);
  }
  merged->sequence = running->sequence;
  merged->time_start = running->time_start;
  merged->time = running->time;
  merged->info = running->info;
  merged->complete = false;
  merged->swept = running->swept;
  merged->overload = running->overload;
  return merged;
}

} // namespace

void offer_to_job(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &raw) {
  if(raw->swept.has_value() && entry.job != nullptr && raw->stream == entry.job->stream) {
    device::Lock const lock{entry.job->mutex};
    entry.job->arrived = std::chrono::steady_clock::now();
  }
  if(!raw->swept.has_value() && entry.job != nullptr && entry.job->device == entry.id && !entry.job->corrected) {
    if(entry.job->stream.empty()) {
      device::Lock const lock{entry.job->mutex};
      entry.job->frame = raw;
      entry.job->arrived = std::chrono::steady_clock::now();
      entry.job->changed.notify_all();
    } else if(raw->stream == entry.job->stream) {
      entry.job->queue(raw);
    }
  }
}

// Everyone who asked to open is answered now.
void DeviceManager::Impl::on_schema(DeviceEntry &entry, device::Schema schema, device::Values values, std::uint64_t sequence) {
  std::vector<Caller> waiters;
  std::string opened;
  {
    device::Lock const lock{mutex};
    bool const first_schema = !entry.cache.has_schema;
    measure::add_spectrum_streams(schema);
    measure::add_iq_view_streams(schema);
    add_run_streams(schema);
    entry.cache.schema_of_iq = std::make_shared<device::Schema const>(schema);
    entry.cache.spectrum_schema = std::make_shared<device::Schema const>(measure::spectrum_schema(schema));
    entry.cache.schema = std::move(schema);
    entry.cache.has_schema = true;
    // a parameter the new schema does not have (another mode's) has no value any more
    std::erase_if(entry.cache.values, [&entry](auto const &held) {
      return std::ranges::none_of(entry.cache.schema.parameters, [&held](auto const &parameter) { return parameter.id == held.first; });
    });
    merge_values(entry.cache, values);
    keep_sequence(entry.cache, sequence);
    label_calibration(entry, values);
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
    auto const defaults = default_modes(entry.cache.schema);
    for(auto const &client : entry.watchers) { // a schema with new streams: the watchers get their kind defaults
      auto const held = clients.find(client);
      if(held != clients.end()) {
        held->second->queue->add_streams(entry.id, defaults);
      }
    }
    push_to_watchers(entry, schema_event(entry));
    push_to_watchers(entry, run_event(entry));
    push_to_watchers(entry, values_event(entry, entry.cache.values, entry.cache.settings_sequence));
  }
  if(!opened.empty()) {
    logging::server_log(device::Level::info, opened);
  }
  for(auto const &waiter : waiters) {
    reply(waiter, nlohmann::json{{"device", entry.id}});
  }
}

void DeviceManager::Impl::on_values(DeviceEntry &entry, device::Values values, std::uint64_t sequence) {
  device::Lock const lock{mutex};
  merge_values(entry.cache, values);
  keep_sequence(entry.cache, sequence);
  label_calibration(entry, values);
  push_to_watchers(entry, values_event(entry, values, entry.cache.settings_sequence));
  check_manual(entry);
}

void DeviceManager::Impl::on_acquire_started(DeviceEntry &entry) {
  device::Lock const lock{mutex};
  entry.stats.acquire_begin = clock.now();
}

// Encoded once for every client without layer-2 settings on the stream; the others get their own processed frame.
void DeviceManager::Impl::on_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &raw) {
  RFBENCH_ASSERT(raw != nullptr);
  if(auto const sweep = deliver_frame(entry, raw); sweep.has_value()) {
    judge(entry, *sweep);
  }
}

std::optional<DeviceManager::Impl::Judging> DeviceManager::Impl::deliver_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &raw) {
  std::vector<std::shared_ptr<IqJob>> retired; // destroyed, and so joined, after the lock is released
  device::Lock const lock{mutex};
  RFBENCH_ASSERT(entry.cache.has_schema); // the runner tells the schema before the first frame
  bool const running = raw->swept.has_value();
  auto const shown = running ? over_last(raw, entry.last_raw[raw->stream]) : raw;
  offer_to_job(entry, shown);
  auto const frame = level_frame(entry, calibrate_frame(entry, shown));
  if(!running) {
    entry.last_raw[raw->stream] = raw;
    time_sweep(entry, *raw);
  }
  RFBENCH_ASSERT(!entry.recording || entry.recorder != nullptr);
  if(entry.recording && frame->stream == entry.recorder->stream()) {
    entry.recorder->push(frame, entry.cache.schema_of_iq); // the recording takes the stream whatever the clients watch
  }
  if(entry.job != nullptr && entry.job->corrected && !running && frame->stream == entry.job->stream) {
    entry.job->queue(frame);
  }
  std::optional<Judging> judging;
  if(entry.monitor != nullptr && !running && entry.monitor->running && frame->stream == entry.monitor->stream) {
    judging = Judging{.monitor = entry.monitor, .frame = frame, .schema = entry.cache.schema_of_iq};
  }
  if(entry.watchers.empty()) {
    return judging;
  }
  if(!running) {
    count_frame(entry.stats, clock.now());
  }
  // Not a running sweep, unless it is the first with its settings.
  if(auto &last = entry.last_frames[frame->stream]; !running || last == nullptr || last->settings_sequence < frame->settings_sequence) {
    last = frame;
  }
  FrameToSend outgoing{.frame = frame, .schema = entry.cache.schema};
  for(ClientId const &watcher : entry.watchers) {
    send_frame(entry, watcher, outgoing);
  }
  feed_computed(entry, frame, retired);
  return judging;
}

void DeviceManager::Impl::send_frame(DeviceEntry &entry, ClientId const &watcher, FrameToSend &outgoing) {
  RFBENCH_ASSERT(outgoing.frame != nullptr);
  device::Frame const &frame = *outgoing.frame;
  auto const client = clients.find(watcher);
  if(client == clients.end() || !client->second->queue->wants(entry.id, frame.stream)) {
    return;
  }
  if(!outgoing.extra.has_value()) {
    auto const warning = measure::input_warning(frame, outgoing.schema, entry.cache.values);
    outgoing.extra = warning.has_value() ? input_warning_json(*warning) : nlohmann::json{};
  }
  EncodedFrame bytes = measured_frame(entry, watcher, outgoing.frame, entry.memories[std::pair{watcher, frame.stream}], *outgoing.extra);
  if(bytes == nullptr) {
    if(outgoing.shared == nullptr) {
      outgoing.shared = std::make_shared<std::string const>(device::encode_frame(frame, entry.id, *outgoing.extra));
    }
    bytes = outgoing.shared;
  }
  client->second->queue->push_frame(entry.id, frame.stream, std::move(bytes), frame.swept.has_value());
}

void DeviceManager::Impl::on_busy(DeviceEntry &entry, std::optional<steady_time> until, std::string note) {
  device::Lock const lock{mutex};
  entry.cache.busy_until = until;
  entry.cache.busy_note = std::move(note);
  push_to_watchers(entry, event("device.busy", {{"device", entry.id},
                                                {"busy", until.has_value()},
                                                {"until", until_json(until)},
                                                {"seconds", seconds_until(until)},
                                                {"note", entry.cache.busy_note}}));
}

void DeviceManager::Impl::on_unresponsive(DeviceEntry &entry, std::optional<steady_time> since) {
  std::string note;
  {
    device::Lock const lock{mutex};
    entry.cache.unresponsive_since = since;
    push_to_watchers(entry, event("device.unresponsive", {{"device", entry.id}, {"since", until_json(since)}}));
    note = since.has_value() ? entry.id + " unresponsive since " + until_json(since).get<std::string>() : entry.id + " responsive again";
  }
  logging::server_log(device::Level::info, note);
}

// An action's progress goes to the client that started it, the sweep's to the watchers.
void DeviceManager::Impl::on_progress(DeviceEntry &entry, device::OperationId operation, double fraction, std::string note) {
  device::Lock const lock{mutex};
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
