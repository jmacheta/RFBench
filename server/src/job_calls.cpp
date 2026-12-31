#include <utility>

#include "job_internal.hpp"
#include "rfbench/device/helpers.hpp"

namespace rfbench::server {

std::optional<Error> DeviceManager::Impl::JobCalls::stopped_locked() const {
  if(!run->lost.empty()) {
    return Error{.code = Code::disconnected, .message = run->lost + " was lost", .id = ""};
  }
  if(run->cancelled) {
    return Error{.code = Code::cancelled, .message = "the " + run->kind + " was cancelled", .id = ""};
  }
  return std::nullopt;
}

std::optional<Error> DeviceManager::Impl::JobCalls::stopped() const {
  device::Lock const lock{run->mutex};
  return stopped_locked();
}

std::chrono::steady_clock::duration DeviceManager::Impl::JobCalls::running_sweep(DeviceEntry const &entry) {
  auto const *const sweep_time = device::find_tagged(entry.cache.schema.parameters, "spectrum.sweep_time");
  auto const *const value = sweep_time == nullptr ? nullptr : device::find_value(entry.cache.values, sweep_time->id);
  double const seconds = value == nullptr ? 0 : device::as_number(*value).value_or(0);
  return std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(2 * seconds));
}

Result<Values> DeviceManager::Impl::JobCalls::read(Entry const &entry, std::vector<device::Id> ids, When when) {
  return call<Values>(entry, when, [&](device::DeviceRunner &runner, auto done) { runner.read(std::move(ids), std::move(done)); });
}

Result<device::WriteReport> DeviceManager::Impl::JobCalls::write(Entry const &entry, Values changes, Accept accept, When when) {
  auto report =
      call<device::WriteReport>(entry, when, [&](device::DeviceRunner &runner, auto done) { runner.write(std::move(changes), std::move(done)); });
  if(!report || accept == Accept::any) {
    return report;
  }
  for(auto const &result : report->results) {
    bool const refused = accept == Accept::exact ? result.outcome != device::Outcome::applied : result.outcome == device::Outcome::rejected;
    if(refused) {
      return failed(Code::device_error, entry->id + " did not take " + result.id + ": " + result.message);
    }
  }
  return report;
}

Result<std::deque<std::shared_ptr<device::Frame const>>> DeviceManager::Impl::JobCalls::take_frames(std::chrono::steady_clock::time_point deadline,
                                                                                                    std::string const &what) {
  device::Lock lock{run->mutex};
  RFBENCH_ASSERT(!run->stream.empty());
  // frames that keep coming do not move the deadline
  if(std::chrono::steady_clock::now() > deadline ||
     !run->changed.wait_until(lock, deadline, [&]() RFBENCH_REQUIRES(run->mutex) { return !run->frames.empty() || stopped_locked().has_value(); })) {
    return failed(Code::timeout, what);
  }
  if(auto error = stopped_locked(); error.has_value()) {
    return std::unexpected(std::move(*error));
  }
  return std::exchange(run->frames, {});
}

void DeviceManager::Impl::JobCalls::tell_client(EventName name, nlohmann::json params) {
  device::Lock const lock{manager.mutex};
  if(auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
    client->second->queue->push_text(event(name, std::move(params)));
  }
}

void DeviceManager::Impl::JobCalls::finish(Result<nlohmann::json> result, std::string const &restore_problem, std::initializer_list<Entry> entries) {
  nlohmann::json done{{"operation", run->operation}};
  logging::server_log(result ? device::Level::info : device::Level::warning,
                      run->kind + " " + run->operation + ": " + (result ? "done" : result.error().message));
  if(result) {
    done["result"] = std::move(*result);
  } else {
    done["error"] = device::to_json(result.error());
  }
  if(!restore_problem.empty()) {
    done["restore_problem"] = restore_problem;
  }
  {
    device::Lock const lock{manager.mutex};
    release(entries);
    manager.operations.erase(run->operation);
    if(auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
      client->second->queue->push_text(event("operation.done", std::move(done)));
    }
  }
}

void DeviceManager::Impl::JobCalls::release(std::initializer_list<Entry> entries) {
  for(auto const &entry : entries) {
    if(entry != nullptr && entry->job == run) {
      entry->job.reset();
    }
  }
  if(auto const &first = *entries.begin(); first->runner != nullptr && !first->dead) {
    first->runner->unwatch();
  }
  run->finished = true;
}

} // namespace rfbench::server
