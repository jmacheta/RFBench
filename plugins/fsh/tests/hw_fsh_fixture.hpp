#pragma once

// What the bench tests of the FSH20 share.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "rfbench/plugins/fsh/fsh_device.hpp"
#include "rfbench/test_support/hw_tiers.hpp"
#include "rfbench/transport/tcp_socket.hpp"

namespace hw_fsh_test {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::fsh;
using namespace std::chrono_literals;
using SteadyTime = std::chrono::steady_clock::time_point;

inline std::optional<std::string> fsh_host() {
  char const *host = std::getenv("RFBENCH_FSH_HOST"); // NOLINT(concurrency-mt-unsafe): the bench test is single-threaded, so getenv never races
  if(!test_support::hardware_requested() || host == nullptr || std::string_view{host}.empty()) {
    return std::nullopt;
  }
  return std::string{host};
}

inline std::optional<std::filesystem::path> record_dir() {
  char const *value = std::getenv("RFBENCH_RECORD_DIR"); // NOLINT(concurrency-mt-unsafe): the bench test is single-threaded, so getenv never races
  if(value == nullptr || std::string_view{value}.empty()) {
    return std::nullopt;
  }
  return std::filesystem::path{value};
}

inline std::string show(Value const &value) {
  return std::visit(
      [](auto const &given) -> std::string {
        using T = std::decay_t<decltype(given)>;
        if constexpr(std::is_same_v<T, std::monostate>) {
          return "none";
        } else if constexpr(std::is_same_v<T, bool>) {
          return given ? "true" : "false";
        } else if constexpr(std::is_same_v<T, std::int64_t> || std::is_same_v<T, double>) {
          return std::to_string(given);
        } else if constexpr(std::is_same_v<T, std::string>) {
          return given;
        } else {
          return "(composite)";
        }
      },
      value);
}

inline std::string_view outcome_name(Outcome outcome) {
  if(outcome == Outcome::applied) {
    return "applied";
  }
  if(outcome == Outcome::coerced) {
    return "coerced";
  }
  return "rejected";
}

// Ends acquire by one of its rules: idle after a number of frames, pause or idle at a time, close on request, and always idle
// at a limit.
class BenchSink final : public Sink {
public:
  void report(double fraction, std::string_view note) override {
    std::scoped_lock const lock{mutex};
    report_fractions.push_back(fraction);
    report_notes.emplace_back(note);
  }
  void busy_until([[maybe_unused]] SteadyTime expected_end, [[maybe_unused]] std::string_view note) override {
    std::scoped_lock const lock{mutex};
    ++busy_calls;
  }
  void not_busy() override {
    std::scoped_lock const lock{mutex};
    ++not_busy_calls;
  }
  [[nodiscard]] StopReason stop_requested() const override {
    if(close_requested.load()) {
      return StopReason::close;
    }
    std::scoped_lock const lock{mutex};
    auto const now = std::chrono::steady_clock::now();
    if(pause_at.has_value() && now >= *pause_at) {
      return StopReason::pause;
    }
    if((idle_after != 0 && received_frames.size() >= idle_after) || (stop_at.has_value() && now >= *stop_at)) {
      return StopReason::idle;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    std::scoped_lock const lock{mutex};
    received_frames.push_back(std::make_shared<Frame>(std::move(frame)));
  }
  void changed(Values values, [[maybe_unused]] std::uint64_t sequence) override {
    std::scoped_lock const lock{mutex};
    received_changes.push_back(std::move(values));
  }
  void schema_changed() override {}

  void idle_after_frames(std::size_t count) {
    std::scoped_lock const lock{mutex};
    idle_after = count;
  }
  void pause_in(std::chrono::milliseconds delay) {
    std::scoped_lock const lock{mutex};
    pause_at = std::chrono::steady_clock::now() + delay;
  }
  void stop_in(std::chrono::milliseconds limit) {
    std::scoped_lock const lock{mutex};
    stop_at = std::chrono::steady_clock::now() + limit;
  }
  void request_close() { close_requested.store(true); }

  [[nodiscard]] std::vector<std::shared_ptr<Frame const>> frames() const {
    std::scoped_lock const lock{mutex};
    return {received_frames.begin(), received_frames.end()};
  }
  [[nodiscard]] std::vector<double> reports() const {
    std::scoped_lock const lock{mutex};
    return report_fractions;
  }
  [[nodiscard]] std::vector<std::string> notes() const {
    std::scoped_lock const lock{mutex};
    return report_notes;
  }
  [[nodiscard]] std::size_t busy_count() const {
    std::scoped_lock const lock{mutex};
    return busy_calls;
  }
  [[nodiscard]] std::size_t not_busy_count() const {
    std::scoped_lock const lock{mutex};
    return not_busy_calls;
  }
  [[nodiscard]] std::vector<Values> changed() const {
    std::scoped_lock const lock{mutex};
    return received_changes;
  }

private:
  mutable std::mutex mutex;
  std::atomic<bool> close_requested{false};
  std::size_t idle_after = 0;
  std::optional<SteadyTime> pause_at;
  std::optional<SteadyTime> stop_at;
  std::vector<std::shared_ptr<Frame>> received_frames;
  std::vector<double> report_fractions;
  std::vector<std::string> report_notes;
  std::size_t busy_calls = 0;
  std::size_t not_busy_calls = 0;
  std::vector<Values> received_changes;
};

class QuietHost final : public Host {
public:
  void log([[maybe_unused]] Level level, [[maybe_unused]] std::string message) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

inline Value const *find(Values const &values, std::string_view id) {
  for(auto const &[name, value] : values) {
    if(name == id) {
      return &value;
    }
  }
  return nullptr;
}

inline double seconds_since(SteadyTime start) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); }

inline std::string scpi_number(double value) {
  std::array<char, 32> buffer{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg,cert-err33-c): std::format has no %g and the command bytes must stay as the manual spells them; the buffer is far larger than one number
  std::snprintf(buffer.data(), buffer.size(), "%g", value);
  return buffer.data();
}

// %g has six digits: too few for a frequency.
inline std::string scpi_hz(double value) { return std::format("{:.3f}", value); }

// Of a trigger, impedance or reference choice id.
inline std::string scpi_name(std::string_view id) {
  if(id == "free_run") {
    return "IMM";
  }
  if(id == "external") {
    return "EXT";
  }
  if(id == "internal") {
    return "INT";
  }
  if(id == "video") {
    return "VID";
  }
  if(id == "rising") {
    return "POS";
  }
  if(id == "falling") {
    return "NEG";
  }
  return std::string{id};
}

/** The "tx" lines, in order; a line that is no JSON object counts as nothing. */
inline std::vector<std::string> recording_tx(std::filesystem::path const &file) {
  std::vector<std::string> sent;
  std::ifstream input{file};
  std::string text;
  while(std::getline(input, text)) {
    auto const json = nlohmann::json::parse(text, nullptr, false);
    if(json.is_object() && json.value("dir", "") == "tx" && json.contains("data") && json["data"].is_string()) {
      sent.push_back(json["data"].get<std::string>());
    }
  }
  return sent;
}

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

// Reopened and written back to the analyzer mode after every test, so that it ends without an output.
class FshHardware : public ::testing::Test {
protected:
  void SetUp() override {
    host_name = fsh_host();
    if(!host_name.has_value()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 and RFBENCH_FSH_HOST are required";
    }
    // The probe's connection closes with the socket.
    auto socket = transport::TcpSocket::connect(*host_name, 5555, 3s);
    if(!socket.has_value()) {
      GTEST_SKIP() << "no R&S FSH at " << *host_name << ": " << socket.error().message;
    }
    if(!socket->write("*IDN?\n").has_value() || !socket->read_until("\n", 5s).has_value()) {
      GTEST_SKIP() << "the R&S FSH at " << *host_name << " does not answer *IDN? within 5 s";
    }
    probed = true;
  }

  void TearDown() override {
    device.reset(); // writes ABOR when a measurement is pending
    if(!probed) {
      return;
    }
    if(!restore_lines.empty()) { // back to what the test found, also when one of its asserts failed
      auto socket = transport::TcpSocket::connect(*host_name, 5555, 3s);
      EXPECT_TRUE(socket.has_value()) << (socket.has_value() ? "" : socket.error().message);
      if(socket.has_value()) {
        for(auto const &line : restore_lines) {
          EXPECT_TRUE(socket->write(line + "\n").has_value());
        }
        EXPECT_TRUE(socket->write("SYST:ERR?\n").has_value());
        auto const error = socket->read_until("\n", 3s);
        EXPECT_TRUE(error.has_value() && error->starts_with("0,")) << (error.has_value() ? *error : error.error().message);
      }
    }
    auto reopened = connect(false, {});
    EXPECT_TRUE(reopened.has_value()) << (reopened.has_value() ? "" : reopened.error().message); // the open changes nothing, the mode included
    if(reopened.has_value()) { // an instrument left in NAN goes back to SAN; one in SAN is asked INST? only
      auto const back = (*reopened)->write({{Id{"mode"}, Value{std::string{"analyzer"}}}}, progress);
      EXPECT_TRUE(back.has_value()) << (back.has_value() ? "" : back.error().message);
    }
  }

  Result<std::unique_ptr<Device>> connect(bool recorded, FshOptions options, std::optional<std::string> name = std::nullopt,
                                          std::optional<std::filesystem::path> record_path = std::nullopt) {
    auto socket = transport::TcpSocket::connect(*host_name, 5555, 3s);
    if(!socket.has_value()) {
      return std::unexpected{to_device_error(socket.error())};
    }
    std::unique_ptr<transport::Stream> stream = std::make_unique<transport::TcpSocket>(std::move(*socket));
    std::optional<std::filesystem::path> file;
    if(record_path.has_value()) {
      file = *record_path; // the test's own recording, whatever RFBENCH_RECORD_DIR says
    } else if(recorded) {
      if(auto const dir = record_dir(); dir.has_value()) {
        std::filesystem::create_directories(*dir);
        file = *dir / ((name.has_value() ? *name : ::testing::UnitTest::GetInstance()->current_test_info()->name()) + std::string{".jsonl"});
      }
    }
    if(file.has_value()) {
      auto wrapped = transport::record(std::move(stream), *file);
      if(!wrapped.has_value()) {
        return std::unexpected{to_device_error(wrapped.error())};
      }
      stream = std::move(*wrapped);
    }
    return open_fsh(std::move(stream), host, progress, options);
  }

  void open(std::chrono::milliseconds status_interval = 1h) {
    FshOptions options;
    options.status_interval = status_interval;
    auto opened = connect(true, options);
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device = std::move(*opened);
  }

  // Logs every outcome.
  WriteReport write(Values const &changes, char const *what) {
    auto const start = std::chrono::steady_clock::now();
    auto report = device->write(changes, progress);
    EXPECT_TRUE(report.has_value()) << what << ": " << (report.has_value() ? "" : report.error().message);
    if(!report.has_value()) {
      return {};
    }
    // A mode switch takes up to 13.3 s; the plugin's limit for it is 18 s.
    bool const mode_write = std::ranges::any_of(changes, [](auto const &entry) { return entry.first == Id{"mode"}; });
    EXPECT_LT(seconds_since(start), mode_write ? 18.0 : 15.0)
        << what << (mode_write ? ": a mode write takes more than 18 s" : ": a write takes more than 15 s");
    for(auto const &result : report->results) {
      std::println("[M] {:<28} {:<26} {:<8} -> {} {}", what, result.id, std::string{outcome_name(result.outcome)}, show(result.value),
                   result.message);
    }
    for(auto const &[id, value] : report->changed) {
      std::println("[M]   changed {} = {}", id, show(value));
    }
    return *report;
  }

  void write_ok(Values const &changes, char const *what) {
    auto const report = write(changes, what);
    for(auto const &result : report.results) {
      EXPECT_NE(result.outcome, Outcome::rejected) << what << ": " << result.id << ": " << result.message;
    }
  }

  // Ends idle after the frames, or at the limit.
  std::vector<std::shared_ptr<Frame const>> measure(std::size_t frames, std::chrono::milliseconds limit) {
    BenchSink sink;
    sink.idle_after_frames(frames);
    sink.stop_in(limit);
    auto const done = device->acquire(sink);
    EXPECT_TRUE(done.has_value()) << (done.has_value() ? "" : done.error().message);
    return sink.frames();
  }

  QuietHost host;
  BenchSink progress;
  std::optional<std::string> host_name;
  bool probed = false;                    // the fixture's SetUp answered *IDN?; only then does TearDown reopen
  std::vector<std::string> restore_lines; // SCPI lines that TearDown writes to bring the instrument back
  std::unique_ptr<Device> device;
};

} // namespace hw_fsh_test
