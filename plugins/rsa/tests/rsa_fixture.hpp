#pragma once

// The fixture and helpers of the RSA unit tests.

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstring>
#include <fstream>
#include <future>
#include <iterator>
#include <limits>
#include <mutex>
#include <ranges>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/plugin.hpp"

#include "fake_rsa.hpp"
#include "rfbench/plugins/rsa/rsa_device.hpp"
#include "rfbench/test_support/latency.hpp"

namespace rsa_test {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::rsa;
using namespace std::chrono_literals;
using std::views::enumerate;
using SteadyTime = std::chrono::steady_clock::time_point;
using fake::fake;
namespace v = rfbench::plugins::rsa::vendor;

constexpr char const *serial = "B010676";
constexpr std::array<char const *, 7> acquisition_flag_ids_for_test = {"status.adc_overrange", "status.ref_osc_unlock",  "status.low_supply",
                                                                       "status.data_lost",     "status.event_overrange", "status.event_trigger",
                                                                       "status.event_1pps"};

// stop_requested follows a script.
class Probe final : public Sink {
public:
  void report(double fraction, std::string_view note) override {
    std::scoped_lock const lock{mutex};
    reported_fractions.push_back(fraction);
    reported_notes.emplace_back(note);
  }
  void busy_until(SteadyTime end, std::string_view note) override {
    std::scoped_lock const lock{mutex};
    busy_announcements.emplace_back(end, std::string{note});
  }
  void not_busy() override {
    std::scoped_lock const lock{mutex};
    ++not_busy_calls;
  }
  [[nodiscard]] StopReason stop_requested() const override {
    std::function<StopReason()> script;
    {
      std::scoped_lock const lock{mutex};
      script = stop_script;
    }
    return script ? script() : StopReason::none;
  }
  void frame(Frame frame) override {
    std::scoped_lock const lock{mutex};
    received_frames.push_back(std::move(frame));
  }
  void changed(Values values, std::uint64_t sequence) override {
    std::scoped_lock const lock{mutex};
    reported_changes.emplace_back(std::move(values), sequence);
  }
  void schema_changed() override {}

  void script(std::function<StopReason()> script) {
    std::scoped_lock const lock{mutex};
    stop_script = std::move(script);
  }
  void pause_after_frames(std::size_t count) {
    script([this, count] { return frames().size() >= count ? StopReason::pause : StopReason::none; });
  }
  // as many waits since the log was cleared
  void pause_after_waits(int count) {
    script([count] { return fake().count_of("SPECTRUM_WaitForTraceReady") >= count ? StopReason::pause : StopReason::none; });
  }
  [[nodiscard]] std::vector<Frame> frames() const {
    std::scoped_lock const lock{mutex};
    return received_frames;
  }
  [[nodiscard]] std::vector<double> reports() const {
    std::scoped_lock const lock{mutex};
    return reported_fractions;
  }
  [[nodiscard]] std::vector<std::string> report_notes() const {
    std::scoped_lock const lock{mutex};
    return reported_notes;
  }
  [[nodiscard]] std::vector<std::pair<SteadyTime, std::string>> busy() const {
    std::scoped_lock const lock{mutex};
    return busy_announcements;
  }
  [[nodiscard]] int not_busy_count() const {
    std::scoped_lock const lock{mutex};
    return not_busy_calls;
  }
  [[nodiscard]] std::vector<std::pair<Values, std::uint64_t>> changed_values() const {
    std::scoped_lock const lock{mutex};
    return reported_changes;
  }

private:
  mutable std::mutex mutex;
  std::function<StopReason()> stop_script;
  std::vector<Frame> received_frames;
  std::vector<double> reported_fractions;
  std::vector<std::string> reported_notes;
  std::vector<std::pair<SteadyTime, std::string>> busy_announcements;
  std::vector<std::pair<Values, std::uint64_t>> reported_changes;
  int not_busy_calls = 0;
};

class LogHost final : public Host {
public:
  void log(Level level, std::string message) override {
    std::scoped_lock const lock{mutex};
    messages.emplace_back(level, std::move(message));
  }
  [[nodiscard]] std::filesystem::path data_directory() const override { return std::filesystem::temp_directory_path(); }
  [[nodiscard]] std::size_t count(Level level) const {
    std::scoped_lock const lock{mutex};
    return static_cast<std::size_t>(std::ranges::count_if(messages, [&](auto const &entry) { return entry.first == level; }));
  }

private:
  mutable std::mutex mutex;
  std::vector<std::pair<Level, std::string>> messages;
};

inline Value const *find(Values const &values, std::string_view id) {
  for(auto const &[value_id, value] : values) {
    if(value_id == id) {
      return &value;
    }
  }
  return nullptr;
}

inline bool values_equal_for_test(Value const &first, Value const &second) {
  if(first.index() != second.index()) {
    return false;
  }
  if(auto const *number = std::get_if<double>(&first); number != nullptr) {
    return *number == std::get<double>(second);
  }
  if(auto const *flag = std::get_if<bool>(&first); flag != nullptr) {
    return *flag == std::get<bool>(second);
  }
  if(auto const *integer = std::get_if<std::int64_t>(&first); integer != nullptr) {
    return *integer == std::get<std::int64_t>(second);
  }
  if(auto const *text = std::get_if<std::string>(&first); text != nullptr) {
    return *text == std::get<std::string>(second);
  }
  return true;
}

inline double real(Values const &values, std::string_view id) {
  auto const *value = find(values, id);
  return value != nullptr && std::holds_alternative<double>(*value) ? std::get<double>(*value) : std::nan("");
}

inline Parameter const *parameter_of(Schema const &schema, std::string_view id) {
  auto const found = std::ranges::find_if(schema.parameters, [&](Parameter const &parameter) { return parameter.id == id; });
  return found == schema.parameters.end() ? nullptr : &*found;
}

inline WriteResult const &result_for(WriteReport const &report, std::string_view id) {
  for(auto const &result : report.results) {
    if(result.id == id) {
      return result;
    }
  }
  ADD_FAILURE() << "no result for " << id;
  static WriteResult const none{};
  return none;
}

inline std::vector<std::string> names(std::vector<std::string> calls) {
  for(auto &call : calls) {
    call = call.substr(0, call.find('('));
  }
  return calls;
}

inline bool contains(std::vector<std::string> const &calls, std::string const &prefix) {
  return std::ranges::any_of(calls, [&](std::string const &call) { return call.starts_with(prefix); });
}

inline std::ptrdiff_t position(std::vector<std::string> const &calls, std::string const &prefix, std::size_t from = 0) {
  for(auto const [position, call] : enumerate(calls)) {
    auto const index = static_cast<std::size_t>(position);
    if(index >= from && call.starts_with(prefix)) {
      return static_cast<std::ptrdiff_t>(index);
    }
  }
  return -1;
}

// The Sets, Run and Stop, without the Gets and the waits.
inline std::vector<std::string> mutating(std::vector<std::string> calls) {
  std::erase_if(calls, [](std::string const &call) { return call.find("_Get") != std::string::npos || call.starts_with("SPECTRUM_WaitFor"); });
  return calls;
}

inline bool wait_for(std::function<bool()> const &condition, std::chrono::milliseconds limit = 30s) {
  auto const end = std::chrono::steady_clock::now() + limit;
  while(!condition()) {
    if(std::chrono::steady_clock::now() > end) {
      return false;
    }
    std::this_thread::sleep_for(1ms);
  }
  return true;
}

class Rsa : public testing::Test {
protected:
  void SetUp() override {
    fake().reset();
    fake().clock = &clock;
  }
  // wait_until_released first: a disconnect thread of the test must end before the fake is reset
  void TearDown() override {
    device.reset();
    fake().release_all();
    EXPECT_TRUE(wait_until_released(30s));
    fake().reset();
  }

  Result<std::unique_ptr<Device>> open_device(std::string_view serial_number = serial) {
    return open_rsa(fake::make_api(), serial_number, host, probe, clock);
  }
  Device &open() {
    auto opened = open_device();
    EXPECT_TRUE(opened.has_value()) << (opened.has_value() ? "" : opened.error().message);
    device = std::move(*opened);
    return *device;
  }
  Device &dev() { return *device; }
  Result<WriteReport> write(Values const &changes) { return dev().write(changes, probe); }
  WriteReport written(Values const &changes) {
    auto report = write(changes);
    EXPECT_TRUE(report.has_value()) << (report.has_value() ? "" : report.error().message);
    return report.has_value() ? *report : WriteReport{};
  }
  Values values(std::vector<Id> ids = {}) {
    auto out = dev().read(ids, probe);
    EXPECT_TRUE(out.has_value()) << (out.has_value() ? "" : out.error().message);
    return out.has_value() ? *out : Values{};
  }
  // that many more frames
  Result<void> acquire_until(std::size_t frames) {
    probe.pause_after_frames(frames);
    return dev().acquire(probe);
  }

  ManualClock clock;
  LogHost host;
  Probe probe;
  std::unique_ptr<Device> device;
};

inline DiscoveryContext usb_context(std::vector<transport::UsbDevice> usb) {
  DiscoveryContext context;
  context.usb = std::move(usb);
  return context;
}

inline transport::UsbDevice rsa_usb(std::string serial_number = serial, std::string product = "RSA507A") {
  return transport::UsbDevice{
      .vendor_id = 0x0699, .product_id = 0xa500, .serial = std::move(serial_number), .product = std::move(product), .manufacturer = "Tektronix"};
}

} // namespace rsa_test
