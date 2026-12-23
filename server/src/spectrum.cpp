// The computed spectra of IQ streams: one thread per (iq stream, spectrum settings) of a device, fed by the frame
// fan-out. The FFTs run without any lock; delivery takes the manager mutex like the fan-out does.

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "server_internal.hpp"
#include "spectrum_job.hpp"

namespace rfbench::server {
namespace {

// The settings a client has on a computed stream.
measure::SpectrumSpec spec_of(std::map<std::pair<ClientId, device::Id>, measure::Processor> const &measures,
                              ClientId const &client, device::Id const &stream) {
  auto const held = measures.find(std::pair{client, stream});
  return held == measures.end() ? measure::SpectrumSpec{}
                                      : held->second.settings().spectrum.value_or(measure::SpectrumSpec{});
}

} // namespace

// Queues one IQ frame for the spectra its watchers want, starts the missing ones and hands the unused to `retired`,
// which the caller destroys after it released the mutex: joining a thread that waits for it would never end.
void DeviceManager::Impl::feed_spectra(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &frame,
                                       std::vector<std::shared_ptr<SpectrumJob>> &retired) {
  auto const computed = std::ranges::find(entry.cache.schema.streams, frame->stream, &device::Stream::source);
  if (computed == entry.cache.schema.streams.end()) {
    return;
  }
  std::vector<measure::SpectrumSpec> wanted;
  for (ClientId const &watcher : entry.watchers) {
    auto const client = clients.find(watcher);
    if (client != clients.end() && client->second->queue->wants(entry.id, computed->id)) {
      auto const spec = spec_of(entry.measures, watcher, computed->id);
      if (!std::ranges::contains(wanted, spec)) {
        wanted.push_back(spec);
      }
    }
  }
  std::erase_if(entry.spectra, [&](std::shared_ptr<SpectrumJob> &job) {
    if (job->source != frame->stream || std::ranges::contains(wanted, job->spec)) {
      return false;
    }
    job->thread.request_stop();
    retired.push_back(std::move(job));
    return true;
  });
  for (auto const &spec : wanted) {
    auto found = std::ranges::find_if(
        entry.spectra, [&](auto const &job) { return job->source == frame->stream && job->spec == spec; });
    if (found == entry.spectra.end()) {
      auto job = std::make_shared<SpectrumJob>();
      job->source = frame->stream;
      job->spec = spec;
      job->thread = std::jthread{[this, &entry, &self = *job](std::stop_token const &stop) {
        run_spectrum(stop, entry, self);
      }};
      entry.spectra.push_back(std::move(job));
      found = std::prev(entry.spectra.end());
    }
    (*found)->queue.push(IqBlock{.frame = frame, .schema = entry.cache.schema_of_iq});
  }
}

void DeviceManager::Impl::run_spectrum(std::stop_token const &stop, DeviceEntry &entry, SpectrumJob &job) {
  measure::IqSpectrum spectrum{job.spec};
  while (auto const popped = job.queue.pop(stop)) {
    if (popped->lost) {
      spectrum.drop();
    }
    for (auto const &frame : spectrum.add(*popped->block.frame, *popped->block.schema)) {
      std::scoped_lock const lock{mutex};
      if (!stop.stop_requested()) {
        deliver_spectrum(entry, job, frame);
      }
    }
  }
}

// One computed frame to the watchers that want its stream with the job's settings, through their layer 2.
void DeviceManager::Impl::deliver_spectrum(DeviceEntry &entry, SpectrumJob const &job,
                                           std::shared_ptr<device::Frame const> const &frame) {
  if (!entry.ready()) {
    return;
  }
  entry.last_frames[frame->stream] = frame;
  nlohmann::json extra;
  if (auto const warning = measure::input_warning(*frame, *entry.cache.spectrum_schema, entry.cache.values);
      warning.has_value()) {
    extra = input_warning_json(warning.value());
  }
  EncodedFrame shared;
  for (ClientId const &watcher : entry.watchers) {
    auto const client = clients.find(watcher);
    if (client == clients.end() || !client->second->queue->wants(entry.id, frame->stream) ||
        !(spec_of(entry.measures, watcher, frame->stream) == job.spec)) {
      continue;
    }
    auto &memory = entry.memories[std::pair{watcher, frame->stream}];
    EncodedFrame bytes = measured_frame(entry, watcher, frame, memory, extra);
    if (bytes == nullptr) {
      if (shared == nullptr) {
        shared = std::make_shared<std::string const>(device::encode_frame(*frame, entry.id, extra));
      }
      bytes = shared;
    }
    client->second->queue->push_frame(entry.id, frame->stream, std::move(bytes));
  }
}

} // namespace rfbench::server
