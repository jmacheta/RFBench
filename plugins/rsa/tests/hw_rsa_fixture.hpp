#ifndef RFBENCH_RSA_HW_FIXTURE_HPP
#define RFBENCH_RSA_HW_FIXTURE_HPP

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <condition_variable>
#include <cstdlib>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <ranges>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/test_support/hw_tiers.hpp"
#include "rfbench/test_support/quiet_host.hpp"
#include "rfbench/transport/usb_serial.hpp"

#include "rfbench/plugins/rsa/rsa_device.hpp"

namespace rsa_hw {

using namespace rfbench;
using namespace rfbench::device;
using namespace rfbench::plugins::rsa;
using namespace std::chrono_literals;
using SteadyTime = std::chrono::steady_clock::time_point;
namespace v = vendor;

// Refuses a generator level above -20 dBm and the GNSS antenna power on.
struct Guard {
  Api real;
  std::mutex mutex;
  std::vector<std::string> log;
  std::vector<std::string> refusals;
  std::vector<double> stop_ms;

  void note(std::string entry) {
    std::scoped_lock const lock{mutex};
    log.push_back(std::move(entry));
  }
  void refuse(std::string entry) {
    std::scoped_lock const lock{mutex};
    log.push_back("REFUSED " + entry);
    refusals.push_back(std::move(entry));
  }
  [[nodiscard]] std::vector<std::string> entries() {
    std::scoped_lock const lock{mutex};
    return log;
  }
  [[nodiscard]] bool refused() {
    std::scoped_lock const lock{mutex};
    return !refusals.empty();
  }
};

inline Guard &guard() {
  static Guard instance;
  return instance;
}

inline v::ReturnStatus guarded_enable(bool enabled) {
  guard().note(std::string{"TRKGEN_SetEnable("} + (enabled ? "true" : "false") + ")");
  return guard().real.TRKGEN_SetEnable(enabled);
}
inline v::ReturnStatus guarded_level(double dbm) {
  if(!(dbm <= -20.0)) {
    guard().refuse("TRKGEN_SetOutputLevel(" + std::to_string(dbm) + ")");
    return v::errorParameter;
  }
  guard().note("TRKGEN_SetOutputLevel(" + std::to_string(dbm) + ")");
  return guard().real.TRKGEN_SetOutputLevel(dbm);
}
inline v::ReturnStatus guarded_gnss(bool enabled) {
  if(enabled) {
    guard().refuse("GNSS_SetAntennaPower(true)");
    return v::errorParameter;
  }
  guard().note("GNSS_SetAntennaPower(false)");
  return guard().real.GNSS_SetAntennaPower(false);
}
inline v::ReturnStatus guarded_stop() {
  auto const start = std::chrono::steady_clock::now();
  guard().note("DEVICE_Stop");
  auto const status = guard().real.DEVICE_Stop();
  std::scoped_lock const lock{guard().mutex};
  guard().stop_ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
  return status;
}
inline v::ReturnStatus guarded_disconnect() {
  guard().note("DEVICE_Disconnect");
  return guard().real.DEVICE_Disconnect();
}

inline Api guarded(Api real) {
  guard().real = real;
  {
    std::scoped_lock const lock{guard().mutex};
    guard().log.clear();
    guard().refusals.clear();
    guard().stop_ms.clear();
  }
  real.TRKGEN_SetEnable = &guarded_enable;
  real.TRKGEN_SetOutputLevel = &guarded_level;
  real.GNSS_SetAntennaPower = &guarded_gnss;
  real.DEVICE_Stop = &guarded_stop;
  real.DEVICE_Disconnect = &guarded_disconnect;
  return real;
}

class BenchSink final : public Sink {
public:
  void report([[maybe_unused]] double fraction, [[maybe_unused]] std::string_view note) override {
    std::scoped_lock const lock{mutex};
    ++report_count;
  }
  void busy_until([[maybe_unused]] SteadyTime end, [[maybe_unused]] std::string_view note) override {}
  void not_busy() override {}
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
  void changed([[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t sequence) override {}
  void schema_changed() override {}

  void script(std::function<StopReason()> script) {
    std::scoped_lock const lock{mutex};
    stop_script = std::move(script);
  }
  void pause_after_frames(std::size_t count) {
    script([this, count] { return frames().size() >= count ? StopReason::pause : StopReason::none; });
  }
  void pause_after_reports(std::size_t count) {
    script([this, count] { return reports() >= count ? StopReason::pause : StopReason::none; });
  }
  [[nodiscard]] std::vector<Frame> frames() const {
    std::scoped_lock const lock{mutex};
    return received_frames;
  }
  [[nodiscard]] std::size_t reports() const {
    std::scoped_lock const lock{mutex};
    return report_count;
  }

private:
  mutable std::mutex mutex;
  std::function<StopReason()> stop_script;
  std::vector<Frame> received_frames;
  std::size_t report_count = 0;
};

inline double real_of(Values const &values, std::string_view id) {
  for(auto const &[value_id, value] : values) {
    if(value_id == id && std::holds_alternative<double>(value)) {
      return std::get<double>(value);
    }
  }
  return std::nan("");
}

inline Value const *find(Values const &values, std::string_view id) {
  for(auto const &[value_id, value] : values) {
    if(value_id == id) {
      return &value;
    }
  }
  return nullptr;
}

struct Stats {
  double min = 0, max = 0, median = 0;
  std::size_t argmax = 0;
  bool finite = true;
};

inline Stats stats_of(Frame const &frame) {
  auto data = std::get<std::vector<float>>(frame.channels.at(0).data);
  Stats stats;
  stats.argmax = static_cast<std::size_t>(std::ranges::max_element(data) - data.begin());
  stats.finite = std::ranges::all_of(data, [](float value) { return std::isfinite(value); });
  std::ranges::sort(data);
  stats.min = static_cast<double>(data.front());
  stats.max = static_cast<double>(data.back());
  stats.median = static_cast<double>(data[data.size() / 2]);
  return stats;
}

// The suite's name sorts a test into its tier (CMakeLists.txt); Rf needs the setup rsa_loopback_<dB>db.
enum class Needs : std::uint8_t { analyzer, loopback };

template <Needs needs, int suite> class RsaFixture : public testing::Test {
protected:
  void SetUp() override {
    if(!test_support::hardware_requested()) {
      GTEST_SKIP() << "RFBENCH_HARDWARE=1 is not set";
    }
    auto real = load_vendor_library(library_candidates());
    ASSERT_TRUE(real.has_value()) << real.error().message;
    api = guarded(*real);
    for(auto const &usb : transport::list_usb_devices()) {
      if(usb.vendor_id == 0x0699 && usb.product.starts_with("RSA") && !usb.serial.empty()) {
        serial = usb.serial;
        break;
      }
    }
    if(serial.empty()) {
      GTEST_SKIP() << "no RSA (USB 0699, product RSA*) on the bus"; // the basic tier skips when the instrument is absent
    }
    if constexpr(needs == Needs::loopback) {
      auto const setup = test_support::rf_setup_parameter("rsa_loopback_", "db");
      if(!setup.has_value()) {
        GTEST_SKIP() << "RFBENCH_RF_SETUP does not name rsa_loopback_<dB>db (the tracking generator through that attenuation into the RF input)";
      }
      ASSERT_GE(*setup, 20.0) << "the rsa_loopback setup must name at least 20 dB of attenuation";
      loopback_db = *setup;
    }
    ready = true;
  }

  void TearDown() override {
    if(!ready) {
      return;
    }
    if(device != nullptr) {
      BenchSink quiet;
      std::ignore = device->write({{Id{"generator.output"}, Value{false}}}, quiet);
      device.reset();
    }
    runner.reset();
    EXPECT_TRUE(wait_until_released(30s)) << "the disconnect did not end";
    EXPECT_FALSE(guard().refused()) << "the bench guard refused a call";
    EXPECT_FALSE(claimed_serial().has_value());
  }

  Result<std::unique_ptr<Device>> open_device() { return open_rsa(api, serial, host, sink, clock); }
  void open() {
    auto opened = open_device();
    ASSERT_TRUE(opened.has_value()) << opened.error().message;
    device = std::move(*opened);
  }

  // The outcomes are printed when they are not "applied".
  std::optional<WriteReport> write_ok(Values const &changes, char const *what = "") {
    auto report = device->write(changes, sink);
    EXPECT_TRUE(report.has_value()) << what << ": " << (report.has_value() ? "" : report.error().message);
    if(!report.has_value()) {
      return std::nullopt;
    }
    for(auto const &result : report->results) {
      EXPECT_NE(result.outcome, Outcome::rejected) << what << ": " << result.id << ": " << result.message;
      if(result.outcome == Outcome::coerced) {
        std::println("[coerced] {} {}", what, result.id);
      }
    }
    return *report;
  }

  std::optional<Frame> next_frame(std::uint64_t min_sequence, std::chrono::seconds limit = 80s) {
    auto const end = std::chrono::steady_clock::now() + limit;
    while(std::chrono::steady_clock::now() < end) {
      auto const have = sink.frames().size();
      sink.pause_after_frames(have + 1);
      auto const result = device->acquire(sink);
      EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
      if(!result.has_value()) {
        return std::nullopt;
      }
      auto const frames = sink.frames();
      if(frames.size() > have && frames.back().settings_sequence >= min_sequence) {
        return frames.back();
      }
    }
    ADD_FAILURE() << "no frame with settings sequence " << min_sequence << " in " << limit.count() << " s";
    return std::nullopt;
  }

  double loopback_db = 0;
  Api api{};
  std::string serial;
  bool ready = false;
  rfbench::test_support::QuietHost host{std::filesystem::temp_directory_path()};
  BenchSink sink;
  SteadyClock clock;
  std::unique_ptr<Device> device;
  std::unique_ptr<DeviceRunner> runner;
};

using RsaHardware = RsaFixture<Needs::analyzer, 0>;
using RsaHardwareLong = RsaFixture<Needs::analyzer, 1>;
using RsaHardwareRf = RsaFixture<Needs::loopback, 0>;
using RsaHardwareRfLong = RsaFixture<Needs::loopback, 1>;

class GeneratorOff {
public:
  explicit GeneratorOff(Device &device) : device(device) {}
  ~GeneratorOff() {
    BenchSink quiet;
    std::ignore = device.write({{Id{"generator.output"}, Value{false}}}, quiet);
  }
  GeneratorOff(GeneratorOff const &) = delete;
  GeneratorOff &operator=(GeneratorOff const &) = delete;
  GeneratorOff(GeneratorOff &&) = delete;
  GeneratorOff &operator=(GeneratorOff &&) = delete;

private:
  Device &device;
};

class RunnerRecorder : public RunnerEvents {
public:
  void schema([[maybe_unused]] Schema schema, [[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {}
  void values([[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t settings_sequence) override {}
  void frame(std::shared_ptr<Frame const> frame) override {
    {
      std::scoped_lock const lock{mutex};
      ++frame_count;
      last_frame = std::move(frame);
    }
    cv.notify_all();
  }
  void busy([[maybe_unused]] std::optional<SteadyTime> until, [[maybe_unused]] std::string note) override {}
  void unresponsive([[maybe_unused]] std::optional<SteadyTime> since) override { unresponsive_seen = true; }
  void progress([[maybe_unused]] OperationId operation, [[maybe_unused]] double fraction, [[maybe_unused]] std::string note) override {
    {
      std::scoped_lock const lock{mutex};
      ++progress_count;
    }
    cv.notify_all();
  }
  void closed(std::optional<Error> reason) override {
    {
      std::scoped_lock const lock{mutex};
      ++closed_count;
      if(reason.has_value()) {
        close_error = reason->message;
        disconnected = reason->code == Code::disconnected;
      }
    }
    cv.notify_all();
  }
  template <class Predicate> bool wait_for(Predicate &&predicate, std::chrono::milliseconds limit) {
    std::unique_lock lock{mutex};
    return cv.wait_for(lock, limit, std::forward<Predicate>(predicate));
  }
  std::mutex mutex;
  std::condition_variable cv;
  std::size_t frame_count = 0;
  std::size_t progress_count = 0;
  std::size_t closed_count = 0;
  std::atomic<bool> unresponsive_seen{false};
  bool disconnected = false;
  std::string close_error;
  std::shared_ptr<Frame const> last_frame;
};

inline std::optional<WriteReport> runner_write(DeviceRunner &runner, RunnerRecorder &recorder, Values changes,
                                               std::chrono::milliseconds limit = 30s) {
  std::optional<Result<WriteReport>> done;
  runner.write(std::move(changes), [&](Result<WriteReport> result) {
    {
      std::scoped_lock const lock{recorder.mutex};
      done = std::move(result);
    }
    recorder.cv.notify_all();
  });
  if(!recorder.wait_for([&] { return done.has_value(); }, limit) || !done->has_value()) {
    return std::nullopt;
  }
  return **done;
}

class RestoreOnExit {
public:
  RestoreOnExit(Device &device, Values values) : device(device), values(std::move(values)) {}
  ~RestoreOnExit() {
    BenchSink quiet;
    std::ignore = device.write(values, quiet);
  }
  RestoreOnExit(RestoreOnExit const &) = delete;
  RestoreOnExit &operator=(RestoreOnExit const &) = delete;
  RestoreOnExit(RestoreOnExit &&) = delete;
  RestoreOnExit &operator=(RestoreOnExit &&) = delete;

private:
  Device &device;
  Values values;
};

// The samples, the flagged blocks and where x ended; ends the acquire after a time.
class CountSink final : public Sink {
public:
  explicit CountSink(std::chrono::milliseconds duration) : end(std::chrono::steady_clock::now() + duration) {}
  void report([[maybe_unused]] double fraction, [[maybe_unused]] std::string_view note) override {}
  void busy_until([[maybe_unused]] SteadyTime until, [[maybe_unused]] std::string_view note) override {}
  void not_busy() override {}
  [[nodiscard]] StopReason stop_requested() const override { return std::chrono::steady_clock::now() >= end ? StopReason::pause : StopReason::none; }
  void frame(Frame frame) override { add(frame); }
  void changed([[maybe_unused]] Values values, [[maybe_unused]] std::uint64_t sequence) override {}
  void schema_changed() override {}

  void add(Frame const &frame) {
    auto const &grid = std::get<Grid>(frame.x.points);
    if(blocks == 0) {
      first_start = grid.start;
      first_time = std::chrono::steady_clock::now();
    }
    ++blocks;
    samples += grid.count;
    gaps += frame.gap ? 1 : 0;
    overloads += frame.overload ? 1 : 0;
    last_stop = grid.stop;
    last_time = std::chrono::steady_clock::now();
    first_block_gap = blocks == 1 ? frame.gap : first_block_gap;
  }
  [[nodiscard]] double rate() const {
    double const seconds = std::chrono::duration<double>(last_time - first_time).count();
    return seconds > 0 ? static_cast<double>(samples - first_samples()) / seconds : 0.0;
  }

  std::uint64_t blocks = 0;
  std::uint64_t samples = 0;
  std::uint64_t gaps = 0;
  std::uint64_t overloads = 0;
  bool first_block_gap = false;
  double first_start = 0;
  double last_stop = 0;

private:
  [[nodiscard]] std::uint64_t first_samples() const { return blocks > 0 ? samples / blocks : 0; } // the first block's, all alike
  std::chrono::steady_clock::time_point end;
  std::chrono::steady_clock::time_point first_time;
  std::chrono::steady_clock::time_point last_time;
};

class IqRecorder final : public RunnerRecorder {
public:
  void frame(std::shared_ptr<Frame const> frame) override {
    {
      std::scoped_lock const lock{mutex};
      counts.add(*frame);
    }
    RunnerRecorder::frame(std::move(frame));
  }
  CountSink snapshot() {
    std::scoped_lock const lock{mutex};
    return counts;
  }
  CountSink counts{0ms};
};

inline std::vector<Frame> dpx_set(Device &device, BenchSink &sink, std::uint64_t min_sequence) {
  auto const have = sink.frames().size();
  auto const end = std::chrono::steady_clock::now() + 30s;
  std::vector<Frame> set;
  sink.script([&] {
    set.clear();
    for(auto const *stream : {"spectrum", "persistence", "spectrogram"}) {
      auto frames = sink.frames();
      for(auto &frame : frames | std::views::drop(have) | std::views::reverse) {
        if(frame.stream == stream && frame.settings_sequence >= min_sequence) {
          set.push_back(std::move(frame));
          break;
        }
      }
    }
    return set.size() == 3 || std::chrono::steady_clock::now() > end ? StopReason::pause : StopReason::none;
  });
  auto const result = device.acquire(sink);
  EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message);
  sink.script({});
  return set;
}

inline Values current_values(Device &device, std::vector<Id> const &ids) {
  BenchSink quiet;
  auto const read = device.read(ids, quiet);
  return read.has_value() ? *read : Values{};
}

} // namespace rsa_hw

#endif
