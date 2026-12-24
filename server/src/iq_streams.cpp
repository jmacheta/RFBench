// What the server computes from IQ streams, spectra and views over time: one thread per (iq stream, settings) of a
// device, fed by the frame fan-out. The computations run without any lock; delivery takes the manager mutex like the
// fan-out does.

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "iq_job.hpp"
#include "server_internal.hpp"

namespace rfbench::server {
namespace {

// The settings a client has on a computed stream.
IqSpec spec_of(std::map<std::pair<ClientId, device::Id>, measure::Processor> const &measures, ClientId const &client, device::Id const &stream) {
  auto const held = measures.find(std::pair{client, stream});
  auto const *const settings = held == measures.end() ? nullptr : &held->second.settings();
  if(stream.ends_with(".spectrum")) {
    return settings == nullptr ? measure::SpectrumSpec{} : settings->spectrum.value_or(measure::SpectrumSpec{});
  }
  return settings == nullptr ? measure::IqViewSpec{} : settings->iq_view.value_or(measure::IqViewSpec{});
}

} // namespace

// Queues one IQ frame for the computations its watchers want, starts the missing ones and hands the unused to
// `retired`, which the caller destroys after it released the mutex: joining a thread that waits for it would never end.
void DeviceManager::Impl::feed_computed(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &frame,
                                        std::vector<std::shared_ptr<IqJob>> &retired) {
  std::vector<IqSpec> wanted;
  std::vector<IqSpec> demodulated; // those whose demodulated streams are watched
  for(auto const &computed : entry.cache.schema.streams) {
    if(computed.source != frame->stream) {
      continue;
    }
    for(ClientId const &watcher : entry.watchers) {
      auto const client = clients.find(watcher);
      if(client != clients.end() && client->second->queue->wants(entry.id, computed.id)) {
        auto const spec = spec_of(entry.measures, watcher, computed.id);
        if(computed.id.ends_with(".demod") || computed.id.ends_with(".audio")) {
          demodulated.push_back(spec);
        }
        if(!std::ranges::contains(wanted, spec)) {
          wanted.push_back(spec);
        }
      }
    }
  }
  std::erase_if(entry.jobs, [&](std::shared_ptr<IqJob> &job) {
    if(job->source != frame->stream || std::ranges::contains(wanted, job->spec)) {
      return false;
    }
    job->thread.request_stop();
    retired.push_back(std::move(job));
    return true;
  });
  for(auto const &spec : wanted) {
    auto found = std::ranges::find_if(entry.jobs, [&](auto const &job) { return job->source == frame->stream && job->spec == spec; });
    if(found == entry.jobs.end()) {
      auto job = std::make_shared<IqJob>();
      job->source = frame->stream;
      job->spec = spec;
      job->thread = std::jthread{[this, &entry, &self = *job](std::stop_token const &stop) { run_job(stop, entry, self); }};
      entry.jobs.push_back(std::move(job));
      found = std::prev(entry.jobs.end());
    }
    (*found)->queue.push(IqBlock{.frame = frame, .schema = entry.cache.schema_of_iq, .demodulate = std::ranges::contains(demodulated, spec)});
  }
}

void DeviceManager::Impl::run_job(std::stop_token const &stop, DeviceEntry &entry, IqJob &job) {
  auto const run = [&](auto computation) {
    while(auto const popped = job.queue.pop(stop)) {
      if(popped->lost) {
        computation.drop();
      }
      std::vector<std::shared_ptr<device::Frame const>> computed;
      if constexpr(std::is_same_v<decltype(computation), measure::IqView>) {
        computed = computation.add(*popped->block.frame, *popped->block.schema, popped->block.demodulate);
      } else {
        computed = computation.add(*popped->block.frame, *popped->block.schema);
      }
      for(auto const &frame : computed) {
        std::scoped_lock const lock{mutex};
        if(!stop.stop_requested()) {
          deliver_computed(entry, job, frame);
        }
      }
    }
  };
  if(auto const *const spec = std::get_if<measure::SpectrumSpec>(&job.spec); spec != nullptr) {
    run(measure::IqSpectrum{*spec});
  } else {
    run(measure::IqView{std::get<measure::IqViewSpec>(job.spec)});
  }
}

// One computed frame to the watchers that want its stream with the job's settings, through their layer 2.
void DeviceManager::Impl::deliver_computed(DeviceEntry &entry, IqJob const &job, std::shared_ptr<device::Frame const> const &computed) {
  if(!entry.ready()) {
    return;
  }
  auto const frame = level_frame(entry, computed);
  entry.last_frames[frame->stream] = frame;
  nlohmann::json extra;
  if(auto const warning = measure::input_warning(*frame, *entry.cache.spectrum_schema, entry.cache.values); warning.has_value()) {
    extra = input_warning_json(warning.value());
  }
  EncodedFrame shared;
  for(ClientId const &watcher : entry.watchers) {
    auto const client = clients.find(watcher);
    if(client == clients.end() || !client->second->queue->wants(entry.id, frame->stream) ||
       !(spec_of(entry.measures, watcher, frame->stream) == job.spec)) {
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
}

} // namespace rfbench::server
