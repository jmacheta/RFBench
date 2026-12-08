// The DeviceRunner: the schema at start, the command queue, the acquire loop and its pauses and back-off, frame
// numbering, the busy and unresponsive reporting, cancel and close. All with a scripted fake Device and a ManualClock.
// One rule inside: every shared piece of test state (device call counts, stop reasons) is recorded as an Entry in the
// Recorder, so waits hold one mutex and no lock order between objects can form.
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

namespace {

using rfbench::device::Code;
using rfbench::device::Device;
using rfbench::device::DeviceRunner;
using rfbench::device::Error;
using rfbench::device::Frame;
using rfbench::device::Host;
using rfbench::device::Id;
using rfbench::device::Level;
using rfbench::device::ManualClock;
using rfbench::device::OperationId;
using rfbench::device::Progress;
using rfbench::device::Result;
using rfbench::device::RunnerEvents;
using rfbench::device::Schema;
using rfbench::device::Sink;
using rfbench::device::StopReason;
using rfbench::device::Value;
using rfbench::device::Values;
using rfbench::device::WriteReport;
using steady_time = std::chrono::steady_clock::time_point;
using namespace std::chrono_literals;

char const *code_name(Code code) {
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

char const *stop_name(StopReason reason) {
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
                                                // done_values, done_write, acquire, stop, run, at, begin
  std::uint64_t number = 0;                     // settings sequence, frame sequence, operation id, call count
  std::optional<steady_time> time;              // busy until, unresponsive since, clock at a device call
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

  void frame(std::shared_ptr<Frame const> frame) override {
    add(Entry{.kind = "frame", .number = frame->sequence, .text = frame->stream});
  }

  void busy(std::optional<steady_time> until, std::string note) override {
    add(Entry{.kind = "busy", .time = until, .text = std::move(note)});
  }

  void unresponsive(std::optional<steady_time> since) override { add(Entry{.kind = "unresponsive", .time = since}); }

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
    std::lock_guard lock{mutex_};
    entries_.push_back(entry);
    if (on_add) {
      on_add(entries_.back()); // the event handler runs under the recorder's recursive mutex, on the caller's thread
    }
    cv_.notify_all();
  }

  std::function<void(Entry const &)> on_add; // a test hook: what an event handler does to the runner

  [[nodiscard]] std::size_t count(std::string_view kind) {
    std::lock_guard lock{mutex_};
    std::size_t n = 0;
    for (auto const &entry : entries_) {
      n += entry.kind == kind;
    }
    return n;
  }

  // The last entry of the kind, or nullopt.
  [[nodiscard]] std::optional<Entry> last(std::string_view kind) {
    std::lock_guard lock{mutex_};
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
      if (it->kind == kind) {
        return *it;
      }
    }
    return std::nullopt;
  }

  // The index of the n-th entry of the kind in arrival order, or entries_.size() when there are fewer.
  [[nodiscard]] std::size_t index_of(std::string_view kind, std::size_t occurrence) {
    std::lock_guard lock{mutex_};
    for (std::size_t i = 0; i < entries_.size(); ++i) {
      if (entries_[i].kind == kind && occurrence-- == 0) {
        return i;
      }
    }
    return entries_.size();
  }

  [[nodiscard]] std::vector<Entry> of(std::string_view kind) {
    std::lock_guard lock{mutex_};
    std::vector<Entry> found;
    for (auto const &entry : entries_) {
      if (entry.kind == kind) {
        found.push_back(entry);
      }
    }
    return found;
  }

  // Waits until the predicate holds; predicates touch only this recorder and atomics (§8: tests wait with a real-time limit).
  template <class Predicate> bool wait_for(Predicate &&predicate, std::chrono::milliseconds timeout = 5000ms) {
    std::unique_lock lock{mutex_};
    return cv_.wait_for(lock, timeout, [&] { return predicate(); });
  }

private:
  mutable std::recursive_mutex mutex_;
  std::condition_variable_any cv_;
  std::vector<Entry> entries_;
};

// Gives the runner a Host that logs into the Recorder; the Recorder itself is owned by the test.
class HostProxy final : public Host {
public:
  explicit HostProxy(Recorder &recorder) : recorder_(recorder) {}
  void log(Level level, std::string message) override { recorder_.log(level, std::move(message)); }
  [[nodiscard]] std::filesystem::path data_directory() const override { return {}; }

private:
  Recorder &recorder_;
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
    if (rec) {
      rec->add(Entry{.kind = "run", .text = action});
    }
    return run_fn ? run_fn(action, arguments, progress) : Values{};
  }

  Result<void> acquire(Sink &sink) override {
    if (rec) {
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
std::function<Result<void>(Sink &, Recorder &)> loop_until_stop() {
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
    if (runner) {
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
void expect_delay(std::chrono::nanoseconds delay, std::chrono::seconds expected) {
  EXPECT_GE(delay, expected);
  EXPECT_LT(delay, expected + 500ms);
}

Schema labeled(std::string label) {
  Schema schema;
  schema.device_label = std::move(label);
  return schema;
}

TEST(DeviceRunner, ARunnerEmitsTheSchemaOnStart) {
  Harness h;
  h.dev->schema_fn = [] { return labeled("fake one"); };
  h.dev->read_fn = [](std::span<const Id>, Progress &) -> Result<Values> {
    return Values{{Id{"level"}, Value{-30.0}}};
  };

  h.start();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("schema") >= 1; }));
  auto const event = h.rec->last("schema");
  ASSERT_TRUE(event.has_value());
  EXPECT_EQ(event->text, "fake one");
  EXPECT_EQ(event->number, 1u); // the sequence starts at 1 (§8)
  ASSERT_EQ(event->values.size(), 1);
  EXPECT_EQ(event->values[0].first, "level");
  EXPECT_NE(event->thread, std::this_thread::get_id()); // events come from the runner thread (§8)
  EXPECT_EQ(h.rec->count("closed"), 0u);                // and the runner stays open
}

TEST(DeviceRunner, AWriteDuringAcquirePausesItAndEmitsValuesBeforeDone) {
  Harness h;
  h.acquire_loop();
  h.dev->write_fn = [](Values const &, Progress &) -> Result<WriteReport> {
    WriteReport report;
    report.changed = {{Id{"written"}, Value{2.0}}};
    report.settings_sequence = 5;
    return report;
  };

  h.start();
  h.runner->watch();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.acquire_calls() >= 1; }));
  h.runner->write(Values{{Id{"written"}, Value{2.0}}}, [rec = h.rec](Result<WriteReport> result) {
    rec->add(Entry{.kind = "done_write", .text = result ? "ok" : code_name(result.error().code)});
  });

  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("done_write") >= 1; }));
  auto const stop = h.rec->last("stop");
  ASSERT_TRUE(stop.has_value());
  EXPECT_EQ(stop->text, "pause"); // the acquire stopped for the command (§8)
  // values(report.changed, seq) comes before done (§8); the watch's own read produced the first values event.
  auto const values_at = h.rec->index_of("values", 1);
  auto const done_at = h.rec->index_of("done_write", 0);
  ASSERT_LT(values_at, done_at);
  auto const values_events = h.rec->of("values");
  ASSERT_EQ(values_events.size(), 2u);
  ASSERT_EQ(values_events[1].values.size(), 1);
  EXPECT_EQ(values_events[1].values[0].first, "written");
  EXPECT_EQ(values_events[1].number, 5u);
  EXPECT_EQ(h.rec->last("done_write")->text, "ok");
}

TEST(DeviceRunner, CommandsQueueWhileBusyAndBusyCarriesTheExpectedEnd) {
  Harness h;
  auto const expected_end = steady_time{} + 600s;
  std::atomic<int> acquires{0};
  Recorder *rec = h.rec.get();
  h.dev->acquire_fn = [expected_end, &acquires, rec](Sink &sink) -> Result<void> {
    if (++acquires == 1) {
      sink.busy_until(expected_end, "scanning");
      StopReason reason = StopReason::none;
      while ((reason = sink.stop_requested()) == StopReason::none) {
        std::this_thread::sleep_for(1ms);
      }
      rec->add(Entry{.kind = "stop", .text = stop_name(reason)});
    } else {
      sink.not_busy();
    }
    return {};
  };
  h.dev->write_fn = [](Values const &, Progress &) -> Result<WriteReport> {
    WriteReport report;
    report.settings_sequence = 2;
    return report;
  };

  h.start();
  h.runner->watch();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("busy") >= 1; }));
  h.runner->write(Values{{Id{"x"}, Value{1.0}}}, [rec = h.rec](Result<WriteReport>) {
    rec->add(Entry{.kind = "done_write"});
  });

  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("busy") >= 2; }));
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("done_write") >= 1; }));
  auto const stop = h.rec->last("stop");
  ASSERT_TRUE(stop.has_value());
  EXPECT_EQ(stop->text, "pause"); // the queued command paused the deaf acquire (§8)
  // The busy event carries exactly the expected end the plugin reported (§8) and was seen while the command waited;
  // not_busy cleared it (§4.5).
  auto const busy_end = h.rec->last("busy");
  ASSERT_TRUE(busy_end.has_value());
  EXPECT_FALSE(busy_end->time.has_value());
  auto const entries = h.rec->of("busy");
  ASSERT_GE(entries.size(), 2u);
  EXPECT_TRUE(entries[0].time.has_value());
  EXPECT_EQ(*entries[0].time, expected_end);
  EXPECT_EQ(entries[0].text, "scanning");
  // The command reached the device only after the acquire had stopped for it (§8).
  auto const stop_at = h.rec->index_of("stop", 0);
  auto const done_at = h.rec->index_of("done_write", 0);
  ASSERT_LT(stop_at, done_at);
  EXPECT_LT(h.rec->index_of("busy", 0), stop_at); // and while the device was still busy
}

TEST(DeviceRunner, ACallPastItsExpectedEndIsReportedUnresponsiveOnce) {
  Harness h;
  std::atomic<bool> release{false};
  h.dev->acquire_fn = [&release](Sink &sink) -> Result<void> {
    while (!release && sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(2ms);
    }
    return {};
  };

  h.start();
  h.runner->watch();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.acquire_calls() >= 1; }));
  // The call start was a heartbeat: expected end = 30 s. At 35 s the call is past it but inside the 10 s grace: silent.
  h.clock.advance(35s);
  std::this_thread::sleep_for(150ms); // several watchdog passes
  EXPECT_EQ(h.rec->count("unresponsive"), 0u);
  h.clock.advance(6s); // 41 s: past expected end + 10 s (§8)
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("unresponsive") >= 1; }));
  auto const first = h.rec->last("unresponsive");
  ASSERT_TRUE(first->time.has_value());
  EXPECT_EQ(*first->time, steady_time{} + 30s); // since: the expected end itself (§8)
  h.clock.advance(100s);
  std::this_thread::sleep_for(150ms); // several watchdog passes
  EXPECT_EQ(h.rec->count("unresponsive"), 1u); // once only, until a heartbeat or the return (§8)
  release = true;
}

TEST(DeviceRunner, AnUnresponsiveCallThatReturnsIsReportedResponsive) {
  Harness h;
  std::atomic<bool> release{false};
  h.dev->acquire_fn = [&release](Sink &sink) -> Result<void> {
    while (!release && sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(2ms);
    }
    return {};
  };

  h.start();
  h.runner->watch();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.acquire_calls() >= 1; }));
  h.clock.advance(45s);
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("unresponsive") >= 1; }));
  release = true;
  ASSERT_TRUE(h.rec->wait_for([&] {
    auto const last = h.rec->last("unresponsive");
    return last.has_value() && !last->time.has_value(); // nullopt: the call returned (§8)
  }));
}

TEST(DeviceRunner, AnExceptionBecomesADeviceError) {
  Harness h;
  // The start read (empty ids) must work, or the runner would close before the queued read (§8).
  h.dev->read_fn = [](std::span<const Id> ids, Progress &) -> Result<Values> {
    if (!ids.empty()) {
      throw std::runtime_error("boom");
    }
    return Values{};
  };

  h.start();
  h.runner->read(std::vector<Id>{Id{"x"}}, [rec = h.rec](Result<Values> result) {
    rec->add(Entry{.kind = "done_values", .text = result ? "ok" : code_name(result.error().code)});
  });
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("done_values") >= 1; }));
  EXPECT_EQ(h.rec->last("done_values")->text, "device_error"); // the runner wraps exceptions (§4.1)
  auto const entry = h.rec->last("done_values");
  EXPECT_TRUE(entry->thread != std::this_thread::get_id());    // done runs on the runner thread (§8)
}

TEST(DeviceRunner, CloseDuringADeafAcquireReturnsWithin200Ms) {
  Harness h;
  // A deaf acquire: it ignores pause and returns only on close (§4.5).
  h.dev->acquire_fn = [](Sink &sink) -> Result<void> {
    while (sink.stop_requested() != StopReason::close) {
      std::this_thread::sleep_for(5ms);
    }
    return std::unexpected(Error{Code::cancelled, "closed during the scan", ""});
  };
  std::atomic<bool> destroyed{false};
  h.dev->destructor_fn = [&destroyed] { destroyed = true; };

  h.start();
  h.runner->watch();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.acquire_calls() >= 1; }));
  auto const begin = std::chrono::steady_clock::now();
  h.runner->close();
  auto const elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
  EXPECT_LT(elapsed_ms, 200); // close returns within 200 ms even during a deaf acquire (§8)
  auto const closed = h.rec->last("closed");
  ASSERT_TRUE(closed.has_value());
  EXPECT_EQ(closed->text, "requested"); // closed on request (§8)
  EXPECT_TRUE(destroyed);               // the Device is destroyed by the close (§8)
}

TEST(DeviceRunner, AcquireErrorsBackOffFromOneToTenSeconds) {
  Harness h;
  h.dev->acquire_fn = [&clock = h.clock, rec = h.rec](Sink &) -> Result<void> {
    rec->add(Entry{.kind = "at", .time = clock.now()});
    return std::unexpected(Error{Code::io_error, "the cable wiggled", ""});
  };

  h.start();
  h.runner->watch();
  // Turn the virtual clock until the sixth call has happened; the runner wakes within one 10 ms pass of a deadline,
  // so a call lands within one 200 ms step after it.
  auto const until = std::chrono::steady_clock::now() + 5s;
  while (h.rec->count("at") < 6 && std::chrono::steady_clock::now() < until) {
    std::this_thread::sleep_for(20ms);
    h.clock.advance(200ms);
  }
  ASSERT_GE(h.rec->count("at"), 6u);
  auto const starts = h.rec->of("at");
  // 1 s, doubling while the errors repeat, capped at 10 s (§8).
  expect_delay(*starts[1].time - *starts[0].time, 1s);
  expect_delay(*starts[2].time - *starts[1].time, 2s);
  expect_delay(*starts[3].time - *starts[2].time, 4s);
  expect_delay(*starts[4].time - *starts[3].time, 8s);
  expect_delay(*starts[5].time - *starts[4].time, 10s);
  EXPECT_GE(h.rec->count("log"), 5u); // each error is logged with Host::log (§8)
}

TEST(DeviceRunner, ASchemaChangeRereadsSchemaAndValues) {
  Harness h;
  std::atomic<int> version{0};
  h.dev->schema_fn = [&version] { return labeled("v" + std::to_string(version.load())); };
  h.dev->read_fn = [&version](std::span<const Id>, Progress &) -> Result<Values> {
    return Values{{Id{"version"}, Value{static_cast<std::int64_t>(version.load())}}};
  };
  std::atomic<bool> changed_once{false};
  Recorder *rec = h.rec.get();
  h.dev->acquire_fn = [&changed_once, &version, rec](Sink &sink) -> Result<void> {
    if (!changed_once.exchange(true)) {
      ++version;             // the device's schema moved on
      sink.schema_changed(); // the runner re-reads schema and values (§4.5, §7)
      rec->add(Entry{.kind = "stop", .text = "asked"});
    }
    while (sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(1ms); // the runner requested the pause; leave after it saw it
    }
    return {};
  };

  h.start();
  h.runner->watch();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("schema") >= 2; }));
  auto const schemas = h.rec->of("schema");
  EXPECT_EQ(schemas[1].text, "v1"); // the re-read happened after the change (§4.5)
  ASSERT_EQ(schemas[1].values.size(), 1);
  EXPECT_TRUE(std::holds_alternative<std::int64_t>(schemas[1].values[0].second));
  EXPECT_EQ(std::get<std::int64_t>(schemas[1].values[0].second), 1);
}

TEST(DeviceRunner, TheLastUnwatchRequestsIdle) {
  Harness h;
  h.acquire_loop();

  h.start();
  h.runner->watch();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.acquire_calls() >= 1; }));
  h.runner->unwatch();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("stop") >= 1; }));
  EXPECT_EQ(h.rec->last("stop")->text, "idle"); // the count reached 0 (§8)
}

TEST(DeviceRunner, AnIdleReturnDoesNotRequestAnotherAcquire) {
  Harness h;
  Recorder *rec = h.rec.get();
  // A device that works through a pause and returns only when it sees idle.
  h.dev->acquire_fn = [rec](Sink &sink) -> Result<void> {
    StopReason reason = StopReason::none;
    while ((reason = sink.stop_requested()) != StopReason::idle) {
      std::this_thread::sleep_for(1ms); // a queued command alone must not end this acquire
    }
    rec->add(Entry{.kind = "stop", .text = stop_name(reason)});
    return {};
  };

  h.start();
  h.runner->watch();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.acquire_calls() >= 1; }));
  h.runner->read({}, [rec](Result<Values>) { rec->add(Entry{.kind = "done_values"}); }); // queued while acquiring
  h.runner->unwatch();                                                                    // idle outranks pause (§8)
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("stop") >= 1 && h.rec->count("done_values") >= 1; }));
  EXPECT_EQ(h.rec->last("stop")->text, "idle"); // it returned on idle, not on pause
  std::this_thread::sleep_for(100ms);           // several runner passes
  EXPECT_EQ(h.acquire_calls(), 1);              // the extra with-idle call happens only after a pause return (§8)
}

TEST(DeviceRunner, FramesAreNumberedPerStream) {
  Harness h;
  std::atomic<bool> sent{false};
  h.dev->acquire_fn = [&sent](Sink &sink) -> Result<void> {
    if (!sent.exchange(true)) {
      for (auto const stream : {"a", "a", "b"}) {
        Frame frame;
        frame.stream = stream;
        sink.frame(std::move(frame));
      }
    }
    return {};
  };

  h.start();
  h.runner->watch();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("frame") >= 3; }));
  std::vector<std::pair<std::string, std::uint64_t>> got;
  for (auto const &entry : h.rec->of("frame")) {
    got.emplace_back(entry.text, entry.number);
  }
  // 1, 2, ... per stream since open (§6, §8).
  EXPECT_EQ(got, (std::vector<std::pair<std::string, std::uint64_t>>{{"a", 1}, {"a", 2}, {"b", 1}}));
}

TEST(DeviceRunner, ProgressEveryTenSecondsIsNeverUnresponsive) {
  Harness h;
  h.dev->run_fn = [&clock = h.clock](Id const &, Values const &, Progress &progress) -> Result<Values> {
    for (int i = 0; i < 30; ++i) {
      std::this_thread::sleep_for(5ms);
      clock.advance(10s);
      progress.report(0.1 * static_cast<double>(i), "step"); // a heartbeat every ten seconds (§8)
    }
    return Values{};
  };

  h.start();
  auto const op = h.runner->run(Id{"long"}, Values{}, [rec = h.rec](Result<Values>) {
    rec->add(Entry{.kind = "done_values"});
  });
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("done_values") >= 1; }));
  EXPECT_EQ(h.rec->count("unresponsive"), 0u); // each report moved the expected end 30 s ahead (§8)
  EXPECT_GE(h.rec->count("progress"), 30u);
  auto const progress = h.rec->last("progress");
  ASSERT_TRUE(progress.has_value());
  EXPECT_EQ(progress->number, op); // progress events carry the run id (§8)
}

TEST(DeviceRunner, BusyUntilMaxIsNeverUnresponsive) {
  Harness h;
  std::atomic<bool> release{false};
  h.dev->acquire_fn = [&release](Sink &sink) -> Result<void> {
    sink.busy_until(steady_time::max(), "waiting for trigger"); // deaf until an external event (§4.5)
    while (!release && sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(2ms);
    }
    return {};
  };

  h.start();
  h.runner->watch();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("busy") >= 1; }));
  h.clock.advance(10000s);
  std::this_thread::sleep_for(150ms); // many watchdog passes over a far-past expected end
  EXPECT_EQ(h.rec->count("unresponsive"), 0u); // a call whose busy_until was max is never reported (§8)
  release = true;
  h.runner->close();
  EXPECT_GE(h.rec->count("closed"), 1u);
}

TEST(DeviceRunner, CancelOfTheRunningActionRequestsCancel) {
  Harness h;
  Recorder *rec = h.rec.get();
  h.dev->run_fn = [rec](Id const &, Values const &, Progress &progress) -> Result<Values> {
    StopReason reason = StopReason::none;
    while ((reason = progress.stop_requested()) == StopReason::none) {
      std::this_thread::sleep_for(1ms);
    }
    rec->add(Entry{.kind = "stop_seen", .text = stop_name(reason)});
    return std::unexpected(Error{Code::cancelled, "cancelled", "long"});
  };
  h.start();
  auto const op = h.runner->run(Id{"long"}, Values{}, [rec = h.rec](Result<Values> result) {
    rec->add(Entry{.kind = "done_values", .text = result ? "ok" : code_name(result.error().code)});
  });
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("run") >= 1; })); // the action is the running call
  h.runner->cancel(op);
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("done_values") >= 1; }));
  EXPECT_EQ(h.rec->last("stop_seen")->text, "cancel"); // stop_requested() of the running action returned cancel (§8)
  EXPECT_EQ(h.rec->last("done_values")->text, "cancelled");
}

TEST(DeviceRunner, CancelOfAQueuedActionCompletesItAsCancelled) {
  Harness h;
  std::atomic<bool> release{false};
  h.dev->run_fn = [&release, rec = h.rec](Id const &, Values const &, Progress &) -> Result<Values> {
    if (rec->count("run") == 1) { // the first action holds the runner until released
      while (!release) {
        std::this_thread::sleep_for(2ms);
      }
    }
    return Values{};
  };

  h.start();
  auto const first = h.runner->run(Id{"a"}, Values{}, [rec = h.rec](Result<Values>) {
    rec->add(Entry{.kind = "done_first"});
  });
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("run") >= 1; }));
  auto const second = h.runner->run(Id{"b"}, Values{}, [rec = h.rec](Result<Values> result) {
    rec->add(Entry{.kind = "done_cancelled", .text = result ? "ok" : code_name(result.error().code)});
  });
  h.runner->cancel(second); // queued: completed as cancelled, it never reaches the device (§8)
  release = true;

  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("done_cancelled") >= 1; }));
  EXPECT_EQ(h.rec->last("done_cancelled")->text, "cancelled");
  EXPECT_EQ(h.rec->count("run"), 1u); // the second action was not run
  // done runs on the runner thread (§8): the same thread that entered the device.
  EXPECT_EQ(h.rec->last("done_cancelled")->thread, h.rec->last("run")->thread);
  h.runner->cancel(first); // already finished: does nothing
}

TEST(DeviceRunner, AnUnwatchDuringAPauseStillRequestsIdle) {
  Harness h;
  std::atomic<int> calls{0};
  std::atomic<bool> armed{false};
  Recorder *rec = h.rec.get();
  Harness *self = &h; // the runner only exists once start() has run; the script reads it when it executes
  h.dev->acquire_fn = [&calls, &armed, self, rec](Sink &sink) -> Result<void> {
    if (++calls == 1) {
      while (sink.stop_requested() != StopReason::pause) {
        std::this_thread::sleep_for(1ms);
      }
      while (!armed) {
        std::this_thread::sleep_for(1ms); // the test unwatches while the pause is in effect
      }
      self->runner->unwatch();
      return {};
    }
    // The extra call: stop_requested() must already be idle before it does anything (§8).
    rec->add(Entry{.kind = "second_stop", .text = stop_name(sink.stop_requested())});
    return {};
  };

  h.start();
  h.runner->watch();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.acquire_calls() >= 1; }));
  h.runner->read({}, [rec](Result<Values>) {}); // the queued command makes the runner request the pause
  armed = true;
  ASSERT_TRUE(h.rec->wait_for([&] { return h.acquire_calls() >= 2; }));
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("second_stop") >= 1; }));
  EXPECT_EQ(h.rec->last("second_stop")->text, "idle"); // the idle request reaches the plugin before it goes idle (§8)
}

TEST(DeviceRunner, AnEventHandlerMayCallTheRunner) {
  Harness h;
  std::atomic<bool> sent{false};
  h.dev->acquire_fn = [&sent](Sink &sink) -> Result<void> {
    if (!sent.exchange(true)) {
      Frame frame;
      frame.stream = "a";
      sink.frame(std::move(frame));
    }
    while (sink.stop_requested() == StopReason::none) {
      std::this_thread::sleep_for(1ms); // the read the handler queued makes the runner request a pause
    }
    return {};
  };

  // The frame handler itself calls the runner, on the runner thread: it may only enqueue; no deadlock (§8).
  // The handler is stored in the recorder, so it holds the recorder only by raw pointer (the test's shared_ptr and the
  // runner outlive it; a strong capture here would leak the recorder).
  auto const called = std::make_shared<std::atomic<bool>>(false);
  Harness *self = &h; // the runner only exists once start() has run; the handler reads it when it executes
  Recorder *raw = h.rec.get();
  h.rec->on_add = [called, self, raw](Entry const &entry) {
    if (entry.kind == "frame" && !called->exchange(true)) {
      self->runner->read({}, [raw](Result<Values>) { raw->add(Entry{.kind = "done_values"}); });
    }
  };

  h.start();
  h.runner->watch();
  EXPECT_TRUE(h.rec->wait_for([&] { return h.rec->count("done_values") >= 1; }));
}

// Beyond the step's named list: the two closed(error) paths of §8.

TEST(DeviceRunner, AFailedStartClosesTheRunnerAndCommandsWaitForClose) {
  Harness h;
  h.dev->schema_fn = []() -> Schema { throw std::runtime_error("no identity"); }; // the very first call fails

  h.start();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("closed") >= 1; }));
  EXPECT_EQ(h.rec->last("closed")->text, "device_error");
  EXPECT_EQ(h.rec->count("schema"), 0u); // no schema event when the start failed (§8)

  h.runner->read(std::vector<Id>{}, [rec = h.rec](Result<Values> result) {
    rec->add(Entry{.kind = "done_values", .text = result ? "ok" : code_name(result.error().code)});
  });
  std::this_thread::sleep_for(100ms); // several runner passes: the command stays queued after closed(error) (§8)
  EXPECT_EQ(h.rec->count("done_values"), 0u);
  h.runner->close();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("done_values") >= 1; })); // cancelled by close (§8)
  EXPECT_EQ(h.rec->last("done_values")->text, "cancelled");
  EXPECT_EQ(h.rec->count("closed"), 1u); // closed is emitted once (§8)
}

TEST(DeviceRunner, ADisconnectedAcquireClosesTheRunner) {
  Harness h;
  h.dev->acquire_fn = [](Sink &) -> Result<void> {
    return std::unexpected(Error{Code::disconnected, "the device is gone", ""});
  };

  h.start();
  h.runner->watch();
  ASSERT_TRUE(h.rec->wait_for([&] { return h.rec->count("closed") >= 1; }));
  EXPECT_EQ(h.rec->last("closed")->text, "disconnected"); // disconnected closes the device (§4.6, §8)
  EXPECT_LE(h.rec->count("acquire"), 2);                   // it is not called again after the close
}

} // namespace
