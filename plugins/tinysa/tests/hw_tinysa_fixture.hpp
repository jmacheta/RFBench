#pragma once

// With RFBENCH_RECORD_DIR set, each test records to <dir>/<test>.jsonl, for the unit tests.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/plugins/tinysa/tinysa_device.hpp"
#include "rfbench/test_support/hw_tiers.hpp"
#include "rfbench/test_support/quiet_host.hpp"
#include "rfbench/transport/usb_serial.hpp"

namespace hw_tinysa_test {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::tinysa;

using namespace std::chrono_literals;
using SteadyTime = std::chrono::steady_clock::time_point;

inline std::optional<std::filesystem::path> record_dir() {
  char const *value = std::getenv("RFBENCH_RECORD_DIR"); // NOLINT(concurrency-mt-unsafe): the bench test is single-threaded, so getenv never races
  if(value == nullptr || std::string_view{value}.empty()) {
    return std::nullopt;
  }
  return std::filesystem::path{value};
}

class BenchSink final : public Sink {
public:
  void report([[maybe_unused]] double fraction, [[maybe_unused]] std::string_view note) override {}
  void busy_until(SteadyTime expected_end, [[maybe_unused]] std::string_view note) override {
    {
      std::scoped_lock const lock{mutex};
      busy_end_times.push_back(expected_end);
    }
    condition.notify_all();
  }
  void not_busy() override {
    {
      std::scoped_lock const lock{mutex};
      ++not_busy_calls;
    }
    condition.notify_all();
  }
  [[nodiscard]] StopReason stop_requested() const override {
    if(close_requested.load()) {
      return StopReason::close;
    }
    std::scoped_lock const lock{mutex};
    if(pause_after_frame_count != 0 && received_frames.size() >= pause_after_frame_count) {
      return StopReason::pause;
    }
    return StopReason::none;
  }
  void frame(Frame frame) override {
    if(frame.swept.has_value()) {
      return; // of a running sweep
    }
    {
      std::scoped_lock const lock{mutex};
      received_frames.push_back(std::make_shared<Frame>(std::move(frame)));
    }
    condition.notify_all();
  }
  void changed(Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {
    {
      std::scoped_lock const lock{mutex};
      changed_values.push_back(std::move(values));
    }
    condition.notify_all();
  }
  void schema_changed() override {}

  void request_close() { close_requested.store(true); }
  void pause_after_frames(std::size_t count) { pause_after_frame_count = count; }

  [[nodiscard]] bool wait_busy(std::chrono::milliseconds timeout) {
    std::unique_lock lock{mutex};
    return condition.wait_for(lock, timeout, [&] { return !busy_end_times.empty(); });
  }

  [[nodiscard]] std::vector<std::shared_ptr<Frame const>> frames() const {
    std::scoped_lock const lock{mutex};
    return std::vector<std::shared_ptr<Frame const>>{received_frames.begin(), received_frames.end()};
  }
  [[nodiscard]] std::size_t frame_count() const {
    std::scoped_lock const lock{mutex};
    return received_frames.size();
  }
  [[nodiscard]] std::vector<SteadyTime> busy_ends() const {
    std::scoped_lock const lock{mutex};
    return busy_end_times;
  }
  [[nodiscard]] std::size_t not_busy_count() const {
    std::scoped_lock const lock{mutex};
    return not_busy_calls;
  }

private:
  mutable std::mutex mutex;
  std::condition_variable condition;
  std::atomic<bool> close_requested{false};
  std::size_t pause_after_frame_count = 0;
  std::vector<std::shared_ptr<Frame>> received_frames;
  std::vector<SteadyTime> busy_end_times;
  std::size_t not_busy_calls = 0;
  std::vector<Values> changed_values;
};

// Opened through the driver so that `?record=` works.
class TinySaHardware : public ::testing::Test {
protected:
  void SetUp() override {
    if(!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    auto const found = discover_tinysa();
    if(found.empty()) {
      GTEST_SKIP() << "no tinySA (USB 0483:5740 or 1781:0a44, product tinySA*) on the bus"; // the basic tier skips when the instrument is absent
    }
    ASSERT_EQ(found.size(), 1U) << "more than one tinySA: which one is the bench unit?";
    port_path = found[0].address.substr(std::strlen("tinysa:"));
  }

  void TearDown() override {
    if(device != nullptr && !restore_settings.empty()) {
      auto const report = device->write(restore_settings, progress); // also after a failed assertion or a skip
      EXPECT_TRUE(report.has_value()) << "restore: " << (report.has_value() ? "" : report.error().message);
    }
    device.reset();
    if(!port_path.has_value()) {
      return;
    }
    // Shows that the port answers again.
    auto reopened = open_device(false);
    EXPECT_TRUE(reopened.has_value()) << (reopened.has_value() ? "" : reopened.error().message);
  }

  static std::vector<Found> discover_tinysa() {
    DiscoveryContext context;
    context.serial_ports = transport::list_usb_serial_ports();
    TinySaDriver driver;
    return driver.discover(context);
  }

  Result<std::unique_ptr<Device>> open_recorded(char const *test_name) {
    std::string address = "tinysa:" + port_path.value();
    if(auto const dir = record_dir(); dir.has_value()) {
      std::filesystem::create_directories(dir.value());
      address += "?record=" + (dir.value() / (std::string{test_name} + ".jsonl")).string();
    }
    TinySaDriver driver;
    return driver.open(address, host, progress);
  }

  Result<std::unique_ptr<Device>> open_device(bool recorded) {
    if(recorded) {
      return open_recorded(::testing::UnitTest::GetInstance()->current_test_info()->name());
    }
    TinySaDriver driver;
    return driver.open("tinysa:" + port_path.value(), host, progress);
  }

  void open() {
    auto opened = open_device(true);
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device = std::move(*opened);
  }

  void expect_write_ok(Values const &changes, char const *what) {
    auto report = device->write(changes, progress);
    ASSERT_TRUE(report.has_value()) << what << ": " << report.error().message;
    for(auto const &result : report->results) {
      EXPECT_NE(result.outcome, Outcome::rejected) << what << ": " << result.id << ": " << result.message;
    }
  }

  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  BenchSink progress;
  std::optional<std::string> port_path;
  std::unique_ptr<Device> device;
  Values restore_settings; // what TearDown writes back before closing
};

} // namespace hw_tinysa_test
