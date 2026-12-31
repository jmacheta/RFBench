#pragma once

// What the unit tests of the simulated devices share.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/plugins/sim/sim_device.hpp"
#include "rfbench/test_support/runner_recorder.hpp"

namespace sim_test {

using namespace rfbench::device;
using namespace rfbench::plugins::sim;
using rfbench::test_support::SteadyTime;
using namespace std::chrono_literals;

using rfbench::test_support::Entry;
using rfbench::test_support::HostProxy;
using rfbench::test_support::Recorder;

class Sim : public ::testing::Test {
protected:
  using Factory = std::unique_ptr<Device> (*)(Clock const &, SimOptions const &);

  explicit Sim(SimOptions const &options = {}, Factory make = &make_sim_analyzer)
      : runner(std::make_unique<DeviceRunner>(nullptr, make(clock, options), std::make_unique<HostProxy>(recorder), recorder, clock)) {
    // An ASSERT here would return a value from the constructor.
    EXPECT_TRUE(recorder.wait_for([&] { return recorder.count("schema") >= 1; })); // the runner read the schema on start
  }

  // Turns the clock every 50 ms; false after 5 s of real time.
  bool collect_frames(std::size_t want) {
    for(std::size_t pass = 0; pass < 20; ++pass) {
      if(recorder.wait_for([&] { return recorder.count("frame") >= want; }, 300ms)) {
        return true;
      }
      clock.advance(50ms);
    }
    return recorder.count("frame") >= want;
  }

  // Turns the clock in 200 ms steps with 10 ms of real time between them.
  template <class Predicate>
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): simulated time, then real time
  bool advance_until(Predicate const &predicate, std::chrono::milliseconds sim_total, std::chrono::milliseconds then = 30s) {
    for(std::chrono::milliseconds turned{0}; turned < sim_total; turned += 200ms) {
      if(recorder.wait_for(predicate, 10ms)) {
        return true;
      }
      clock.advance(200ms);
    }
    return recorder.wait_for(predicate, then);
  }

  [[nodiscard]] std::vector<Entry> frames() { return recorder.of("frame"); }

  ManualClock clock;
  Recorder recorder;
  std::unique_ptr<DeviceRunner> runner;
};

// The shared state outlives a timed-out test call.
template <class T> class Call {
public:
  explicit Call(std::move_only_function<void(std::function<void(std::expected<T, Error>)>)> post) {
    auto promise = std::make_shared<std::promise<std::expected<T, Error>>>();
    future = promise->get_future();
    post([promise](std::expected<T, Error> result) {
      try {
        promise->set_value(std::move(result));
      } catch(std::future_error const &) {
        (void)0; // already fulfilled
      }
    });
  }

  // nullopt when it is still running.
  [[nodiscard]] std::optional<std::expected<T, Error>> finish(std::chrono::milliseconds timeout = 30s) {
    if(future.wait_for(timeout) == std::future_status::timeout) {
      return std::nullopt;
    }
    return future.get();
  }

private:
  std::future<std::expected<T, Error>> future;
};

inline Call<WriteReport> post_write(DeviceRunner &runner, Values changes) {
  return Call<WriteReport>{[&](auto done) {
    runner.write(std::move(changes), [done = std::move(done)](Result<WriteReport> result) mutable { done(std::move(result)); });
  }};
}

inline Call<Values> post_run(DeviceRunner &runner, Id action, Values arguments) {
  return Call<Values>{[&](auto done) {
    runner.run(std::move(action), std::move(arguments), [done = std::move(done)](Result<Values> result) mutable { done(std::move(result)); });
  }};
}

template <class T> bool post_ok(std::optional<std::expected<T, Error>> const &outcome, char const *what) {
  if(!outcome.has_value()) {
    ADD_FAILURE() << what << ": the call did not finish";
    return false;
  }
  if(!outcome->has_value()) {
    ADD_FAILURE() << what << ": " << outcome->error().message;
    return false;
  }
  return true;
}

inline std::optional<Value> value_of(Values const &values, std::string_view id) {
  for(auto const &[entry_id, value] : values) {
    if(entry_id == id) {
      return value;
    }
  }
  return std::nullopt;
}

inline double real_value(Value const &value) {
  if(auto const *real = std::get_if<double>(&value); real != nullptr) {
    return *real;
  }
  if(auto const *integer = std::get_if<std::int64_t>(&value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  ADD_FAILURE() << "value is not a number";
  return std::nan("");
}

inline std::string const &string_value(Value const &value) {
  if(auto const *text = std::get_if<std::string>(&value); text != nullptr) {
    return *text;
  }
  ADD_FAILURE() << "value is not a string";
  static std::string const empty;
  return empty;
}

inline bool bool_value(Value const &value) {
  if(auto const *boolean = std::get_if<bool>(&value); boolean != nullptr) {
    return *boolean;
  }
  ADD_FAILURE() << "value is not a boolean";
  return false;
}

inline Grid grid_of(Frame const &frame) {
  if(auto const *grid = std::get_if<Grid>(&frame.x.points); grid != nullptr) {
    return *grid;
  }
  ADD_FAILURE() << "x is not a grid";
  return {};
}

inline std::vector<float> const &real_channel(Frame const &frame, std::size_t index) {
  auto const *reals = std::get_if<std::vector<float>>(&frame.channels.at(index).data);
  if(reals == nullptr) {
    ADD_FAILURE() << "channel is not real data";
    static std::vector<float> const empty;
    return empty;
  }
  return *reals;
}

// Asks for idle as its frame is delivered: a stop between one sweep's delivery and the next one's arm.
class StopOnFirstFrameSink final : public Sink {
public:
  void report([[maybe_unused]] double fraction, [[maybe_unused]] std::string_view note) override {}
  void busy_until(std::chrono::steady_clock::time_point until, [[maybe_unused]] std::string_view note) override {
    ++busy_event_count;
    announced_until = until;
  }
  void not_busy() override {
    ++busy_event_count;
    announced_until = std::nullopt;
  }
  [[nodiscard]] StopReason stop_requested() const override { return stop; }
  void frame(Frame measured) override {
    stop = StopReason::idle;
    if(on_frame) {
      on_frame(measured);
    }
  }
  std::function<void(Frame const &)> on_frame;
  void changed([[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {}
  void schema_changed() override {}

  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> last_until() const { return announced_until; }
  [[nodiscard]] int busy_events() const { return busy_event_count; }

private:
  StopReason stop = StopReason::none;
  std::optional<std::chrono::steady_clock::time_point> announced_until;
  int busy_event_count = 0;
};

} // namespace sim_test
