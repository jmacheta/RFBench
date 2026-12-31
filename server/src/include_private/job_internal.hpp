#ifndef RFBENCH_SERVER_JOB_INTERNAL_HPP
#define RFBENCH_SERVER_JOB_INTERNAL_HPP

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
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
  auto const number = value == nullptr ? std::nullopt : device::as_number(*value);
  return number.has_value() && std::isfinite(*number) ? number : std::nullopt;
}
// A time a device states, as a wait: none for NaN or below 0, at most a day.
[[nodiscard]] inline std::chrono::steady_clock::duration patience_of(double seconds) {
  constexpr double day = 24 * 60 * 60;
  if(!(seconds > 0)) {
    return {};
  }
  return std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(std::min(seconds, day)));
}
inline bool writable(device::Parameter const *parameter) { return parameter != nullptr && parameter->access != device::Access::read; }

struct JobNames {
  std::string client;    // who started it
  std::string device;    // the device id whose frames it collects
  std::string operation; // oN
};

struct JobKind {
  std::string kind;       // as the messages name it
  std::string stream{};   // whose blocks are queued in `frames` instead of `frame`
  bool corrected = false; // the job takes the frames as the clients get them, not the raw ones
};

// The manager's mutex may be held while `mutex` is taken, never the other way.
struct Job {
  Job(JobNames names, JobKind what)
      : client(std::move(names.client)), device(std::move(names.device)), operation(std::move(names.operation)), kind(std::move(what.kind)),
        stream(std::move(what.stream)), corrected(what.corrected) {}

  std::string const client;
  std::string const device;
  std::string const operation;
  std::string const kind;
  std::string const stream;
  bool const corrected;

  device::Mutex mutex;
  std::condition_variable changed; // a call of the job finished, a frame came, or one of the flags below was set
  bool cancelled RFBENCH_GUARDED_BY(mutex) = false;
  std::string lost RFBENCH_GUARDED_BY(mutex);                              // the device that closed itself, empty while all are there
  std::shared_ptr<device::Frame const> frame RFBENCH_GUARDED_BY(mutex);    // the last raw one that has not been looked at
  std::chrono::steady_clock::time_point arrived RFBENCH_GUARDED_BY(mutex); // when `frame`, or a part of a sweep, came
  std::atomic<bool> finished{false};                                       // its thread has left the manager alone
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

enum class Accept { exact, coerced, any }; // what a write accepts from the device; `any` leaves rejected entries to the caller
enum class When { running, restoring };    // neither a cancel nor a lost device ends a restoring call

inline Result<void> taken(Result<device::WriteReport> const &report) {
  return report.transform([](auto const &) {});
}

// Blocking calls on the devices' runners; a cancel or a lost device ends the wait.
class DeviceManager::Impl::JobCalls {
public:
  using Entry = std::shared_ptr<DeviceEntry>;

  JobCalls(DeviceManager::Impl &manager, std::shared_ptr<Job> run) : manager(manager), run(std::move(run)) { RFBENCH_ASSERT(this->run != nullptr); }

  [[nodiscard]] std::optional<Error> stopped_locked() const RFBENCH_REQUIRES(run->mutex);
  [[nodiscard]] std::optional<Error> stopped() const;
  // Some analyzers answer nothing until their sweep has ended, and the time they state for one is too short.
  [[nodiscard]] static std::chrono::steady_clock::duration running_sweep(DeviceEntry const &entry);

  template <class T, class Enqueue> Result<T> call(Entry const &entry, When when, Enqueue enqueue) {
    RFBENCH_ASSERT(entry != nullptr);
    bool const restoring = when == When::restoring;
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

  Result<Values> read(Entry const &entry, std::vector<device::Id> ids, When when = When::running);
  Result<device::WriteReport> write(Entry const &entry, Values changes, Accept accept, When when = When::running);
  // At least one: waits until the deadline. `what` names what did not come.
  Result<std::deque<std::shared_ptr<device::Frame const>>> take_frames(std::chrono::steady_clock::time_point deadline, std::string const &what);
  void tell_client(EventName name, nlohmann::json params);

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
    writes([&](auto const &done) {
      if(!done && done.error().code != Code::disconnected) {
        logging::server_log(device::Level::warning, run->kind + " " + run->operation + ": restoring: " + done.error().message);
        problem += (problem.empty() ? "" : "; ") + done.error().message;
      }
    });
    return problem;
  }

  // Takes the job off its devices and stops watching the first; the job's thread is done with them.
  void release(std::initializer_list<Entry> entries) RFBENCH_REQUIRES(manager.mutex) RFBENCH_PRE(entries.size() > 0 && *entries.begin() != nullptr);
  // The devices are free again and `operation.done` goes out.
  void finish(Result<nlohmann::json> result, std::string const &restore_problem, std::initializer_list<Entry> entries)
      RFBENCH_PRE(entries.size() > 0 && *entries.begin() != nullptr);

  DeviceManager::Impl &manager; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): it joins the threads
  std::shared_ptr<Job> const run;
};

} // namespace rfbench::server

#endif
