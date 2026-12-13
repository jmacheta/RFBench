#ifndef RFBENCH_LIBREVNA_TEST_SUPPORT_HPP
#define RFBENCH_LIBREVNA_TEST_SUPPORT_HPP

// What the unit tests of the librevna plugin share: the Progress and Sink, the host, the way a fake GUI is opened in either address form,
// and helpers over the values a device returns. The replies of the fake GUI are scripted from the document, not recorded.

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "fake_gui.hpp"
#include "rfbench/device/device.hpp"

namespace rfbench::librevna_test {

using namespace rfbench::device;
using namespace rfbench::plugins::librevna;

class QuietHost final : public Host {
public:
  void log([[maybe_unused]] Level level, [[maybe_unused]] std::string message) override {}
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
};

// The Progress and Sink of a test: it keeps what the plugin reports and returns the stop reason the test set, or one set after a number of
// frames.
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
    if (stop_after_frames != 0 && frames.size() >= stop_after_frames) {
      return frame_stop;
    }
    return stop;
  }
  void frame(Frame frame) override {
    std::scoped_lock const lock{mutex};
    frames.push_back(std::move(frame));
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

// The options of a test: status polls and the stall limit as the test needs them.
inline LibreVnaOptions test_options(std::chrono::milliseconds status_interval = 10s, std::chrono::milliseconds stall_limit = 60s,
                                    std::chrono::milliseconds start_limit = 2500ms) {
  LibreVnaOptions options;
  options.status_interval = status_interval;
  options.stall_limit = stall_limit;
  options.start_limit = start_limit;
  options.connect_delay = 0ms; // the fake GUI has no settling device
  return options;
}

// A device opened over a fake GUI, with what the test needs to look at.
struct Session {
  std::shared_ptr<FakeGui> gui = std::make_shared<FakeGui>();
  QuietHost host;
  TestSink sink;
  std::unique_ptr<Device> device;
  std::filesystem::path folder; // the private folder of the serial form
  Error error{Code::device_error, "", ""};

  // Opens the attach form: no GUI process.
  bool open_attached(LibreVnaOptions options = test_options()) {
    auto opened = open_librevna(std::make_unique<FakeStream>(gui), nullptr, host, sink, std::move(options));
    return finish(std::move(opened));
  }

  // Opens the serial form: a harmless program stands in for the private GUI, and a private folder is made for the device to remove.
  bool open_private(LibreVnaOptions options = test_options()) {
    std::string pattern = (std::filesystem::temp_directory_path() / "rfbench-librevna-testXXXXXX").string();
    if (::mkdtemp(pattern.data()) == nullptr) {
      return false;
    }
    folder = pattern;
    options.private_folder = folder;
    options.serial = "209D30805532";
    auto process = transport::ChildProcess::start("/bin/sleep", {"31337"}, {});
    if (!process.has_value()) {
      return false;
    }
    auto opened = open_librevna(std::make_unique<FakeStream>(gui), std::make_unique<transport::ChildProcess>(std::move(process.value())), host, sink,
                                std::move(options));
    return finish(std::move(opened));
  }

  Result<Values> read_all() { return device->read({}, sink); }
  Result<WriteReport> write(Values const &changes) { return device->write(changes, sink); }

private:
  bool finish(Result<std::unique_ptr<Device>> opened) {
    if (!opened.has_value()) {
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

inline Parameter const *find_parameter(Schema const &schema, std::string_view id) {
  auto const found = std::ranges::find(schema.parameters, id, &Parameter::id);
  return found == schema.parameters.end() ? nullptr : &*found;
}

// The commands a test expects, as the plugin sends them.
using Commands = std::vector<std::string>;

// How many processes have the given text in their command line; /proc is read, nothing is signalled.
inline int count_processes_with(std::string_view text) {
  int count = 0;
  for (auto const &entry : std::filesystem::directory_iterator{"/proc"}) {
    std::ifstream file{entry.path() / "cmdline"};
    std::string line{std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
    count += line.find(text) != std::string::npos ? 1 : 0;
  }
  return count;
}

} // namespace rfbench::librevna_test

#endif
