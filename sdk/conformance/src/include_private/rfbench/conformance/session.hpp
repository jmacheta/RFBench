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
  /** What an acquire or a run is first expected to give. */
  enum class First : std::uint8_t { frame, report };

  void report(double fraction, std::string_view note) override;
  void busy_until(SteadyTime expected_end, std::string_view note) override;
  void not_busy() override;
  /** close once the first frame or report is overdue. */
  [[nodiscard]] device::StopReason stop_requested() const override;
  void frame(device::Frame frame) override;
  void changed(device::Values values, std::uint64_t settings_sequence) override;
  void schema_changed() override;

  /**
   * `first_limit`: the wait for the first frame or report, zero for no limit. `at_first`: the stop requested once it came, none
   * for no stop.
   */
  void begin(First expected_first, std::chrono::milliseconds first_limit, device::StopReason at_first);

  [[nodiscard]] bool timed_out() const { return overdue; }
  [[nodiscard]] std::optional<SteadyTime> requested_at() const { return stop_at; }
  /** The longest time between two stop_requested() calls, from begin to end. */
  [[nodiscard]] std::chrono::steady_clock::duration longest_unasked() const { return longest; }
  /** The call returned: the time since the last stop_requested() counts too. */
  void end() { asked(); }

  std::vector<device::Frame> frames;
  std::size_t reports = 0;
  std::size_t schema_changes = 0;
  std::vector<std::pair<device::Values, std::uint64_t>> changes;

private:
  void fire(device::StopReason reason);
  void asked() const;

  device::StopReason fired = device::StopReason::none;
  device::StopReason armed = device::StopReason::none;
  First first = First::frame;
  std::chrono::milliseconds first_wait{0};
  SteadyTime started_at{};
  mutable bool overdue = false;
  mutable SteadyTime asked_at{};
  mutable std::chrono::steady_clock::duration longest{0};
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
                                     device::StopReason at_first = device::StopReason::none);
  /** `first_limit`: the wait for the first frame, zero for no limit. */
  device::Result<void> acquire(std::chrono::milliseconds first_limit, device::StopReason at_first = device::StopReason::none);

  Probe probe;
  std::uint64_t latest_sequence = 1; // the latest the session has seen

private:
  Fixture const *target;
  test_support::QuietHost host;
  std::unique_ptr<device::Device> instance;
};

} // namespace rfbench::conformance

#endif
