#ifndef RFBENCH_LIBREVNA_TEST_SUPPORT_HPP
#define RFBENCH_LIBREVNA_TEST_SUPPORT_HPP

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "fake_device.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/plugins/librevna/librevna_device.hpp"

namespace rfbench::librevna_test {

using namespace rfbench::device;
using namespace rfbench::plugins::librevna;
using namespace std::chrono_literals;

class QuietHost final : public Host {
public:
  void log([[maybe_unused]] Level level, [[maybe_unused]] std::string message) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

class TestSink final : public Sink {
public:
  void report(double fraction, [[maybe_unused]] std::string_view note) override {
    std::scoped_lock const lock{mutex};
    reports.push_back(fraction);
  }
  void busy_until([[maybe_unused]] std::chrono::steady_clock::time_point expected_end, [[maybe_unused]] std::string_view note) override {
    ++busy_calls;
  }
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override {
    std::scoped_lock const lock{mutex};
    auto const counted = count_complete_only ? static_cast<std::size_t>(std::ranges::count_if(frames, &Frame::complete)) : frames.size();
    if(stop_after_frames != 0 && counted >= stop_after_frames) {
      return frame_stop;
    }
    return stop;
  }
  void frame(Frame frame) override {
    std::scoped_lock const lock{mutex};
    if(keep_partial || !frame.swept.has_value()) {
      frames.push_back(std::move(frame));
    }
  }
  void changed(Values values, std::uint64_t settings_sequence) override {
    std::scoped_lock const lock{mutex};
    changes.emplace_back(std::move(values), settings_sequence);
  }
  void schema_changed() override { ++schema_changes; }

  void request(StopReason reason) {
    std::scoped_lock const lock{mutex};
    stop = reason;
  }
  void request_after_frames(std::size_t count, StopReason reason) {
    std::scoped_lock const lock{mutex};
    stop_after_frames = count;
    frame_stop = reason;
  }
  [[nodiscard]] std::vector<Frame> received_frames() const {
    std::scoped_lock const lock{mutex};
    return frames;
  }
  [[nodiscard]] std::vector<double> received_reports() const {
    std::scoped_lock const lock{mutex};
    return reports;
  }
  [[nodiscard]] std::vector<std::pair<Values, std::uint64_t>> received_changes() const {
    std::scoped_lock const lock{mutex};
    return changes;
  }

  std::atomic<int> schema_changes{0};
  std::atomic<bool> keep_partial{false};        // a slow machine gets partial frames of any sweep
  std::atomic<bool> count_complete_only{false}; // the partial frames of a growing sweep do not count
  std::atomic<int> busy_calls{0};

private:
  mutable std::mutex mutex;
  StopReason stop = StopReason::none;
  StopReason frame_stop = StopReason::none;
  std::size_t stop_after_frames = 0;
  std::vector<Frame> frames;
  std::vector<double> reports;
  std::vector<std::pair<Values, std::uint64_t>> changes;
};

inline LibreVnaOptions test_options(std::chrono::milliseconds stall_limit = 60s) {
  LibreVnaOptions options;
  options.stall_limit = stall_limit;
  options.command_limit = 500ms; // the fake answers at once; a lost Ack need not cost the product's 5 s
  return options;
}

struct Session {
  std::shared_ptr<FakeDevice> fake = std::make_shared<FakeDevice>();
  QuietHost host;
  TestSink sink;
  std::unique_ptr<Device> device;
  Error error{Code::device_error, "", ""};

  bool open(LibreVnaOptions options = test_options()) {
    auto opened = open_librevna(std::make_unique<FakeLink>(fake), host, sink, std::move(options));
    return finish(std::move(opened));
  }
  Result<Values> read_all() { return device->read({}, sink); }
  Result<Values> read(std::initializer_list<Id> ids) { return device->read({ids.begin(), ids.end()}, sink); }
  Result<WriteReport> write(Values const &changes) { return device->write(changes, sink); }
  Result<Values> run(std::string_view action) { return device->run(std::string{action}, {}, sink); }

private:
  bool finish(Result<std::unique_ptr<Device>> opened) {
    if(!opened.has_value()) {
      error = opened.error();
      return false;
    }
    device = std::move(opened.value());
    return true;
  }
};

inline Value const *find_value(Values const &values, std::string_view id) {
  auto const found = std::ranges::find(values, id, &Values::value_type::first);
  return found == values.end() ? nullptr : &found->second;
}

inline std::vector<Packet> sent_of_type(Session const &session, PacketType type) {
  std::vector<Packet> found;
  for(Packet const &packet : session.fake->sent_packets()) {
    if(packet.type == type) {
      found.push_back(packet);
    }
  }
  return found;
}

inline Parameter const *find_parameter(Schema const &schema, std::string_view id) {
  auto const found = std::ranges::find(schema.parameters, id, &Parameter::id);
  return found == schema.parameters.end() ? nullptr : &*found;
}

inline Value read_one(Session &session, std::string const &id) {
  auto const values = session.read({id});
  EXPECT_TRUE(values.has_value()) << (values.has_value() ? "" : values.error().message);
  if(!values.has_value()) {
    return {};
  }
  auto const found = find_value(values.value(), id);
  return found != nullptr ? *found : Value{};
}

inline Value text(std::string value) { return Value{std::move(value)}; }

inline void write_ok(Session &session, Values const &changes, char const *what) {
  auto const report = session.write(changes);
  ASSERT_TRUE(report.has_value()) << what << ": " << (report.has_value() ? "" : report.error().message);
  for(auto const &result : report.value().results) {
    EXPECT_NE(result.outcome, Outcome::rejected) << what << ": " << result.id << ": " << result.message;
  }
}

// The cycle stays pending, the device keeps sweeping.
inline void pause_mid_cycle(Session &session, std::int64_t count, TestSink &sink) {
  std::optional<Result<void>> outcome;
  std::thread acquiring{[&] { outcome = session.device->acquire(sink); }};
  for(int attempt = 0; attempt < 400 && session.fake->generated_points() < count; ++attempt) {
    std::this_thread::sleep_for(5ms);
  }
  sink.request(StopReason::pause);
  acquiring.join();
  ASSERT_TRUE(outcome.has_value()) << (outcome->has_value() ? "" : outcome->error().message);
}

} // namespace rfbench::librevna_test

#endif
