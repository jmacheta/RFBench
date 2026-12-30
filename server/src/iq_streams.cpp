// One thread per (iq stream, settings), fed by the frame fan-out. The computations run without any lock.

#include <algorithm>
#include <map>
#include <memory>
#include <stop_token>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "iq_job.hpp"
#include "rfbench/transport/contract.hpp"
#include "server_internal.hpp"

namespace rfbench::server {
namespace {

IqSpec spec_of(std::map<std::pair<ClientId, device::Id>, measure::Processor> const &measures, ClientId const &client, device::Id const &stream) {
  auto const held = measures.find(std::pair{client, stream});
  auto const *const settings = held == measures.end() ? nullptr : &held->second.settings();
  if(stream.ends_with(".spectrum")) {
    return settings == nullptr ? measure::SpectrumSpec{} : settings->spectrum.value_or(measure::SpectrumSpec{});
  }
  return settings == nullptr ? measure::IqViewSpec{} : settings->iq_view.value_or(measure::IqViewSpec{});
}

} // namespace

// The unused jobs go to `retired`, which the caller destroys after it released the mutex: joining a thread that waits for it
// would never end.
void DeviceManager::Impl::feed_computed(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &frame,
                                        std::vector<std::shared_ptr<IqJob>> &retired) {
  std::vector<std::pair<IqSpec, measure::IqView::Wanted>> wanted;
  for(auto const &computed : entry.cache.schema.streams) {
    if(computed.source != frame->stream || computed.id.ends_with(run_suffix)) {
      continue;
    }
    for(ClientId const &watcher : entry.watchers) {
      auto const client = clients.find(watcher);
      if(client != clients.end() && client->second->queue->wants(entry.id, computed.id)) {
        auto const spec = spec_of(entry.measures, watcher, computed.id);
        auto held = std::ranges::find(wanted, spec, &std::pair<IqSpec, measure::IqView::Wanted>::first);
        if(held == wanted.end()) {
          held = wanted.insert(held, {spec, {.demod = false, .ccdf = false}});
        }
        auto &views = held->second;
        views.demod = views.demod || computed.id.ends_with(".demod") || computed.id.ends_with(".audio");
        views.ccdf = views.ccdf || computed.id.ends_with(".ccdf");
      }
    }
  }
  std::erase_if(entry.iq_jobs, [&](std::shared_ptr<IqJob> &job) {
    if(job->source != frame->stream || std::ranges::contains(wanted, job->spec, &std::pair<IqSpec, measure::IqView::Wanted>::first)) {
      return false;
    }
    job->thread.request_stop();
    retired.push_back(std::move(job));
    return true;
  });
  for(auto const &[spec, views] : wanted) {
    auto found = std::ranges::find_if(entry.iq_jobs, [&](auto const &job) { return job->source == frame->stream && job->spec == spec; });
    if(found == entry.iq_jobs.end()) {
      auto job = std::make_shared<IqJob>();
      job->source = frame->stream;
      job->spec = spec;
      job->thread = std::jthread{[this, &entry, &self = *job](std::stop_token const &stop) { run_job(stop, entry, self); }};
      entry.iq_jobs.push_back(std::move(job));
      found = std::prev(entry.iq_jobs.end());
    }
    (*found)->queue.push(IqBlock{.frame = frame, .schema = entry.cache.schema_of_iq, .views = views});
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
        computed = computation.add(*popped->block.frame, *popped->block.schema, popped->block.views);
      } else {
        computed = computation.add(*popped->block.frame, *popped->block.schema);
      }
      for(auto const &frame : computed) {
        device::Lock const lock{mutex};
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

// Through the watchers' layer 2.
void DeviceManager::Impl::deliver_computed(DeviceEntry &entry, IqJob const &job, std::shared_ptr<device::Frame const> const &computed) {
  if(!entry.ready()) {
    return;
  }
  RFBENCH_ASSERT(computed != nullptr && entry.cache.spectrum_schema != nullptr);
  auto const frame = level_frame(entry, computed);
  entry.last_frames[frame->stream] = frame;
  FrameToSend outgoing{.frame = frame, .schema = *entry.cache.spectrum_schema};
  for(ClientId const &watcher : entry.watchers) {
    if(spec_of(entry.measures, watcher, frame->stream) == job.spec) {
      send_frame(entry, watcher, outgoing);
    }
  }
}

} // namespace rfbench::server
