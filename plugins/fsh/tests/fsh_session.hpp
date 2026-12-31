#ifndef RFBENCH_FSH_TESTS_FSH_SESSION_HPP
#define RFBENCH_FSH_TESTS_FSH_SESSION_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "fake_fsh.hpp"
#include "spy.hpp"

#include "rfbench/device/device.hpp"
#include "rfbench/plugins/fsh/fsh_device.hpp"

namespace rfbench::fsh_test {

using namespace rfbench::device;
using namespace rfbench::plugins::fsh;
using namespace std::chrono_literals;
using SteadyTime = std::chrono::steady_clock::time_point;
using rfbench::fsh_spy::Entry;
using rfbench::fsh_spy::SpyLog;
using rfbench::fsh_spy::SpyStream;

inline Value const *find(Values const &values, std::string_view id) {
  for(auto const &[name, value] : values) {
    if(name == id) {
      return &value;
    }
  }
  return nullptr;
}

class TestSink final : public Sink {
public:
  explicit TestSink(std::shared_ptr<SpyLog> log) : log{std::move(log)} {}

  void report(double fraction, std::string_view note) override {
    std::scoped_lock const lock{mutex};
    report_fractions.push_back(fraction);
    report_notes.emplace_back(note);
  }
  void busy_until([[maybe_unused]] SteadyTime expected_end, std::string_view note) override {
    std::scoped_lock const lock{mutex};
    ++busy_calls;
    busy_note_log.emplace_back(note);
  }
  void not_busy() override {
    std::scoped_lock const lock{mutex};
    ++not_busy_calls;
  }
  [[nodiscard]] StopReason stop_requested() const override {
    std::scoped_lock const lock{mutex};
    stop_check_times.push_back(std::chrono::steady_clock::now());
    if(close_at.has_value() && std::chrono::steady_clock::now() >= *close_at) {
      return StopReason::close;
    }
    if(rule.has_value() && log->count_writes(rule->command, rule->since, rule->first) >= rule->k) {
      return rule->reason;
    }
    if(idle_after != 0 && received_frames.size() >= idle_after) {
      return StopReason::idle;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    std::scoped_lock const lock{mutex};
    received_frames.push_back(std::move(frame));
  }
  void changed(Values values, std::uint64_t sequence) override {
    std::scoped_lock const lock{mutex};
    received_changes.emplace_back(std::move(values), sequence);
  }
  void schema_changed() override {
    std::scoped_lock const lock{mutex};
    ++schema_change_count;
  }

  // At the first stop check after the k-th write of `command` since the last write of `since`.
  void stop_after(std::string command, int count, StopReason reason, std::string since = {}) {
    std::scoped_lock const lock{mutex};
    rule = Rule{.command = std::move(command), .k = count, .reason = reason, .since = std::move(since), .first = log->size()};
  }
  void clear_rule() {
    std::scoped_lock const lock{mutex};
    rule.reset();
  }
  void idle_after_frames(std::size_t count) {
    std::scoped_lock const lock{mutex};
    idle_after = count;
  }
  // The wait for a trigger is bounded only by the user.
  void close_in(std::chrono::milliseconds delay) {
    std::scoped_lock const lock{mutex};
    close_at = std::chrono::steady_clock::now() + delay;
  }

  [[nodiscard]] std::vector<Frame> frames() const {
    std::scoped_lock const lock{mutex};
    return received_frames;
  }
  [[nodiscard]] std::vector<double> reports() const {
    std::scoped_lock const lock{mutex};
    return report_fractions;
  }
  [[nodiscard]] std::vector<std::string> notes() const {
    std::scoped_lock const lock{mutex};
    return report_notes;
  }
  [[nodiscard]] std::vector<std::pair<Values, std::uint64_t>> changed() const {
    std::scoped_lock const lock{mutex};
    return received_changes;
  }
  [[nodiscard]] std::size_t schema_changes() const {
    std::scoped_lock const lock{mutex};
    return schema_change_count;
  }
  [[nodiscard]] std::size_t busy_count() const {
    std::scoped_lock const lock{mutex};
    return busy_calls;
  }
  [[nodiscard]] std::vector<std::string> busy_notes() const {
    std::scoped_lock const lock{mutex};
    return busy_note_log;
  }
  [[nodiscard]] std::size_t not_busy_count() const {
    std::scoped_lock const lock{mutex};
    return not_busy_calls;
  }
  [[nodiscard]] std::vector<SteadyTime> stop_times() const {
    std::scoped_lock const lock{mutex};
    return stop_check_times;
  }
  void forget_stop_times() {
    std::scoped_lock const lock{mutex};
    stop_check_times.clear();
  }

private:
  struct Rule {
    std::string command;
    int k;
    StopReason reason;
    std::string since;
    std::size_t first; // the log index the rule was set at: earlier writes do not count
  };
  std::shared_ptr<SpyLog> log;
  mutable std::mutex mutex;
  mutable std::vector<SteadyTime> stop_check_times;
  std::optional<Rule> rule;
  std::optional<SteadyTime> close_at;
  std::size_t idle_after = 0;
  std::vector<Frame> received_frames;
  std::vector<double> report_fractions;
  std::vector<std::string> report_notes;
  std::vector<std::pair<Values, std::uint64_t>> received_changes;
  std::size_t schema_change_count = 0;
  std::size_t busy_calls = 0;
  std::size_t not_busy_calls = 0;
  std::vector<std::string> busy_note_log;
};

class QuietHost final : public Host {
public:
  void log([[maybe_unused]] Level level, [[maybe_unused]] std::string message) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

// The recording behind a spy, and the device opened on it.
class Session {
public:
  explicit Session(char const *name, FshOptions options = default_options()) : spy_log{std::make_shared<SpyLog>()}, test_sink{spy_log} {
    auto replayed = transport::replay(recording(name));
    if(!replayed.has_value()) {
      open_message = replayed.error().message;
      return;
    }
    open_on(std::move(*replayed), options);
  }
  // A session on a stream the test scripts (FakeFsh) instead of a recording.
  explicit Session(std::unique_ptr<transport::Stream> stream, FshOptions options = default_options())
      : spy_log{std::make_shared<SpyLog>()}, test_sink{spy_log} {
    open_on(std::move(stream), options);
  }

  static FshOptions default_options() {
    FshOptions options;
    options.status_interval = 1h; // the hardware tests' value
    // A replayed reply comes at once: the waits only pace what the recording does not hold.
    options.reply_limit = 500ms;
    options.poll_interval = 0ms;
    options.mode_reply_wait = 1ms;
    return options;
  }

  [[nodiscard]] bool ok() const { return opened_device != nullptr; }
  [[nodiscard]] std::string const &message() const { return open_message; }
  [[nodiscard]] std::optional<Code> const &code() const { return open_code; }
  Device &device() { return *opened_device; }
  std::unique_ptr<Device> take() { return std::move(opened_device); }
  SpyLog &log() { return *spy_log; }
  std::shared_ptr<SpyLog> log_ptr() { return spy_log; }
  TestSink &sink() { return test_sink; }
  // On the same log, for one acquire call.
  [[nodiscard]] TestSink fresh_sink() const { return TestSink{spy_log}; }

  WriteReport write(Values const &changes) {
    auto report = opened_device->write(changes, test_sink);
    EXPECT_TRUE(report.has_value()) << (report.has_value() ? "" : report.error().message);
    return report.has_value() ? *report : WriteReport{};
  }
  Values read(std::vector<Id> const &ids = {}) {
    auto values = opened_device->read(ids, test_sink);
    EXPECT_TRUE(values.has_value()) << (values.has_value() ? "" : values.error().message);
    return values.has_value() ? *values : Values{};
  }

private:
  void open_on(std::unique_ptr<transport::Stream> stream, FshOptions const &options) {
    auto opened = open_fsh(std::make_unique<SpyStream>(std::move(stream), spy_log), host, test_sink, options);
    if(!opened.has_value()) {
      open_code = opened.error().code;
      open_message = opened.error().message;
      return;
    }
    opened_device = std::move(*opened);
  }

  QuietHost host;
  std::shared_ptr<SpyLog> spy_log;
  TestSink test_sink;
  std::unique_ptr<Device> opened_device;
  std::string open_message;
  std::optional<Code> open_code;
};

inline double seconds_since(SteadyTime start) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); }

// As the FSH answers, in decimal degrees.
constexpr double dms(double degrees, double minutes, double seconds) { return degrees + (minutes / 60.0) + (seconds / 3600.0); }

// As hw_fsh_fixture.hpp makes it.
inline Values standard_write() {
  return {{Id{"sweep.center"}, Value{433.92e6}},
          {Id{"sweep.span"}, Value{2e6}},
          {Id{"rbw.auto"}, Value{false}},
          {Id{"rbw"}, Value{30e3}},
          {Id{"vbw.auto"}, Value{true}},
          {Id{"trace[1].mode"}, Value{std::string{"clear_write"}}},
          {Id{"trace[1].average_count"}, Value{std::int64_t{1}}},
          {Id{"ref_level"}, Value{-30.0}},
          {Id{"attenuation.auto"}, Value{false}},
          {Id{"attenuation"}, Value{10.0}},
          {Id{"preamp"}, Value{false}},
          {Id{"sweep_time.auto"}, Value{true}}};
}

} // namespace rfbench::fsh_test

#endif
