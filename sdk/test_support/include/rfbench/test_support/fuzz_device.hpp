// The host, the progress and the sink of the device fuzz targets.
#ifndef RFBENCH_TEST_SUPPORT_FUZZ_DEVICE_HPP
#define RFBENCH_TEST_SUPPORT_FUZZ_DEVICE_HPP

#include "rfbench/device/device.hpp"
#include "rfbench/test_support/fuzz_reach.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace rfbench::test_support {

/** A host that keeps no log and has no data directory. */
class FuzzHost final : public device::Host {
public:
  void log(device::Level, std::string) override {}

  /**
   * @return a path that does not exist, so nothing is read from or written to the disk
   */
  [[nodiscard]] std::filesystem::path data_directory() const override { return "rfbench-fuzz-no-data-directory"; }
};

/**
 * The sink of one fuzzed call sequence: the device stops an acquire after its first frame (idle), and every call ends
 * with a close once the budget is spent, so that no input waits long.
 */
class FuzzSink final : public device::Sink {
public:
  /**
   * @param budget how long the sequence may run before every call is told to close
   */
  explicit FuzzSink(std::chrono::steady_clock::duration budget) : deadline{std::chrono::steady_clock::now() + (budget * fuzz_reach.patience.load())} {
    ++fuzz_reach.runs;
  }

  void report(double, std::string_view) override {}
  void busy_until(std::chrono::steady_clock::time_point, std::string_view) override {}
  void not_busy() override {}

  /**
   * @return idle after a frame, close after the budget, else none
   */
  [[nodiscard]] device::StopReason stop_requested() const override {
    if(frames > 0) {
      return device::StopReason::idle;
    }
    return std::chrono::steady_clock::now() >= deadline ? device::StopReason::close : device::StopReason::none;
  }

  void frame(device::Frame) override {
    ++frames;
    ++fuzz_reach.frames;
  }
  void changed(device::Values, std::uint64_t) override {}
  void schema_changed() override {}

private:
  std::chrono::steady_clock::time_point deadline;
  int frames = 0;
};

} // namespace rfbench::test_support

#endif
