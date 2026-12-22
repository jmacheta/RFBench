#ifndef RFBENCH_DEVICE_TESTS_FAKE_DEVICE_HPP
#define RFBENCH_DEVICE_TESTS_FAKE_DEVICE_HPP

// The runner tests' scripted fake Device, the Recorder of events and device calls, and the Harness that starts a
// DeviceRunner on them with a ManualClock. Every shared piece of test state is an Entry in the Recorder, so waits hold one
// mutex and no lock order between objects can form.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/device/runner.hpp"

namespace rfbench::device::fake {

using SteadyTime = std::chrono::steady_clock::time_point;
using namespace std::chrono_literals;

inline char const *code_name(Code code) {
  switch (code) {
  case Code::invalid_argument:
    return "invalid_argument";
  case Code::unsupported:
    return "unsupported";
  case Code::busy:
    return "busy";
  case Code::timeout:
    return "timeout";
  case Code::cancelled:
    return "cancelled";
  case Code::device_error:
    return "device_error";
  case Code::disconnected:
    return "disconnected";
  case Code::io_error:
    return "io_error";
  }
  return "?";
}

inline char const *stop_name(StopReason reason) {
  switch (reason) {
  case StopReason::none:
    return "none";
  case StopReason::pause:
    return "pause";
  case StopReason::idle:
    return "idle";
  case StopReason::cancel:
    return "cancel";
  case StopReason::close:
    return "close";
  }
  return "?";
}

// One recorded event, device call or done callback, in arrival order, with the thread that produced it.
struct Entry {
  std::string kind;                             // schema, values, frame, busy, unresponsive, progress, closed, log,
                                                // done_values, done_write, acquire_begin, acquire, stop, run, at, begin
  std::uint64_t number = 0;                     // settings sequence, frame sequence, operation id, call count
  std::optional<SteadyTime> time;               // busy until, unresponsive since, clock at a device call
  std::string text;                             // note, stream, label, message, code or reason name, "ok"
  Values values;                                // the values of a values event
  std::thread::id thread = std::this_thread::get_id();
};

// The test's RunnerEvents, Host and recorder. The mutex is recursive so a wait_for predicate can read the log freely.
class Recorder final : public RunnerEvents, public Host {
public:
  void schema(Schema schema, Values values, std::uint64_t settings_sequence) override {
    add(Entry{.kind = "schema", .number = settings_sequence, .text = schema.device_label, .values = std::move(values)});
  }

  void values(Values values, std::uint64_t settings_sequence) override {
    add(Entry{.kind = "values", .number = settings_sequence, .values = std::move(values)});
  }

  std::function<void(Frame const &)> on_frame; // a test hook: looks at the delivered frame

  void frame(std::shared_ptr<Frame const> frame) override {
    if (on_frame) {
      on_frame(*frame);
    }
    add(Entry{.kind = "frame", .number = frame->sequence, .text = frame->stream});
  }

  void acquire_started() override { add(Entry{.kind = "acquire_begin"}); }

  void busy(std::optional<SteadyTime> until, std::string note) override {
    add(Entry{.kind = "busy", .time = until, .text = std::move(note)});
  }

  void unresponsive(std::optional<SteadyTime> since) override { add(Entry{.kind = "unresponsive", .time = since}); }

  void progress(OperationId operation, double fraction, std::string note) override {
    add(Entry{.kind = "progress", .number = operation, .text = std::move(note), .values = {{Id{"f"}, Value{fraction}}}});
  }

  void closed(std::optional<Error> reason) override {
    add(Entry{.kind = "closed", .text = reason ? code_name(reason->code) : std::string{"requested"}});
  }

  void log(Level level, std::string message) override {
    add(Entry{.kind = "log", .number = static_cast<std::uint64_t>(level), .text = std::move(message)});
  }

  [[nodiscard]] std::filesystem::path data_directory() const override { return {}; } // the runner only logs

  void add(Entry entry) {
    std::scoped_lock const lock{mutex};
    entries.push_back(entry);
    if (on_add) {
      on_add(entries.back()); // the event handler runs under the recorder's recursive mutex, on the caller's thread
    }
    condition.notify_all();
  }

  std::function<void(Entry const &)> on_add; // a test hook: what an event handler does to the runner

  [[nodiscard]] std::size_t count(std::string_view kind) {
    std::scoped_lock const lock{mutex};
    std::size_t n = 0;
    for (auto const &entry : entries) {
      n += entry.kind == kind;
    }
    return n;
  }

  // The last entry of the kind, or nullopt.
  [[nodiscard]] std::optional<Entry> last(std::string_view kind) {
    std::scoped_lock const lock{mutex};
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
      if (it->kind == kind) {
        return *it;
      }
    }
    return std::nullopt;
  }

  // The index of the n-th entry of the kind in arrival order, or entries.size() when there are fewer.
  [[nodiscard]] std::size_t index_of(std::string_view kind, std::size_t occurrence) {
    std::scoped_lock const lock{mutex};
    for (std::size_t index = 0; index < entries.size(); ++index) {
      if (entries[index].kind == kind && occurrence-- == 0) {
        return index;
      }
    }
    return entries.size();
  }

  [[nodiscard]] std::vector<Entry> of(std::string_view kind) {
    std::scoped_lock const lock{mutex};
    std::vector<Entry> found;
    for (auto const &entry : entries) {
      if (entry.kind == kind) {
        found.push_back(entry);
      }
    }
    return found;
  }

  // Waits until the predicate holds; predicates touch only this recorder and atomics (tests wait with a real-time
  // limit).
  template <class Predicate> bool wait_for(Predicate &&predicate, std::chrono::milliseconds timeout = 5000ms) {
    std::unique_lock lock{mutex};
    return condition.wait_for(lock, timeout, [&] { return predicate(); });
  }

private:
  mutable std::recursive_mutex mutex;
  std::condition_variable_any condition;
  std::vector<Entry> entries;
};

// Gives the runner a Host that logs into the Recorder; the Recorder itself is owned by the test.
class HostProxy final : public Host {
public:
  explicit HostProxy(Recorder &recorder) : recorder(recorder) {}
  void log(Level level, std::string message) override { recorder.log(level, std::move(message)); }
  [[nodiscard]] std::filesystem::path data_directory() const override { return {}; }

private:
  Recorder &recorder; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): the proxy borrows the recorder the test owns; a pointer would only add a check that can never fail
};

// A Device whose every method is a script the test installs; every call is recorded through the Recorder.
class FakeDevice final : public Device {
public:
  std::function<Schema()> schema_fn;
  std::function<Result<Values>(std::span<const Id>, Progress &)> read_fn;
  std::function<Result<WriteReport>(Values const &, Progress &)> write_fn;
  std::function<Result<Values>(Id const &, Values const &, Progress &)> run_fn;
  std::function<Result<void>(Sink &)> acquire_fn;
  std::function<void()> destructor_fn;
  Recorder *rec = nullptr;

  Schema schema() override { return schema_fn ? schema_fn() : Schema{}; }

  using Device::read;
  Result<Values> read(std::span<const Id> ids, Progress &progress) override {
    return read_fn ? read_fn(ids, progress) : Values{};
  }

  Result<WriteReport> write(Values const &changes, Progress &progress) override {
    if (write_fn) {
      return write_fn(changes, progress);
    }
    WriteReport report;
    report.settings_sequence = 1;
    return report;
  }

  Result<Values> run(Id const &action, Values const &arguments, Progress &progress) override {
    if (rec != nullptr) {
      rec->add(Entry{.kind = "run", .text = action});
    }
    return run_fn ? run_fn(action, arguments, progress) : Values{};
  }

  Result<void> acquire(Sink &sink) override {
    if (rec != nullptr) {
      rec->add(Entry{.kind = "acquire"});
    }
    return acquire_fn ? acquire_fn(sink) : Result<void>{};
  }

  ~FakeDevice() override {
    if (destructor_fn) {
      destructor_fn();
    }
  }
};

// A device that acquires until a stop holds and records which stop it saw.
inline std::function<Result<void>(Sink &, Recorder &)> loop_until_stop() {
  return [](Sink &sink, Recorder &rec) -> Result<void> {
    StopReason reason = StopReason::none;
    while ((reason = sink.stop_requested()) == StopReason::none) {
      std::this_thread::sleep_for(1ms);
    }
    rec.add(Entry{.kind = "stop", .text = stop_name(reason)});
    return {};
  };
}

// The test fixture: clock, recorder and fake device; start() hands them to a runner. Scripts must be installed before
// start(): the runner reads schema() and values() the moment its thread runs.
struct Harness {
  ManualClock clock;
  std::shared_ptr<Recorder> rec = std::make_shared<Recorder>();
  std::unique_ptr<FakeDevice> device = std::make_unique<FakeDevice>();
  FakeDevice *dev = device.get();
  std::unique_ptr<DeviceRunner> runner;

  Harness() { dev->rec = rec.get(); }

  void start() {
    runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<HostProxy>(*rec), *rec, clock);
  }

  ~Harness() {
    if (runner != nullptr) {
      runner->close();
    }
  }

  // acquire_fn that loops until any stop and records it.
  void acquire_loop() {
    auto const loop = loop_until_stop();
    dev->acquire_fn = [loop, rec = rec](Sink &sink) { return loop(sink, *rec); };
  }

  [[nodiscard]] int acquire_calls() { return static_cast<int>(rec->count("acquire")); }
};

// A timed wait of the runner: it fires at its deadline, within one clock-turn step (200 ms) after it, plus scheduling
// slack for the runner's 10 ms wake pass and the test's 20 ms turn period.
inline void expect_delay(std::chrono::nanoseconds delay, std::chrono::seconds expected) {
  EXPECT_GE(delay, expected);
  EXPECT_LT(delay, expected + 500ms);
}

inline Schema labeled(std::string label) {
  Schema schema;
  schema.device_label = std::move(label);
  return schema;
}

} // namespace rfbench::device::fake

#endif
