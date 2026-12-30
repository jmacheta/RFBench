#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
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
#include "jobs_internal.hpp"
#include "monitor_internal.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::server {
namespace {

// As UTC; null for "no end in sight".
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

// null for time_point::max() and for no end at all.
nlohmann::json DeviceManager::Impl::until_json(std::optional<steady_time> until) const { return until_of(until, steady_base, system_base); }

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

namespace {

template <typename Entry> nlohmann::json schema_event(Entry const &entry) {
  return event("device.schema", {{"device", entry.id}, {"schema", device::to_json(entry.cache.schema)}, {"jobs", jobs_of(entry.cache.schema)}});
}

} // namespace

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

// Everyone who asked to open is answered now.
void DeviceManager::Impl::on_schema(DeviceEntry &entry, device::Schema schema, device::Values values, std::uint64_t sequence) {
  std::vector<OpenWaiter> waiters;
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
    merge_values(entry.cache, values, sequence);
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
    reply(waiter.client, waiter.id, nlohmann::json{{"device", entry.id}}, waiter.log);
  }
}

void DeviceManager::Impl::on_values(DeviceEntry &entry, device::Values values, std::uint64_t sequence) {
  device::Lock const lock{mutex};
  merge_values(entry.cache, values, sequence);
  label_calibration(entry, values);
  push_to_watchers(entry, values_event(entry, values, entry.cache.settings_sequence));
  check_manual(entry);
}

void DeviceManager::Impl::on_acquire_started(DeviceEntry &entry) {
  device::Lock const lock{mutex};
  entry.stats.acquire_begin = clock.now();
}

namespace {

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

// Outside a run one sweep per settings is timed, against the one before it; a run times its own.
void DeviceManager::Impl::time_sweep(DeviceEntry &entry, device::Frame const &frame) const {
  auto const setting = [&entry](char const *tag, device::Values const &values) -> std::optional<device::Value> {
    auto const *const parameter = device::find_tagged(entry.cache.schema.parameters, tag);
    auto const *const value = parameter == nullptr ? nullptr : device::find_value(values, parameter->id);
    return value == nullptr ? std::nullopt : std::optional{*value};
  };
  auto const continuous = setting("spectrum.continuous", entry.cache.values);
  bool const *const running = continuous ? std::get_if<bool>(&*continuous) : nullptr;
  // Single sweeps are apart by whoever asks for them.
  if(entry.job != nullptr || !frame.complete || frame.x.unit != "Hz" || running == nullptr || !*running) {
    entry.sweep_before.reset();
    return;
  }
  auto const now = clock.now();
  auto const before = std::exchange(entry.sweep_before, std::pair{frame.settings_sequence, now});
  if(!before || before->first != frame.settings_sequence || entry.timed_sequence == frame.settings_sequence) {
    return;
  }
  auto const rbw = setting("spectrum.rbw", frame.provenance);
  if(frame.channels.empty()) {
    return;
  }
  auto const count = std::visit([](auto const &data) { return data.size(); }, frame.channels.front().data);
  auto const points = frequencies_of(frame, count);
  if(!rbw || points.size() < 2) {
    return;
  }
  entry.timed_sequence = frame.settings_sequence;
  entry.times.add(points.back() - points.front(), device::as_number(*rbw).value_or(0), std::chrono::duration<double>(now - before->second).count());
}

// Encoded once for every client without layer-2 settings on the stream; the others get their own processed frame.
void DeviceManager::Impl::on_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &raw) {
  if(auto const sweep = deliver_frame(entry, raw); sweep.has_value()) {
    judge(entry, *sweep);
  }
}

std::optional<DeviceManager::Impl::Judging> DeviceManager::Impl::deliver_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &raw) {
  std::vector<std::shared_ptr<IqJob>> retired; // destroyed, and so joined, after the lock is released
  device::Lock const lock{mutex};
  RFBENCH_ASSERT(entry.cache.has_schema); // the runner tells the schema before the first frame
  bool const running = raw->swept.has_value();
  auto const frame = level_frame(entry, calibrate_frame(entry, running ? over_last(raw, entry.last_raw[raw->stream]) : raw));
  if(!running) {
    entry.last_raw[raw->stream] = raw;
    time_sweep(entry, *raw);
  }
  if(entry.recording && frame->stream == entry.recorder->stream()) {
    RFBENCH_ASSERT(entry.recorder != nullptr);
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
  Outgoing outgoing{.frame = frame, .schema = entry.cache.schema};
  for(ClientId const &watcher : entry.watchers) {
    send_frame(entry, watcher, outgoing);
  }
  feed_computed(entry, frame, retired);
  return judging;
}

void DeviceManager::Impl::send_frame(DeviceEntry &entry, ClientId const &watcher, Outgoing &outgoing) {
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
  push_to_watchers(entry, event("device.busy",
                                {{"device", entry.id}, {"busy", until.has_value()}, {"until", until_json(until)}, {"note", entry.cache.busy_note}}));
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
