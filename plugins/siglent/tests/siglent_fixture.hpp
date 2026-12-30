#pragma once

// The fixture of the Siglent unit tests.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "fake_siglent.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/plugins/siglent/siglent_device.hpp"

namespace siglent_test {

using namespace rfbench::device;
using namespace rfbench::plugins::siglent;
using namespace std::chrono_literals;
using namespace std::string_literals;
using rfbench::siglent_fake::Instrument;
using SteadyTime = std::chrono::steady_clock::time_point;

class QuietHost final : public Host {
public:
  void log([[maybe_unused]] Level level, [[maybe_unused]] std::string message) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return {}; }
};

/** Stops an acquire when the test has seen what it waits for, at the latest after 30 s. */
class TestSink final : public Sink {
public:
  std::vector<Frame> frames;
  Values told;
  std::string note;
  double part = 0;
  StopReason reason = StopReason::pause;
  std::function<bool(TestSink const &)> done = [](TestSink const &) { return false; };

  void report(double fraction, std::string_view text) override {
    part = fraction;
    note = text;
  }
  void busy_until([[maybe_unused]] SteadyTime expected_end, [[maybe_unused]] std::string_view text) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override {
    return done(*this) || std::chrono::steady_clock::now() > deadline ? reason : StopReason::none;
  }
  void frame(Frame frame) override { frames.push_back(std::move(frame)); }
  void changed(Values values, [[maybe_unused]] std::uint64_t settings_sequence) override { told.append_range(std::move(values)); }
  void schema_changed() override {}

private:
  SteadyTime deadline = std::chrono::steady_clock::now() + 30s;
};

inline std::vector<float> levels_of(Frame const &frame, std::size_t channel) { return std::get<std::vector<float>>(frame.channels.at(channel).data); }

class Siglent : public ::testing::Test {
protected:
  std::shared_ptr<Instrument> instrument = std::make_shared<Instrument>();
  QuietHost host;
  TestSink sink;
  std::unique_ptr<Device> device;
  SiglentOptions options{.status_interval = 50ms, .poll_interval = 1ms, .reply_limit = 10s, .refusal_wait = 20ms};

  Result<std::unique_ptr<Device>> try_open() {
    return open_siglent(std::make_unique<rfbench::siglent_fake::Stream>(instrument), host, sink, options);
  }

  void open() {
    auto opened = try_open();
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device = std::move(opened.value());
  }

  WriteResult write(Id const &id, Value value) {
    auto const report = device->write({{id, std::move(value)}}, sink);
    EXPECT_TRUE(report.has_value()) << (report.has_value() ? "" : report.error().message);
    return report.has_value() ? report->results.front() : WriteResult{};
  }

  Value read(Id const &id) {
    auto const values = device->read({id}, sink);
    EXPECT_TRUE(values.has_value()) << id;
    return values.has_value() ? values->front().second : Value{};
  }

  [[nodiscard]] bool offers(Id const &id) const { return find_parameter(device->schema().parameters, id) != nullptr; }

  Frame measure() {
    sink.frames.clear();
    sink.done = [](TestSink const &seen) { return !seen.frames.empty(); };
    EXPECT_TRUE(device->run("single_sweep", {}, sink).has_value());
    auto const ended = device->acquire(sink);
    EXPECT_TRUE(ended.has_value()) << (ended.has_value() ? "" : ended.error().message);
    return sink.frames.empty() ? Frame{} : sink.frames.front();
  }

  /** Starts a sweep and leaves it running. */
  void leave_in_a_sweep() {
    instrument->sweep = 1h;
    ASSERT_TRUE(device->run("single_sweep", {}, sink).has_value());
    sink.done = [](TestSink const &seen) { return !seen.note.empty(); };
    ASSERT_TRUE(device->acquire(sink).has_value());
    sink.done = [](TestSink const &) { return false; };
  }
};

} // namespace siglent_test
