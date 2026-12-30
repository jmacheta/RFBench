#ifndef RFBENCH_SERVER_JOB_INTERNAL_HPP
#define RFBENCH_SERVER_JOB_INTERNAL_HPP

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <expected>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "server_internal.hpp"

namespace rfbench::server {

using device::Code;
using device::Error;
using device::Value;
using device::Values;
template <class T> using Result = std::expected<T, Error>;

constexpr auto call_timeout = std::chrono::seconds(30); // a write, or a read of coefficient tables

inline std::unexpected<Error> failed(Code code, std::string message) {
  return std::unexpected(Error{.code = code, .message = std::move(message), .id = ""});
}
inline std::optional<double> number_in(Values const &values, std::string_view id) {
  Value const *const value = device::find_value(values, id);
  return value == nullptr ? std::nullopt : device::as_number(*value);
}
inline bool writable(device::Parameter const *parameter) { return parameter != nullptr && parameter->access != device::Access::read; }

// The manager's mutex may be held while `mutex` is taken, never the other way.
struct Job {
  std::string client;               // who started it
  std::string device;               // the device id whose frames it collects
  std::string operation;            // oN
  std::string kind = "calibration"; // as the messages name it
  bool corrected = false;           // the job takes the frames as the clients get them, not the raw ones

  device::Mutex mutex;
  std::condition_variable changed; // a call of the job finished, a frame came, or one of the flags below was set
  bool cancelled RFBENCH_GUARDED_BY(mutex) = false;
  std::string lost RFBENCH_GUARDED_BY(mutex);                              // the device that closed itself, empty while all are there
  std::shared_ptr<device::Frame const> frame RFBENCH_GUARDED_BY(mutex);    // the last raw one that has not been looked at
  std::chrono::steady_clock::time_point arrived RFBENCH_GUARDED_BY(mutex); // when `frame`, or a part of a sweep, came
  std::atomic<bool> finished{false};                                       // its thread has left the manager alone
  // The stream whose blocks are queued in `frames` instead of `frame`.
  std::string stream;
  std::deque<std::shared_ptr<device::Frame const>> frames RFBENCH_GUARDED_BY(mutex);
  bool prompting RFBENCH_GUARDED_BY(mutex) = false;
  std::optional<double> answered_level_dbm RFBENCH_GUARDED_BY(mutex); // what the operator set, when it is not the level asked for

  // The oldest is dropped when the job falls behind.
  void queue(std::shared_ptr<device::Frame const> const &frame_in) {
    constexpr std::size_t held_frames = 256;
    device::Lock const lock{mutex};
    frames.push_back(frame_in);
    if(frames.size() > held_frames) {
      frames.pop_front();
    }
    changed.notify_all();
  }

  void cancel() {
    device::Lock const lock{mutex};
    cancelled = true;
    changed.notify_all();
  }

  void lose(std::string const &gone) {
    device::Lock const lock{mutex};
    lost = gone;
    changed.notify_all();
  }
};

// Blocking calls on the devices' runners; a cancel or a lost device ends the wait.
class DeviceManager::Impl::JobCalls {
public:
  using Entry = std::shared_ptr<DeviceManager::Impl::DeviceEntry>;

protected:
  JobCalls(DeviceManager::Impl &manager, std::shared_ptr<Job> run) : manager(manager), run(std::move(run)) {}

  // Neither ends a restoring call.
  [[nodiscard]] std::optional<Error> stopped_locked() const RFBENCH_REQUIRES(run->mutex) {
    if(!run->lost.empty()) {
      return Error{.code = Code::disconnected, .message = run->lost + " was lost", .id = ""};
    }
    if(run->cancelled) {
      return Error{.code = Code::cancelled, .message = "the " + run->kind + " was cancelled", .id = ""};
    }
    return std::nullopt;
  }

  [[nodiscard]] std::optional<Error> stopped() const {
    device::Lock const lock{run->mutex};
    return stopped_locked();
  }

  // Some analyzers answer nothing until their sweep has ended, and the time they state for one is too short.
  static std::chrono::steady_clock::duration running_sweep(DeviceEntry const &entry) {
    auto const *const sweep_time = device::find_tagged(entry.cache.schema.parameters, "spectrum.sweep_time");
    auto const *const value = sweep_time == nullptr ? nullptr : device::find_value(entry.cache.values, sweep_time->id);
    double const seconds = value == nullptr ? 0 : device::as_number(*value).value_or(0);
    return std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(2 * seconds));
  }

  template <class T, class Enqueue> Result<T> call(Entry const &entry, bool restoring, Enqueue enqueue) {
    if(!restoring) {
      if(auto error = stopped(); error.has_value()) {
        return std::unexpected(std::move(*error));
      }
    }
    auto const held = std::make_shared<std::optional<Result<T>>>();
    std::chrono::steady_clock::duration patience = call_timeout;
    {
      device::Lock const lock{manager.mutex};
      if(!entry->ready()) {
        return failed(Code::disconnected, entry->id + " was lost");
      }
      patience += running_sweep(*entry);
      enqueue(*entry->runner, [held, run = run](Result<T> result) {
        device::Lock const guard{run->mutex};
        *held = std::move(result);
        run->changed.notify_all();
      });
    }
    device::Lock lock{run->mutex};
    bool const ended = run->changed.wait_for(
        lock, patience, [&]() RFBENCH_REQUIRES(run->mutex) { return held->has_value() || (!restoring && stopped_locked().has_value()); });
    // A lost device's runner answers what it still held as cancelled: the loss is what to report.
    if(auto &result = *held; result.has_value() && (restoring || run->lost.empty())) {
      return std::move(*result);
    }
    if(auto error = stopped_locked(); ended && error.has_value()) {
      return std::unexpected(std::move(*error));
    }
    return failed(Code::timeout, entry->id + " did not answer");
  }

  Result<Values> read(Entry const &entry, std::vector<device::Id> ids, bool restoring = false) {
    return call<Values>(entry, restoring, [&](device::DeviceRunner &runner, auto done) { runner.read(std::move(ids), std::move(done)); });
  }

  // The device must take every entry.
  Result<void> write(Entry const &entry, Values changes, bool restoring = false) {
    auto report = call<device::WriteReport>(entry, restoring,
                                            [&](device::DeviceRunner &runner, auto done) { runner.write(std::move(changes), std::move(done)); });
    if(!report) {
      return std::unexpected(report.error());
    }
    for(auto const &result : report->results) {
      if(result.outcome != device::Outcome::applied) {
        return failed(Code::device_error, entry->id + " did not take " + result.id + ": " + result.message);
      }
    }
    return {};
  }

  // The device may coerce, but must not reject; `report` takes what it answered.
  Result<void> apply(Entry const &entry, Values changes, bool restoring = false, device::WriteReport *report = nullptr) {
    auto answered = call<device::WriteReport>(entry, restoring,
                                              [&](device::DeviceRunner &runner, auto done) { runner.write(std::move(changes), std::move(done)); });
    if(!answered) {
      return std::unexpected(answered.error());
    }
    for(auto const &result : answered->results) {
      if(result.outcome == device::Outcome::rejected) {
        return failed(Code::device_error, entry->id + " did not take " + result.id + ": " + result.message);
      }
    }
    if(report != nullptr) {
      *report = std::move(*answered);
    }
    return {};
  }

  // At least one: waits until the deadline. `what` names what did not come.
  Result<std::deque<std::shared_ptr<device::Frame const>>> take_frames(std::chrono::steady_clock::time_point deadline, std::string const &what) {
    device::Lock lock{run->mutex};
    // frames that keep coming do not move the deadline
    if(std::chrono::steady_clock::now() > deadline || !run->changed.wait_until(lock, deadline, [&]() RFBENCH_REQUIRES(run->mutex) {
         return !run->frames.empty() || stopped_locked().has_value();
       })) {
      return failed(Code::timeout, what);
    }
    if(auto error = stopped_locked(); error.has_value()) {
      return std::unexpected(std::move(*error));
    }
    return std::exchange(run->frames, {});
  }

  void tell_client(EventName name, nlohmann::json params) {
    device::Lock const lock{manager.mutex};
    if(auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
      client->second->queue->push_text(event(name, std::move(params)));
    }
  }

  // What `work` throws fails the job: out of its thread it would end the server, with a generator's output still on.
  static auto guarded(auto const &work) -> decltype(work()) {
    try {
      return work();
    } catch(std::exception const &error) {
      return failed(Code::device_error, error.what());
    }
  }

  // `writes` makes restoring calls and hands each result to `report`; a lost device is skipped. Returns what could not be put back.
  std::string restore_with(auto const &writes) {
    std::string problem;
    writes([&](Result<void> const &done) {
      if(!done && done.error().code != Code::disconnected) {
        logging::server_log(device::Level::warning, run->kind + " " + run->operation + ": restoring: " + done.error().message);
        problem += (problem.empty() ? "" : "; ") + done.error().message;
      }
    });
    return problem;
  }

  // The devices are free again and `operation.done` goes out.
  void finish(Result<nlohmann::json> result, std::string const &restore_problem, std::initializer_list<Entry> entries)
      RFBENCH_PRE(entries.size() > 0 && *entries.begin() != nullptr) {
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
      for(auto const &entry : entries) {
        if(entry != nullptr && entry->job == run) {
          entry->job.reset();
        }
      }
      if(auto const &first = *entries.begin(); first->runner != nullptr && !first->dead) {
        first->runner->unwatch();
      }
      manager.operations.erase(run->operation);
      if(auto const client = manager.clients.find(run->client); client != manager.clients.end()) {
        client->second->queue->push_text(event("operation.done", std::move(done)));
      }
    }
    run->finished = true;
  }

  DeviceManager::Impl &manager; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): it joins the threads
  std::shared_ptr<Job> run;
};

} // namespace rfbench::server

#endif
