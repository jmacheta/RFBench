#ifndef RFBENCH_DEVICE_RUNNER_HPP
#define RFBENCH_DEVICE_RUNNER_HPP

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "rfbench/device/clock.hpp"
#include "rfbench/device/device.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/transport/contract.hpp"

// The DeviceRunner: one thread per open device, the only way the server calls a Device. Commands are queued and run in
// arrival order; results and events come back on the runner thread.

namespace rfbench::device {

// Names a queued or running call for cancel() and the progress event; 0 means "the acquire loop".
using OperationId = std::uint64_t;

// The watchdog's two spans: a heartbeat moves the expected end to at least now + heartbeat_span, and a call past
// expected_end + unresponsive_after is reported unresponsive. A test lowers both spans so that a call that runs long
// reports within milliseconds of real time.
struct WatchdogTiming {
  std::chrono::milliseconds heartbeat_span{30'000};
  std::chrono::milliseconds unresponsive_after{10'000};
};

// What the runner reports to its owner. Called on the runner thread, except unresponsive (the watchdog thread); must not
// block. Log messages go through Host::log, which the server implements.
// No call of it may throw: it would end the server through the runner's thread.
class RunnerEvents {
public:
  virtual ~RunnerEvents() = default;

  /**
   * Delivers the whole schema state; after open and after every schema change.
   *
   * @param schema the schema as the device has it now
   * @param values the values read with it
   * @param settings_sequence the sequence the values were read under
   */
  virtual void schema(Schema schema, Values values, std::uint64_t settings_sequence) = 0;

  /**
   * Delivers values that changed (Sink::changed, write side effects, the reads at start and watch).
   *
   * @param values the new values
   * @param settings_sequence the sequence they belong to
   */
  virtual void values(Values values, std::uint64_t settings_sequence) = 0;

  /**
   * Delivers one measured frame; the runner has filled in Frame::sequence.
   *
   * @param frame the frame, shared so that the owner can keep it past the callback
   */
  virtual void frame(std::shared_ptr<Frame const> frame) = 0;

  /** Says that an acquire call has begun; the owner times the frames it delivers against it. */
  virtual void acquire_started() {}

  /**
   * Reports the device's busy state exactly as the plugin said it.
   *
   * @param until when the device accepts commands again; nullopt: not busy
   * @param note the plugin's text
   */
  virtual void busy(std::optional<std::chrono::steady_clock::time_point> until, std::string note) = 0;

  /**
   * Reports that a call stayed silent past its expected end (the watchdog thread emits it).
   *
   * @param since the expected end the call passed; nullopt: the call returned or sent a heartbeat again
   */
  virtual void unresponsive(std::optional<std::chrono::steady_clock::time_point> since) = 0;

  /**
   * Reports how far a call has come.
   *
   * @param operation the run() id of the action; 0: the acquire loop
   * @param fraction 0..1, NaN when unknown
   * @param note a short text for the user
   */
  virtual void progress(OperationId operation, double fraction, std::string note) = 0;

  /**
   * The last event: the runner's device is closed. After an error the commands still queued wait for close(), which answers them as cancelled.
   *
   * @param reason why it closed; nullopt: closed on request
   */
  virtual void closed(std::optional<Error> reason) = 0;
};

// Owns one open Device and its thread; every call into the device comes from that thread. Calls return at once and
// their done callbacks run on the runner thread.
class DeviceRunner {
public:
  /**
   * Creates the runner and starts its thread: it calls schema() and read({}) and emits schema(...); a failure there emits
   * closed(error).
   *
   * @param library the module the device came from, kept alive for it; null for devices compiled into the caller (tests)
   * @param device the open device; the runner owns and destroys it
   * @param host where to log; the runner owns it and it outlives the device
   * @param events where to report; must outlive the runner
   * @param clock the time source for waits, busy states and the watchdog; must outlive the runner
   * @param watchdog the watchdog's two spans
   */
  DeviceRunner(std::shared_ptr<PluginLibrary> library, std::unique_ptr<Device> device, std::unique_ptr<Host> host, RunnerEvents &events,
               Clock const &clock, WatchdogTiming const &watchdog = {}) RFBENCH_PRE(device != nullptr && host != nullptr);

  /** Closes the runner (close()). */
  ~DeviceRunner();

  DeviceRunner(DeviceRunner const &) = delete;
  DeviceRunner &operator=(DeviceRunner const &) = delete;
  DeviceRunner(DeviceRunner &&) = delete;
  DeviceRunner &operator=(DeviceRunner &&) = delete;

  /**
   * Queues a read; done receives the values, on the runner thread.
   *
   * @param ids the values to read; empty: every readable parameter
   * @param done called with the result; must not block or throw
   */
  void read(std::vector<Id> ids, std::move_only_function<void(Result<Values>)> done);

  /**
   * Queues a write; on success the runner emits values (and schema first when the write changed it) before done.
   *
   * @param changes the values to set, in request order
   * @param done called with the report; must not block or throw
   */
  void write(Values changes, std::move_only_function<void(Result<WriteReport>)> done);

  /**
   * Queues an action.
   *
   * @param action the id of the action
   * @param arguments its argument values
   * @param done called with the results; must not block or throw
   *
   * @return the id for cancel() and the progress events
   */
  OperationId run(Id action, Values arguments, std::move_only_function<void(Result<Values>)> done);

  /**
   * Cancels a run: the running one gets StopReason::cancel, a queued one is completed as cancelled; other ids do nothing.
   *
   * @param operation the id run() returned
   */
  void cancel(OperationId operation);

  /** Raises the watch count; from 0 it queues a read({}) emitted as values(...) and then runs the acquire loop. */
  void watch();

  /** Lowers the watch count; at 0 the acquire loop is asked for StopReason::idle. */
  void unwatch();

  /**
   * Asks the running call to return, cancels queued commands and ends the thread. May be called again after it returned,
   * not concurrently and not on the runner thread. No command may be queued once it was called, except from a done callback.
   */
  void close();

private:
  class Impl;

  std::unique_ptr<Impl> impl;
};

} // namespace rfbench::device

#endif
