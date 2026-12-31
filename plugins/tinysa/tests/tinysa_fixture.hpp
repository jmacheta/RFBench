#pragma once

// The recordings are hardware sessions with three edits: {"dir":"quiet"} lines, each making one 50 ms read time out; the
// `modulation` exchanges after the generator's `level`; the `rbw`, `attenuate` and `sweeptime` exchanges after a mode command.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "spy.hpp"

#include "rfbench/plugins/tinysa/tinysa_device.hpp"
#include "rfbench/test_support/quiet_host.hpp"

namespace tinysa_test {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::tinysa;
using SteadyTime = std::chrono::steady_clock::time_point;
using namespace std::chrono_literals;

using rfbench::tinysa_spy::SpyStream;

// pause_after_checks makes the n-th stop check return pause; pause_after_frames stops acquire once n frames have arrived.
class TestProgress final : public Sink {
public:
  void report([[maybe_unused]] double fraction, [[maybe_unused]] std::string_view note) override {}
  void busy_until(SteadyTime expected_end, std::string_view note) override {
    std::scoped_lock const lock{mutex};
    busy_end_times.push_back(expected_end);
    busy_note_log.emplace_back(note);
  }
  void not_busy() override {
    std::scoped_lock const lock{mutex};
    ++not_busy_calls;
  }
  [[nodiscard]] StopReason stop_requested() const override {
    if(close_requested.load()) {
      return StopReason::close;
    }
    if(pause_after_frame_count != 0) {
      std::scoped_lock const lock{mutex};
      if(received_frames.size() >= pause_after_frame_count) {
        return StopReason::pause;
      }
    }
    int const checks = ++stop_checks;
    if(close_after_check_count >= 0 && checks >= close_after_check_count) {
      return StopReason::close;
    }
    if(pause_after_check_count >= 0 && checks >= pause_after_check_count) {
      return StopReason::pause;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    std::scoped_lock const lock{mutex};
    received_frames.push_back(std::make_shared<Frame>(std::move(frame)));
  }
  void changed(Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {
    std::scoped_lock const lock{mutex};
    changed_values.push_back(std::move(values));
  }
  void schema_changed() override {}

  void pause_after_checks(int count) {
    stop_checks.store(0);
    pause_after_check_count = count;
  }
  void close_after_checks(int count) {
    stop_checks.store(0);
    close_after_check_count = count;
  }
  void pause_after_frames(std::size_t count) { pause_after_frame_count = count; }
  void stop_pausing() {
    pause_after_check_count = -1;
    close_after_check_count = -1;
    pause_after_frame_count = 0;
  }
  void request_close() { close_requested.store(true); }

  [[nodiscard]] std::vector<std::shared_ptr<Frame const>> frames() const {
    std::scoped_lock const lock{mutex};
    return std::vector<std::shared_ptr<Frame const>>{received_frames.begin(), received_frames.end()};
  }
  [[nodiscard]] std::vector<SteadyTime> busy_ends() const {
    std::scoped_lock const lock{mutex};
    return busy_end_times;
  }
  [[nodiscard]] std::vector<std::string> busy_notes() const {
    std::scoped_lock const lock{mutex};
    return busy_note_log;
  }
  [[nodiscard]] std::vector<Values> changes() const {
    std::scoped_lock const lock{mutex};
    return changed_values;
  }
  [[nodiscard]] std::size_t not_busy_count() const {
    std::scoped_lock const lock{mutex};
    return not_busy_calls;
  }

private:
  mutable std::mutex mutex;
  std::atomic<bool> close_requested{false};
  mutable std::atomic<int> stop_checks{0};
  std::atomic<int> pause_after_check_count{-1};
  std::atomic<int> close_after_check_count{-1};
  std::atomic<std::size_t> pause_after_frame_count{0};
  std::vector<std::shared_ptr<Frame>> received_frames;
  std::vector<SteadyTime> busy_end_times;
  std::vector<std::string> busy_note_log;
  std::size_t not_busy_calls = 0;
  std::vector<Values> changed_values;
};

inline std::filesystem::path recording(char const *name) { return std::filesystem::path{RFBENCH_UT_TINYSA_DATA} / (std::string{name} + ".jsonl"); }

class Session {
public:
  explicit Session(char const *name) {
    auto stream = transport::replay(recording(name));
    if(!stream.has_value()) {
      open_message = stream.error().message;
      return;
    }
    auto device = open_tinysa(std::move(*stream), host, test_progress);
    if(!device.has_value()) {
      open_message = device.error().message;
      return;
    }
    opened_device = std::move(*device);
  }

  [[nodiscard]] bool ok() const { return opened_device != nullptr; }
  [[nodiscard]] std::string const &message() const { return open_message; }
  Device &device() { return *opened_device; }
  TestProgress &progress() { return test_progress; }

private:
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress test_progress;
  std::unique_ptr<Device> opened_device;
  std::string open_message;
};

inline std::unique_ptr<Session> open_session(char const *name) {
  auto session = std::make_unique<Session>(name);
  EXPECT_TRUE(session->ok()) << name << ": open failed: " << session->message();
  return session;
}

// For commands no recording holds.
class ScriptedStream final : public transport::Stream {
public:
  transport::Result<void> write(std::string_view data) override {
    writes.emplace_back(data);
    std::string command{data};
    while(!command.empty() && (command.back() == '\r' || command.back() == '\n')) {
      command.pop_back();
    }
    auto const found = answers.find(command);
    pending = found != answers.end() ? std::optional<std::string>{found->second} : std::nullopt;
    return {};
  }
  transport::Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override {
    if(pending.has_value()) {
      // an answer holding the delimiter is several replies, each read on its own
      auto const end = pending->find(delimiter);
      if(end != std::string::npos) {
        std::string out = pending->substr(0, end + delimiter.size());
        pending->erase(0, end + delimiter.size());
        return out;
      }
      std::string out = *pending + std::string{delimiter};
      pending.reset();
      return out;
    }
    if(late.has_value() && silent_reads > 0) {
      --silent_reads;
      if(silent_reads == 0) {
        pending = std::exchange(late, std::nullopt);
      }
    }
    if(read_failure.has_value()) {
      return std::unexpected(transport::Error{.status = *read_failure, .message = "the scripted stream fails"});
    }
    std::this_thread::sleep_for(timeout);
    return std::unexpected(transport::Error{.status = transport::Status::timeout, .message = "the scripted stream holds no answer"});
  }
  [[nodiscard]] std::string_view waiting() const override { return arrived; }
  void discard_input() override {}

  std::string arrived;                        // the start of an answer that has not ended
  std::map<std::string, std::string> answers; // by command, without its \r
  std::vector<std::string> writes;            // every write, in order
  std::optional<std::string> late;            // comes after `silent_reads` reads without an answer
  int silent_reads = 0;
  std::optional<transport::Status> read_failure; // a read with no answer fails this way instead of timing out

private:
  std::optional<std::string> pending;
};

// Each carries the device's echo of the command; the stream appends the `ch> ` prompt.
inline std::map<std::string, std::string> open_answers() {
  return {{"", "?\r\n"}, // the sync's empty line: the shell answers `?`
          {"version", "version\r\ntinySA4_v1.4-347\r\n"},
          {"info", "info\r\ntinySA ULTRA+ ZS407\r\n"},
          {"sweep", "sweep\r\n88000000 108000000 450\r\n"},
          {"rbw", "rbw\r\n100kHz\r\n"},
          {"attenuate", "attenuate\r\n30\r\n"},
          {"sweeptime", "sweeptime\r\n192ms\r\n"},
          {"trace", "trace\r\n1: dBm -20.000000000 10.000000000 \r\n"},
          {"vbat", "vbat\r\n4275 mV\r\n"},
          {"status", "status\r\nready\r\n"},
          {"mode low input", "mode low input\r\n"}, // sent before the first setting or scan
          // asked in the generator mode
          {"modulation", "modulation\r\nusage: modulation off|am|fm|freq|depth|deviation|burst|period|ontime|count|trigger|ctcss [value]\r\n"},
          {"modulation ctcss", "modulation ctcss\r\noff\r\n"}};
}

// The product waits 2 s.
inline constexpr TinySaOptions quick{.command_timeout = 200ms};

struct ScriptedSession {
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  TestProgress progress;
  ScriptedStream *stream = nullptr;
  std::unique_ptr<Device> device;

  explicit ScriptedSession(TinySaOptions options = quick, std::string const &window = "") {
    auto owned = std::make_unique<ScriptedStream>();
    owned->answers = open_answers();
    if(!window.empty()) {
      owned->answers["sweep"] = "sweep\r\n" + window + "\r\n";
    }
    stream = owned.get();
    auto opened = open_tinysa(std::move(owned), host, progress, options);
    EXPECT_TRUE(opened.has_value()) << (opened.has_value() ? "" : opened.error().message);
    if(opened.has_value()) {
      device = std::move(*opened);
    }
  }
};

// As the FM-band hardware session writes it.
inline Values fm_matrix() {
  return {{Id{"sweep.start"}, Value{88e6}},
          {Id{"sweep.stop"}, Value{108e6}},
          {Id{"sweep.center"}, Value{98e6}},
          {Id{"sweep.span"}, Value{20e6}},
          {Id{"sweep.points"}, Value{std::int64_t{450}}},
          {Id{"rbw"}, Value{10e3}},
          {Id{"rbw.auto"}, Value{false}},
          {Id{"attenuation"}, Value{0.0}},
          {Id{"attenuation.auto"}, Value{false}},
          {Id{"sweep_time"}, Value{0.5}},
          {Id{"preamp"}, Value{false}},
          {Id{"spur_removal"}, Value{std::string{"auto"}}},
          {Id{"continuous"}, Value{true}}};
}

struct MatrixSession {
  std::unique_ptr<Session> session;
  std::optional<WriteReport> report;
};

inline MatrixSession open_matrix() {
  MatrixSession matrix;
  matrix.session = open_session("ATinySaSweepsTheFmBand");
  if(!matrix.session->ok()) {
    return matrix;
  }
  auto report = matrix.session->device().write(fm_matrix(), matrix.session->progress());
  if(report.has_value()) {
    matrix.report = std::move(*report);
  } else {
    ADD_FAILURE() << "the matrix write failed: " << report.error().message;
  }
  return matrix;
}

inline WriteResult const *result_for(WriteReport const &report, std::string_view id) {
  for(auto const &result : report.results) {
    if(result.id == id) {
      return &result;
    }
  }
  return nullptr;
}

struct GeneratorSession : ScriptedSession {
  GeneratorSession() {
    for(auto const *command :
        {"mode low output", "mode low input", "output off", "modulation off", "modulation am", "modulation fm", "modulation freq 1000",
         "modulation depth 80", "modulation deviation 3000", "levelchange -10", "sweep start 100000000", "sweep stop 200000000", "sweep span 0",
         "sweeptime 2", "freq 433000000", "caloutput off", "caloutput 30", "caloutput 10"}) {
      stream->answers[command] = std::string{command} + "\r\n";
    }
    stream->answers["calc 1"] = "calc 1\r\nOFF\r\n";
    stream->answers["ext_gain"] = "ext_gain\r\n0.0\r\n";
  }
  WriteResult set(char const *id, Value value) {
    auto const report = device->write({{Id{id}, std::move(value)}}, progress);
    EXPECT_TRUE(report.has_value()) << id << ": " << report.error().message;
    return report.has_value() ? report->results.at(0) : WriteResult{};
  }
  Value value(char const *id) {
    auto const values = device->read({Id{id}}, progress);
    EXPECT_TRUE(values.has_value()) << id;
    return values.has_value() ? values->at(0).second : Value{};
  }
  [[nodiscard]] std::size_t sent(std::string const &command) const {
    return static_cast<std::size_t>(std::ranges::count(stream->writes, command + "\r"));
  }
};

inline Value const *provenance_value(Frame const &frame, std::string_view id) {
  for(auto const &[value_id, value] : frame.provenance) {
    if(value_id == id) {
      return &value;
    }
  }
  return nullptr;
}

// The scan of the open's window; the data block holds its 450 points.
inline constexpr char const *open_window_scan = "scanraw 88000000 108000000 450";

inline std::string scan_reply() {
  std::string reply = std::string{open_window_scan} + "\r\n{";
  for(int point = 0; point < 450; ++point) {
    reply += std::string{"x\x00\x10", 3};
  }
  return reply + "}";
}

} // namespace tinysa_test
