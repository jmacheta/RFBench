#ifndef RFBENCH_CONFORMANCE_SESSION_HPP
#define RFBENCH_CONFORMANCE_SESSION_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/conformance/suite.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/test_support/fuzz_device.hpp"

namespace rfbench::conformance {

using SteadyTime = std::chrono::steady_clock::time_point;

/** A stop is requested from the callback that reached its point, on the device's thread. */
class Probe final : public device::Sink {
public:
  /** Fires on the frame_count-th frame, or on the first progress report when on_report. */
  struct Arm {
    device::StopReason reason = device::StopReason::idle;
    std::size_t frame_count = 1;
    bool on_report = false;
  };

  void report(double fraction, std::string_view note) override;
  void busy_until(SteadyTime expected_end, std::string_view note) override;
  void not_busy() override;
  /** close once the first frame or report is overdue. */
  [[nodiscard]] device::StopReason stop_requested() const override;
  void frame(device::Frame frame) override;
  void changed(device::Values values, std::uint64_t settings_sequence) override;
  void schema_changed() override;

  /** `first_limit`: the wait for the first frame, or the first report when first_is_report; zero for no limit. */
  void begin(std::chrono::milliseconds first_limit, bool first_is_report, std::optional<Arm> arm = std::nullopt);

  [[nodiscard]] bool timed_out() const { return overdue; }
  [[nodiscard]] std::optional<SteadyTime> requested_at() const { return stop_at; }

  std::vector<device::Frame> frames;
  std::size_t reports = 0;
  std::vector<std::pair<device::Values, std::uint64_t>> changes;

private:
  void fire(device::StopReason reason);

  device::StopReason fired = device::StopReason::none;
  std::optional<Arm> armed;
  bool wait_for_report = false;
  std::chrono::milliseconds first_wait{0};
  SteadyTime started_at{};
  mutable bool overdue = false;
  std::optional<SteadyTime> stop_at;
};

/** Every call turns an exception the device lets out into a failed check and a device_error. */
class Session {
public:
  /** The fixture outlives the session. `mode` needs a fixture with an `open_mode`. */
  Session(Fixture const &fixture, Check check, std::string const &mode = {});

  [[nodiscard]] bool opened() const { return instance != nullptr; }
  void close() { instance.reset(); }

  /** empty when the fixture has no command log */
  [[nodiscard]] std::vector<std::string> sent() const;
  [[nodiscard]] bool has_log() const { return static_cast<bool>(target->sent); }
  [[nodiscard]] Fixture const &fixture() const { return *target; }

  /** an empty one when the device is not open */
  device::Schema schema();
  /** empty ids: every readable parameter */
  device::Result<device::Values> read(std::vector<device::Id> const &ids);
  /** The settings sequence it reports becomes the latest one. */
  device::Result<device::WriteReport> write(device::Values const &changes);
  /** `first_limit`: the wait for the first progress report, zero for no limit. */
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments,
                                     std::chrono::milliseconds first_limit = std::chrono::milliseconds{0},
                                     std::optional<Probe::Arm> arm = std::nullopt);
  /** `first_limit`: the wait for the first frame, zero for no limit. */
  device::Result<void> acquire(std::chrono::milliseconds first_limit, std::optional<Probe::Arm> arm = std::nullopt);

  Probe probe;
  std::uint64_t latest_sequence = 1; // the latest the session has seen

private:
  Fixture const *target;
  test_support::QuietHost host;
  std::unique_ptr<device::Device> instance;
};

} // namespace rfbench::conformance

#endif
