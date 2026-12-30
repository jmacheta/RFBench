#ifndef RFBENCH_DEVICE_TESTS_FAKE_DEVICE_HPP
#define RFBENCH_DEVICE_TESTS_FAKE_DEVICE_HPP

// All shared test state is an Entry in the Recorder: waits hold one mutex, so no lock order can form.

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
#include "rfbench/test_support/latency.hpp"
#include "rfbench/test_support/runner_recorder.hpp"

namespace rfbench::device::fake {

using SteadyTime = std::chrono::steady_clock::time_point;
using namespace std::chrono_literals;

inline Schema with_streams(std::vector<Id> const &ids) {
  Schema schema;
  for(auto const &id : ids) {
    schema.streams.push_back(Stream{.id = id});
  }
  return schema;
}

inline char const *stop_name(StopReason reason) {
  switch(reason) {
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

using test_support::Entry;
using test_support::HostProxy;
using test_support::Recorder;

// Every method is a script the test installs.
class FakeDevice final : public Device {
public:
  std::function<Schema()> schema_fn;
  std::function<Result<Values>(std::span<Id const>, Progress &)> read_fn;
  std::function<Result<WriteReport>(Values const &, Progress &)> write_fn;
  std::function<Result<Values>(Id const &, Values const &, Progress &)> run_fn;
  std::function<Result<void>(Sink &)> acquire_fn;
  std::function<void()> destructor_fn;
  Recorder *rec = nullptr;

  Schema schema() override { return schema_fn ? schema_fn() : with_streams({"a", "b"}); }

  using Device::read;
  Result<Values> read(std::span<Id const> ids, Progress &progress) override { return read_fn ? read_fn(ids, progress) : Values{}; }

  Result<WriteReport> write(Values const &changes, Progress &progress) override {
    if(write_fn) {
      return write_fn(changes, progress);
    }
    WriteReport report;
    for(auto const &[id, value] : changes) {
      report.results.push_back(WriteResult{.id = id, .outcome = Outcome::applied, .value = value, .message = ""});
    }
    report.settings_sequence = 1;
    return report;
  }

  Result<Values> run(Id const &action, Values const &arguments, Progress &progress) override {
    if(rec != nullptr) {
      rec->add(Entry{.kind = "run", .text = action});
    }
    return run_fn ? run_fn(action, arguments, progress) : Values{};
  }

  Result<void> acquire(Sink &sink) override {
    if(rec != nullptr) {
      rec->add(Entry{.kind = "acquire"});
    }
    return acquire_fn ? acquire_fn(sink) : Result<void>{};
  }

  ~FakeDevice() override {
    if(destructor_fn) {
      destructor_fn();
    }
  }
};

inline std::function<Result<void>(Sink &, Recorder &)> loop_until_stop() {
  return [](Sink &sink, Recorder &rec) -> Result<void> {
    StopReason reason = StopReason::none;
    while((reason = sink.stop_requested()) == StopReason::none) {
      std::this_thread::sleep_for(1ms);
    }
    rec.add(Entry{.kind = "stop", .text = stop_name(reason)});
    return {};
  };
}

// Install scripts before start(): the runner reads schema() and values() the moment its thread runs.
struct Harness {
  ManualClock clock;
  std::shared_ptr<Recorder> rec = std::make_shared<Recorder>();
  std::unique_ptr<FakeDevice> device = std::make_unique<FakeDevice>();
  FakeDevice *dev = device.get();
  std::unique_ptr<DeviceRunner> runner;

  Harness() { dev->rec = rec.get(); }

  void start() { runner = std::make_unique<DeviceRunner>(nullptr, std::move(device), std::make_unique<HostProxy>(*rec), *rec, clock); }

  ~Harness() {
    if(runner != nullptr) {
      runner->close();
    }
  }

  void acquire_loop() {
    auto const loop = loop_until_stop();
    dev->acquire_fn = [loop, rec = rec](Sink &sink) { return loop(sink, *rec); };
  }

  [[nodiscard]] int acquire_calls() { return static_cast<int>(rec->count("acquire")); }
};

// At the deadline, plus one clock turn (200 ms) and slack for the runner's 10 ms wake pass and the test's 20 ms turn period.
inline void expect_delay(std::chrono::nanoseconds delay, std::chrono::seconds expected) {
  EXPECT_GE(delay, expected);
  EXPECT_LT(delay, expected + rfbench::test_support::latency(500ms));
}

inline Schema labeled(std::string label) {
  Schema schema;
  schema.device_label = std::move(label);
  return schema;
}

} // namespace rfbench::device::fake

#endif
