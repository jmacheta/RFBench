#ifndef RFBENCH_CONFORMANCE_SESSION_HPP
#define RFBENCH_CONFORMANCE_SESSION_HPP

// The state one check drives its device with: the probe that is the device's Progress and Sink, and the session that
// makes the device calls, turns their exceptions into failures and keeps the settings sequence the checks compare with.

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

/**
 * The Progress and Sink of the device calls. A stop is requested from the callback that reached its point (the n-th frame
 * or the first progress report), on the device's thread, and the time of the request is kept for the stop limit.
 */
class Probe final : public device::Sink {
public:
  /** A stop armed for one call: it fires on the frame_count-th frame, or on the first progress report when on_report. */
  struct Arm {
    device::StopReason reason = device::StopReason::idle;
    std::size_t frame_count = 1;
    bool on_report = false;
  };

  /** Counts the progress report; an armed stop on a report fires here. */
  void report(double fraction, std::string_view note) override;
  /** Ignored: the probe does not time busy states. */
  void busy_until(SteadyTime expected_end, std::string_view note) override;
  /** Ignored, see busy_until. */
  void not_busy() override;
  /** @return the fired stop, or close once the first frame or report is overdue, else none */
  [[nodiscard]] device::StopReason stop_requested() const override;
  /** Stores the frame; an armed stop fires on the frame that reaches its count. */
  void frame(device::Frame frame) override;
  /** Stores the changed values with their settings sequence. */
  void changed(device::Values values, std::uint64_t settings_sequence) override;
  /** Ignored: the checks read the schema again where they need it. */
  void schema_changed() override;

  /**
   * Starts one device call: clears the counts, the stop and the timeout, then arms the stop of the call.
   *
   * @param first_limit how long the call may wait for its first frame (or report); zero for no limit
   * @param first_is_report true when the wait is for a progress report (a cancel), false for a frame
   * @param arm the stop the call fires, if any
   */
  void begin(std::chrono::milliseconds first_limit, bool first_is_report, std::optional<Arm> arm = std::nullopt);

  /** @return true when the first frame or report was overdue and the probe asked the device to close */
  [[nodiscard]] bool timed_out() const { return overdue; }
  /** @return the time the stop was requested, empty when none was */
  [[nodiscard]] std::optional<SteadyTime> requested_at() const { return stop_at; }

  std::vector<device::Frame> frames;                             ///< the frames of the call
  std::size_t reports = 0;                                       ///< the progress reports of the call
  std::vector<std::pair<device::Values, std::uint64_t>> changes; ///< the values the device changed by itself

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

/**
 * One device of a check: opened by the fixture for the check, with the probe as its Progress and Sink. Every call catches
 * an exception the device lets out and turns it into a failed check and a device_error.
 */
class Session {
public:
  /**
   * Opens the device of the check.
   *
   * @param fixture the offline device; the fixture outlives the session
   * @param check the check the device is opened for
   * @param mode when set, a fixture with an `open_mode` opens the device in this mode
   */
  Session(Fixture const &fixture, Check check, std::string const &mode = {});

  /** @return true when the device opened */
  [[nodiscard]] bool opened() const { return instance != nullptr; }
  /** Ends the session now: the device closes, as its destructor does. */
  void close() { instance.reset(); }

  /** @return the fixture's command log, empty when the fixture has none */
  [[nodiscard]] std::vector<std::string> sent() const;
  /** @return true when the fixture has a command log */
  [[nodiscard]] bool has_log() const { return static_cast<bool>(target->sent); }
  /** @return the fixture the session drives */
  [[nodiscard]] Fixture const &fixture() const { return *target; }

  /** @return the schema of the device, or an empty one when it is not open */
  device::Schema schema();
  /** @return the read of ids (empty: every readable parameter) */
  device::Result<device::Values> read(std::vector<device::Id> const &ids);
  /** @return the write; the settings sequence it reports becomes the latest one the session knows */
  device::Result<device::WriteReport> write(device::Values const &changes);
  /**
   * Runs an action with the probe.
   *
   * @param action the action's id
   * @param arguments its arguments
   * @param first_limit how long the run may wait for its first progress report, zero for no limit
   * @param arm the stop the run fires, if any
   * @return the action's results
   */
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments,
                                     std::chrono::milliseconds first_limit = std::chrono::milliseconds{0},
                                     std::optional<Probe::Arm> arm = std::nullopt);
  /**
   * Acquires with the probe.
   *
   * @param first_limit how long the call may wait for its first frame, zero for no limit
   * @param arm the stop the call fires, if any
   * @return the acquire result; the settings sequences of the changes it reports update latest_sequence
   */
  device::Result<void> acquire(std::chrono::milliseconds first_limit, std::optional<Probe::Arm> arm = std::nullopt);

  Probe probe;                       ///< the Progress and Sink of every call
  std::uint64_t latest_sequence = 1; ///< the settings sequence the session has seen

private:
  Fixture const *target;
  test_support::FuzzHost host;
  std::unique_ptr<device::Device> instance;
};

} // namespace rfbench::conformance

#endif
