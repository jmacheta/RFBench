#ifndef RFBENCH_INSTRUMENT_CONTROL_HPP
#define RFBENCH_INSTRUMENT_CONTROL_HPP

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "rfbench/buffer_pool.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/instrument_lifecycle.hpp"
#include "rfbench/log.hpp"
#include "rfbench/result.hpp"
#include "rfbench/subscriber.hpp"

// The core of an open instrument: its control thread, the only thread that calls into the driver after construction, plus the request
// queue, the epoch and arbiter, the lifecycle, the watchdog and the safety limit. Requests from any thread queue and run in order; while
// anybody waits for results the thread round-robins the capability controllers in short slices and serves the queue between them.
//
// One controller per capability class and instance: the spectrum, IQ, waveform, power-sensor and s-parameters controllers stream results
// from the instrument's BufferPool to their Subscriber queues and waiting acquires, and the signal-source and device-settings controllers
// only queue their calls. A class is reached by instance through spectrum(), iq(), waveform(), power_sensor(), s_parameters(),
// signal_source() or device_settings(); the answer is nullptr when the instrument has no such instance.
//
// Results reach consumers only through Subscriber queues, which a controller fills without waiting for any reader: the control thread
// runs no consumer code. The done callbacks of queued requests run on the control thread, on the watchdog thread when a hang answers
// them, or on the thread that aborts, closes, takes or releases when that ends a request before it ran; a callback must not close the
// instrument from the control thread, and a close that reaches from the watchdog thread returns at once, without joining itself and
// without waiting for a close another thread runs (that one joins the watchdog).
//
// Every request that changes the instrument carries its client and the epoch of its submission, and the thread checks it against the
// arbiter before the driver: an old epoch or a client that may not configure fails with not_controller_status and does not call the driver.
//
// A take or release that changes control raises the epoch, fails the queued changes the arbiter no longer allows and switches every output
// off before any request of the new epoch runs; reads, acquires and the engine's own outputs_off need no control. A driver call that ends
// with the instrument having switched modes also switches every output off before any later call runs, unless the configure or set that
// switched asked to switch an output on at a guarded level and applied it — that output is what its requester wanted, a failed asked call
// verified nothing and gets the kill.
//
// Adding a capability class means writing its controller and naming it in the core: the registration table, a forward declaration and a
// typed accessor per instance (spectrum(), iq(), ...) — the control thread, the queue, the epoch, the lifecycle and the watchdog
// themselves do not change. A controller needs the class ID it serves, its host capability handle, lifecycle-gated queueing of the
// class's calls and, if it streams, one round() that takes a result from the driver, an active() gate on the class's and the instance's
// ACTIVE flags and a release_handles() for close. Work one class's call owes another (a device setting reads the signal source's level
// and reloads the spectrum's generation) goes through those core accessors, since the core is the one place that knows every class.
//
// A driver call that runs past ten times the timeout it carries moves the instrument to Hung: its control thread is abandoned and its
// driver instance leaked on purpose, every call then answers as if the device were gone, and close returns without waiting for the
// abandoned thread and without reaching the driver again (plan §2.6, review §3.6 pt 3). Hung is final for that instrument object: an
// Engine reopen answers WRONG_STATE on it, because opening the address again would call into the library that is stuck in the leaked
// call; clearing it takes a process restart, or the driver isolation of the plan's later step. The caller of the call that hung is
// answered too, as every other caller is: a late return of the driver finds the request already answered and changes nothing. A
// capability class or instance the instrument's mode leaves inactive is not polled and its driver stream is stopped: its subscribers
// are paused and its acquires fail at once with WRONG_MODE (review §3.6 pt 1).
//
// The instrument lives in the lifecycle states of plan §2.6; every user call meets the outcome the transition table of
// instrument_lifecycle.hpp gives for its (state, call) pair, and no call hangs or throws: a refused call answers at once, with WRONG_STATE
// in a closed or closing instrument and with DISCONNECTED once the device is gone. Engine is the one place that opens instruments (Opening,
// and with it IN_USE and BUSY for a held or busy address); close runs through Closing into Closed.

namespace rfbench {

// Who made a request, so that a client can abort its own: the API server passes its session's ID, the command line 0.
using ClientId = std::uint64_t;

// A control epoch: it grows with every takeover and release, and a queued change of an older one never reaches the driver.
using ControlEpoch = std::uint64_t;

template <class T> using Done = std::move_only_function<void(std::expected<T, Error>)>;

// The status of a request that the engine's safety limits refuse; it is the engine's own, and no driver returns it.
inline constexpr auto safety_limit_status = static_cast<RfbenchStatus>(1000);

// The status of a change the arbiter refuses, of an old epoch or from a client that is not the controller: RFBENCH_ERROR_IN_USE of plugin.h.
inline constexpr RfbenchStatus not_controller_status = RFBENCH_ERROR_IN_USE;

// Who may change an instrument, and since when: an implementation decides the policy, InstrumentControl holds the epoch and enforces it.
// The methods run on the thread that holds the lock of the instrument they arbitrate; the policy itself needs no synchronization.
class ControlArbiter {
public:
  ControlArbiter(ControlArbiter const &) = delete;
  ControlArbiter &operator=(ControlArbiter const &) = delete;
  ControlArbiter(ControlArbiter &&) = delete;
  ControlArbiter &operator=(ControlArbiter &&) = delete;
  virtual ~ControlArbiter() = default;

  /**
   * Asks for control of the instrument.
   *
   * @param client who asks
   * @param force take it from the current controller when there is one
   *
   * @return the epoch the requester must stamp its changes with, or RFBENCH_ERROR_IN_USE when someone else controls it and force is false
   */
  [[nodiscard]] virtual std::expected<ControlEpoch, Error> take(ClientId client, bool force) = 0;

  /**
   * Gives control back; only the controller's call has an effect.
   *
   * @param client who releases
   */
  virtual void release(ClientId client) = 0;

  /**
   * Tells whether a client may change the instrument now.
   *
   * @param client the client
   *
   * @return true when its changes may reach the driver
   */
  [[nodiscard]] virtual bool may_configure(ClientId client) const = 0;

  /**
   * Tells the current epoch; every change carries the epoch it was submitted in, and a takeover or release raises it.
   *
   * @return the epoch now
   */
  [[nodiscard]] virtual ControlEpoch epoch() const noexcept = 0;

protected:
  ControlArbiter() = default;
};

// The MVP policy: one controller per instrument, and any client may change an instrument that has no controller yet. A forced take and a
// release raise the epoch, a take of no controller and a re-take of the owner keep it.
class ExclusiveControl final : public ControlArbiter {
public:
  /**
   * Takes control, stealing it from another controller only with force.
   *
   * @param client who asks
   * @param force take it from the current controller when there is one
   *
   * @return the epoch now, or RFBENCH_ERROR_IN_USE
   */
  [[nodiscard]] std::expected<ControlEpoch, Error> take(ClientId client, bool force) override;

  /**
   * Releases control; the controller release raises the epoch, another client does nothing.
   *
   * @param client who releases
   */
  void release(ClientId client) override;

  /**
   * Tells whether a client may change the instrument.
   *
   * @param client the client
   *
   * @return true when no controller holds the instrument or when the client is it
   */
  [[nodiscard]] bool may_configure(ClientId client) const override;

  /**
   * Tells the current epoch.
   *
   * @return the epoch now
   */
  [[nodiscard]] ControlEpoch epoch() const noexcept override;

private:
  std::optional<ClientId> owner; // the controller, nothing when the instrument is unclaimed
  ControlEpoch current_epoch = 0;
};

// The maximum output level of an instrument until an operator sets another one.
inline constexpr double default_max_output_level_dbm = -10.0;

// The client of the requests that the engine makes itself.
inline constexpr ClientId engine_client = ~ClientId{0};

// The byte budget of the BufferPool of one instrument: tens of full-size traces, so that slow consumers do not starve the producer.
inline constexpr std::size_t default_buffer_pool_bytes = 16U << 20U;

// The time a driver call that carries no timeout of its own gives the driver; a call that runs past ten times its budget, with the
// watchdog floor below, moves the instrument to Hung.
inline constexpr std::chrono::nanoseconds default_call_budget = std::chrono::seconds{2};

// How long one controller holds the control thread before the queue is served again; a stream round gets this as its timeout.
inline constexpr std::chrono::nanoseconds acquire_slice = std::chrono::milliseconds{100};

// The pause after a failed acquire before a controller streams again.
inline constexpr std::chrono::milliseconds failed_round_pause{1000};

// The pause before a controller asks the exhausted pool again.
inline constexpr std::chrono::milliseconds pool_retry_pause{10};

// The samples one IQ stream block carries; a driver read returns as soon as fewer are there.
inline constexpr std::uint32_t default_iq_samples = 4096;

// A driver call is hung when it runs past this many times its budget.
inline constexpr double watchdog_factor = 10.0;

// The shortest limit a watchdog gives a call, whatever its budget says.
inline constexpr std::chrono::seconds watchdog_floor{1};

/**
 * The nanoseconds, on the steady clock, at which a driver call begun now with this budget is called hung: ten times the budget, with
 * a floor, so that a driver that keeps its timeout can never hang the engine.
 *
 * @param budget the timeout the call gives the driver
 *
 * @return the steady time point as nanoseconds since its epoch
 */
[[nodiscard]] inline std::int64_t watchdog_deadline(std::chrono::nanoseconds budget) {
  auto const tenfold = std::chrono::duration_cast<std::chrono::nanoseconds>(budget * watchdog_factor);
  auto const limit = std::max(tenfold, std::chrono::nanoseconds{watchdog_floor});
  return (std::chrono::steady_clock::now().time_since_epoch() + limit).count();
}

// The fixed safety rules of plan §2.4 in one place, shared by a source configure and a device setting: a level above the limit — NaN
// included — is refused, an output may switch on only at a level the engine can read and that is within the limit, and applied state over
// the limit switches the outputs off. A device setting carries no level of its own: the level the engine knows is the signal source.
// The methods run on the control thread, where nothing else can change the instrument between a check and a call.
class SafetyPolicy {
public:
  /**
   * Makes the policy of an instrument maximum output level, read fresh in every check.
   *
   * @param max_level_dbm the limit
   */
  explicit SafetyPolicy(std::atomic<double> const &max_level_dbm) noexcept : max{max_level_dbm} {}

  /**
   * Tells the limit.
   *
   * @return the maximum output level in dBm
   */
  [[nodiscard]] double limit() const noexcept { return max; }

  /**
   * Refuses a requested level above the limit.
   *
   * @param level_dbm the requested level
   * @param field the fields bit to report with the refusal, 0 for a device setting
   * @param what the thing the level belongs to, for the message
   *
   * @return the refusal, or nothing when the level is allowed; NaN is refused too
   */
  [[nodiscard]] std::optional<Error> requested_level(double level_dbm, std::uint64_t field, std::string_view what) const;

  /**
   * Refuses switching an output on at a level that cannot be read or is above the limit.
   *
   * @param level the instrument output level now, or why it cannot be read
   * @param field the fields bit to report with the refusal, 0 for a device setting
   * @param what the output being switched, for the message
   *
   * @return the refusal, or nothing when the output may switch on
   */
  [[nodiscard]] std::optional<Error> switch_on_level(std::expected<double, Error> const &level, std::uint64_t field, std::string_view what) const;

  /**
   * Tells whether an applied level exceeds the limit.
   *
   * @param level_dbm the level as the device has it now
   *
   * @return true when it is above the limit or unknown (NaN)
   */
  [[nodiscard]] bool applied_exceeds(double level_dbm) const noexcept { return !(level_dbm <= max); }

private:
  std::atomic<double> const &max;
};

class InstrumentControl;
class CapabilityController;
class StreamingController;
class SpectrumController;
class IqController;
class WaveformController;
class PowerSensorController;
class SParametersController;
class SignalSourceController;
class DeviceSettingsController;

// One capability instance of an open instrument: it queues the class requests through the core control thread, checks them against the
// lifecycle and the epoch in front of the driver, and reaches the core services (the driver-call wrapper, the pool, the safety limit)
// through the forwarders below. A controller lives as long as the core does, also after close, so that a refused call still answers with
// the state error of the transition table.
class CapabilityController {
public:
  CapabilityController(CapabilityController const &) = delete;
  CapabilityController &operator=(CapabilityController const &) = delete;
  CapabilityController(CapabilityController &&) = delete;
  CapabilityController &operator=(CapabilityController &&) = delete;
  virtual ~CapabilityController() = default;

  /**
   * Tells the capability class ID the controller serves.
   *
   * @return "spectrum.v1" or the like
   */
  [[nodiscard]] std::string_view capability() const noexcept;

  /**
   * Tells the instance number within the class.
   *
   * @return the index
   */
  [[nodiscard]] std::uint32_t index() const noexcept;

protected:
  /**
   * Makes the controller of one capability instance.
   *
   * @param owner the instrument core whose thread runs this controller
   * @param class_id the capability class ID it serves
   * @param index the instance number within the class
   */
  CapabilityController(InstrumentControl &owner, std::string_view class_id, std::uint32_t index);

  // The core services, reached through the forwarders; they run on the control thread unless noted.
  /**
   * Calls the driver through the core wrapper: the watchdog measures the call, abort can end it, and its DISCONNECTED
   * answer and mode changes update the instrument.
   *
   * @tparam Call a callable returning a std::expected
   * @param call the driver call
   * @param during the lifecycle state to report while the call runs
   * @param budget the timeout the call gives the driver
   *
   * @return the call result
   */
  template <class Call>
  [[nodiscard]] auto call_driver(Call &&call, LifecycleState during = LifecycleState::busy, std::chrono::nanoseconds budget = default_call_budget)
      -> decltype(call());

  /**
   * Queues a class request on the core thread, or answers the lifecycle refusal at once.
   *
   * @tparam T the value the caller gets
   * @tparam Run the callable the control thread runs
   * @param client who asks
   * @param call the lifecycle kind of this request, for the transition table
   * @param needs_control true for a request that changes the instrument; submit stamps it with the epoch of its submission
   * @param done gets the result
   * @param run runs on the control thread and returns the result
   */
  template <class T, class Run> void queue_job(ClientId client, LifecycleCall call, bool needs_control, Done<T> done, Run run);

  /**
   * The refusal the transition table gives for a call in the instrument current state, for calls that answer without queueing.
   *
   * @param call the lifecycle kind of the request
   *
   * @return the error, or nothing when the table allows the call
   */
  [[nodiscard]] std::optional<Error> refusal_for(LifecycleCall call) const;

  /**
   * Whether the instrument mode leaves this class active; unknown yet counts as active.
   *
   * @return true when results and settings of this class may be asked for
   */
  [[nodiscard]] bool class_active() const;

  /**
   * Gives the driver call running inside the caller's wrapped call more watchdog room: a stream round carries driver calls outside its
   * acquire slice (a start, a settings read, a second acquire), and each gets the budget of what it does, so that no healthy path can
   * trip the watchdog. Only the control thread, inside a wrapped call, may call it.
   *
   * @param budget the timeout the extra call gives the driver
   */
  void extend_watchdog(std::chrono::nanoseconds budget);

  /**
   * Whether the instrument mode leaves a class active; unknown yet counts as active.
   *
   * @param class_id the capability class ID
   *
   * @return true when the mode includes the class
   */
  [[nodiscard]] bool class_active(std::string_view class_id) const;

  /**
   * The instrument BufferPool, shared by the streaming classes.
   *
   * @return the pool
   */
  [[nodiscard]] BufferPool &pool() noexcept;

  /**
   * The safety rules of the instrument maximum output level.
   *
   * @return the policy
   */
  [[nodiscard]] SafetyPolicy safety() const noexcept;

  /**
   * Notes, from the control thread just before a driver call, that that call asks to switch an output on; a mode switch inside it then
   * keeps the output instead of switching every output off.
   */
  void note_output_requested() noexcept;

  /**
   * Switches every output of the instrument off, as the safety rules demand after an applied state above the limit.
   *
   * @return nothing, or why the driver failed
   */
  [[nodiscard]] std::expected<void, Error> switch_outputs_off();

  /**
   * Switches every output of the instrument off from inside a round, which already runs in the driver-call wrapper that nesting
   * another call would confuse; the host call is direct.
   *
   * @return nothing, or why the driver failed
   */
  [[nodiscard]] std::expected<void, Error> switch_outputs_off_in_round();

  /**
   * The instrument's address, for log lines; empty once close took the instrument back.
   *
   * @return the address
   */
  [[nodiscard]] std::string address() const;

  InstrumentControl &core;
  std::string class_name;
  std::uint32_t instance;
  bool instance_active = true; // this instance's RFBENCH_CAPABILITY_ACTIVE flag, as the driver's capability listing says; the core
                               // refreshes it at open and after every mode switch, under the core mutex

private:
  // The core thread and close call these; a class answers them for its instance.
  friend class InstrumentControl;

  /** Tells whether this controller streams results; the scheduler uses it to pick the streaming classes. */
  [[nodiscard]] virtual bool streaming() const noexcept { return false; }

  /** Gives back the capability handle; the controller answers by lifecycle state alone from then on. */
  virtual void release_handles() noexcept = 0;

  /** Stops a running stream of this instance before close reaches the driver no more; the control thread has ended. */
  virtual void stop_stream() noexcept {}

  /** Tells whether this instance has a driver stream running that nothing polls; the control thread reads it, under the core mutex. */
  [[nodiscard]] virtual bool stream_running() const noexcept { return false; }

  /** Stops a driver stream the instrument's mode left unpolled, on the control thread through the driver-call wrapper. */
  virtual void pause_stream() {}

  /** Reads what the instance needs at open, on the control thread while it is Opening; the default reads nothing. */
  virtual void load_at_open() {}
};

// The base of the capability classes that stream results: it owns their subscriber queues, their waiting acquires and their retry and
// gap state, and delivers what the class round() takes from the driver. The core scheduler asks each whether it wants to stream and gives
// it one round at a time, round-robin across the classes; a class adds only round(), active() and release_handles().
class StreamingController : public CapabilityController {
public:
  /**
   * Adds a result queue to this capability instance: while there is one, the control thread streams this instance and every queue gets
   * every result. The producer publishes without waiting for the reader; see Subscriber. Letting go of the returned pointer ends the
   * subscription: the queue and the blocks of the results it holds go with it.
   *
   * A subscriber of a class the mode leaves inactive simply receives nothing until the mode makes it active again: it is paused, not
   * polled.
   *
   * @param policy the queue policy, latest or lossless
   * @param capacity the results the lossless queue holds before its oldest drops out
   *
   * @return the subscriber, or nullptr when the lifecycle refuses the call or a close came between
   */
  [[nodiscard]] std::shared_ptr<Subscriber> add_subscriber(Subscriber::Policy policy, std::size_t capacity = 1);

  /**
   * Removes a result queue; results already in it stay for its reader, and a round that was delivering when the removal came can still
   * hand it one last result.
   *
   * @param subscriber the queue what add_subscriber returned
   */
  void remove_subscriber(std::shared_ptr<Subscriber> const &subscriber);

  /**
   * Asks for the next result of this capability instance: the next of the running stream, or a round of its own. The acquire of an
   * inactive class fails at once with WRONG_MODE; it is not polled.
   *
   * @param client who asks
   * @param timeout how long to wait; when it passes, done gets RFBENCH_ERROR_TIMEOUT and the stream goes on
   * @param done gets the result, the state refusal (WRONG_STATE or DISCONNECTED) when the lifecycle refuses the call, or the error
   */
  void acquire(ClientId client, std::chrono::nanoseconds timeout, Done<std::shared_ptr<Result const>> done);

protected:
  using CapabilityController::CapabilityController;

  /**
   * Takes one result from the driver on the control thread, inside the core driver-call wrapper, so the watchdog measures the whole
   * round and abort reaches it. Its host calls are direct: nothing nests another driver-call wrapper.
   *
   * @return the result, or why the driver failed; a RFBENCH_ERROR_TIMEOUT means this round passes without a result — a slice that did
   *         not finish, a pool without a free block, a stale-generation drop — and fails nobody
   */
  virtual std::expected<Result, Error> round() = 0;

  /**
   * Whether the scheduler must wrap a driver call of its own around this instance's start: a driver whose round starts something
   * long-running (a spectrum sweep) gets a call's budget for the start that way, and the round keeps its slice's watchdog floor.
   *
   * @return true when start_sweep must run before the next round
   */
  [[nodiscard]] virtual bool start_pending() const noexcept { return false; }

  /**
   * Starts what the next round needs, run by the scheduler in a driver-call wrapper of its own, on the control thread.
   *
   * @return nothing, or why the driver failed
   */
  [[nodiscard]] virtual std::expected<void, Error> start_sweep() { return {}; }

  /**
   * Whether the instrument mode leaves this class active; the scheduler pauses an inactive class instead of polling it.
   *
   * @return true when the instance may stream now
   */
  [[nodiscard]] virtual bool active() const = 0;

  // The class queue state, guarded by the core mutex and read by its scheduler.
  struct Waiter {
    ClientId client;
    std::chrono::steady_clock::time_point deadline;
    Done<std::shared_ptr<Result const>> done;
  };

  std::vector<std::weak_ptr<Subscriber>> queues;    // the result queues that get every streamed result; a dropped queue disappears from here
  std::vector<Waiter> waiters;                      // the acquires waiting for the next result
  std::chrono::steady_clock::time_point retry_time; // control thread only: when to stream again after a failed round
  bool gap_pending = false;                         // control thread only: a result dropped for a full pool, told with the next one

  /**
   * Closes a result the round took, marks it with a pending GAP, and hands it to every waiting acquire and live queue; the callbacks run
   * off the core lock. The control thread calls it.
   *
   * @param result the result, whose block the pool gave to it
   */
  void deliver(Result &&result);

  /**
   * Fails every waiting acquire with the error; the callbacks run off the core lock. The control thread calls it.
   *
   * @param error why there will be no result for them
   */
  void fail_waiters(Error error);

private:
  // The core scheduler and the abort, close and hang paths call these; the mutex is held unless noted.
  friend class InstrumentControl;

  [[nodiscard]] bool streaming() const noexcept override { return true; }

  /** Whether the class may stream now: active and the device reachable. */
  [[nodiscard]] bool can_stream() const;

  /** Whether anybody waits for a result of this instance: an acquire or a live queue. */
  [[nodiscard]] bool wanted() const;

  /** Forgets the queues a consumer released, so that a released subscription stops the streaming it started. */
  void purge_queues();

  /** Whether at least one result queue of this instance is still held by a consumer. */
  [[nodiscard]] bool has_live_queues() const;

  /**
   * Whether the scheduler would get anything done for this instance if it ran now: a round it may take, or a waiter whose answer is due
   * (its timeout passed, or the mode or the device says it will get no result). A stream in its retry pause wants nothing until the
   * pause ends, so this is what the scheduler waits on instead of spinning through it.
   *
   * @param now the scheduler moment
   *
   * @return true when there is work for this instance now
   */
  [[nodiscard]] bool needs_attention(std::chrono::steady_clock::time_point now) const;

  /**
   * Takes the waiters this turn must answer: all of them when the instance cannot stream (with WRONG_MODE or DISCONNECTED), the expired
   * ones otherwise (with TIMEOUT).
   *
   * @param now the scheduler moment
   *
   * @return the error they all get and their callbacks, or nothing when none is due
   */
  [[nodiscard]] std::optional<std::pair<Error, std::vector<Waiter>>> take_failed(std::chrono::steady_clock::time_point now);

  /** Takes every waiting acquire, to fail it as the abort, close or hang path asks. */
  [[nodiscard]] std::vector<Waiter> take_all_waiters();

  /** Takes the waiting acquires of one client, for a client abort. */
  [[nodiscard]] std::vector<Waiter> take_waiters(ClientId client);

  /**
   * The moment this instance must be looked at again: the earliest waiter deadline, and the retry time when it wants to stream.
   *
   * @param now the scheduler moment
   *
   * @return the wake time, or nothing when it sleeps on the condition alone
   */
  [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> next_wake(std::chrono::steady_clock::time_point now) const;

  /** Runs one round of this class on the control thread, with the core lock released, and delivers or fails. */
  void tick();
};

// spectrum.v1: the trace sweep. The controller applies the engine's trace modes (max hold, min hold, average) to the traces of every
// instrument, so that the drivers deliver clear write only; a mode restarts with a change of mode or count and with the settings
// generation of the traces. An instance the engine derives from an IQ stream is gated by iq.v1's ACTIVE flag instead of spectrum.v1's,
// and a mode switch that leaves it unpolled stops the IQ stream its acquire started. A native driver that declares a start of its own
// gets it in a wrapped call, with a call's budget, before the first round after open, a configure or a settings read.
class SpectrumController final : public StreamingController {
public:
  /**
   * Makes the controller of one spectrum instance.
   *
   * @param owner the instrument core whose thread runs it
   * @param handle the capability, valid while the instrument is open
   * @param index the instance number within spectrum.v1
   * @param native false when the engine derived it from an IQ stream
   */
  SpectrumController(InstrumentControl &owner, Spectrum handle, std::uint32_t index, bool native);

  /**
   * Queues a read of the spectrum limits.
   *
   * @param client who asks
   * @param done gets the limits or the error
   */
  void limits(ClientId client, Done<SpectrumLimits> done);

  /**
   * Queues a read of the spectrum settings.
   *
   * @param client who asks
   * @param done gets the settings as the instrument has them, or the error
   */
  void settings(ClientId client, Done<RfbenchSpectrumSettings> done);

  /**
   * Queues a configure; it takes effect before the next trace of a running sweep. Only the controller may ask: a client that may not
   * configure, or a request overtaken by a takeover, fails with not_controller_status and does not reach the driver.
   *
   * @param client who asks
   * @param requested the settings, with the bits of the groups to change in fields
   * @param done gets the applied settings or the error
   */
  void configure(ClientId client, RfbenchSpectrumSettings const &requested, Done<RfbenchSpectrumSettings> done);

  /**
   * Queues a read-modify-write of the spectrum settings: one request that reads the settings as the instrument has them, hands them to
   * modify and applies what modify asks for, so that no other request runs between the read and the write. It needs control like a
   * configure. The engine has no read and write-back of its own; this is the API for changing a part of the settings.
   *
   * @param client who asks
   * @param modify sees the current settings and returns the settings to change, or nothing to change and return them as they are
   * @param done gets the applied settings or the error
   */
  void update_settings(ClientId client, std::move_only_function<std::optional<RfbenchSpectrumSettings>(RfbenchSpectrumSettings const &)> modify,
                       Done<RfbenchSpectrumSettings> done);

  /**
   * Notes the settings generation of applied settings, or reads them back when a call failed, which may have changed them.
   *
   * @param applied the result of a settings or configure call
   * @param during the lifecycle state the read-back reports, Opening when this is the read at open
   */
  void note_generation(std::expected<RfbenchSpectrumSettings, Error> const &applied, LifecycleState during = LifecycleState::busy);

  /** Reads the settings back on the control thread and notes their generation; a device setting may have restarted the sweep. */
  void reload_generation();

private:
  friend class InstrumentControl;
  friend class DeviceSettingsController;

  void release_handles() noexcept override { handle.reset(); }
  [[nodiscard]] bool active() const override;
  std::expected<Result, Error> round() override;
  void load_at_open() override;
  [[nodiscard]] bool stream_running() const noexcept override { return !native && derived_running; }
  void pause_stream() override;
  [[nodiscard]] bool start_pending() const noexcept override;
  [[nodiscard]] std::expected<void, Error> start_sweep() override;

  // The sweeps folded into one trace.
  struct Accumulator {
    std::vector<float> levels;
    std::uint32_t sweeps = 0; // folded in, at most the average count
  };

  static constexpr std::uint32_t default_average_count = 10;
  static constexpr std::uint32_t max_average_count = 1000;

  std::optional<Spectrum> handle;
  bool native;                                             // the driver's own spectrum, not the engine's derived one
  bool sweep_starting = true;                              // control thread only: a settings read or configure may have halted the native
                                                           // sweep, so the next round begins with the driver's start call of its own
  bool derived_running = false;                            // control thread only: a derived round may run the IQ stream its acquire
                                                           // started, until a mode switch pauses it
  std::uint64_t generation = 0;                            // control thread only: the settings generation of the last applied settings
  std::uint32_t last_trace_points = 0;                     // control thread only: the points of the last trace, the size of the next block
  RfbenchTraceMode trace_mode = RFBENCH_TRACE_CLEAR_WRITE; // control thread only, with the members below
  std::uint32_t average_count = default_average_count;
  std::uint64_t held_generation = 0; // the settings generation of the sweeps held
  Accumulator peaks;                 // the levels held or averaged
  Accumulator negatives;             // the same for the negative peaks

  /**
   * Adds the engine's trace modes to settings, as the instrument has them.
   *
   * @param applied settings read from the driver
   */
  void add_trace_mode(RfbenchSpectrumSettings &applied) const;

  /** Forgets the sweeps held. */
  void restart_hold();

  /**
   * Folds a sweep into the held levels per the trace mode, writing the held result back over the sweep.
   *
   * @param held the sweeps held
   * @param levels the points of the new sweep, changed to the held ones
   */
  void fold(Accumulator &held, std::span<float> levels) const;

  /**
   * Applies the trace mode to a trace the driver wrote and says what the instrument has.
   *
   * @param pooled the trace of the driver
   */
  void apply_trace_mode(PooledTrace &pooled);

  /**
   * Takes one acquire slice from a pool block: a trace the driver wrote into a block of the instrument's BufferPool. When the pool
   * cannot give a block, the trace is dropped, the gap is noted and the return says TIMEOUT; the thread never waits.
   *
   * @return the trace and its block, or why there is none
   */
  [[nodiscard]] std::expected<PooledTrace, Error> acquire_round();

  /**
   * Applies a configure on the control thread, the engine's trace mode included: the shared body of configure and of a read-modify-write.
   *
   * @param requested the settings, with the bits of the groups to change in fields
   *
   * @return the applied settings, or the error
   */
  [[nodiscard]] std::expected<RfbenchSpectrumSettings, Error> apply_spectrum(RfbenchSpectrumSettings const &requested);

  /**
   * Reads the spectrum settings on the control thread, asks modify what to change and applies it without giving the thread up, so that
   * nothing runs between the read and the write.
   *
   * @param modify sees the current settings and returns the settings to change, or nothing to change none
   *
   * @return the applied settings, or the error
   */
  [[nodiscard]] std::expected<RfbenchSpectrumSettings, Error>
  read_modify_write(std::move_only_function<std::optional<RfbenchSpectrumSettings>(RfbenchSpectrumSettings const &)> &modify);
};

// iq.v1: the sample stream. The controller starts the driver stream before the first block and stops it when the instrument closes;
// blocks come from the instrument's BufferPool and reach the subscribers like traces.
class IqController final : public StreamingController {
public:
  /**
   * Makes the controller of one IQ instance.
   *
   * @param owner the instrument core whose thread runs it
   * @param handle the capability, valid while the instrument is open
   * @param index the instance number within iq.v1
   */
  IqController(InstrumentControl &owner, Iq handle, std::uint32_t index);

  /**
   * Queues a read of the IQ limits.
   *
   * @param client who asks
   * @param done gets the limits or the error
   */
  void limits(ClientId client, Done<RfbenchIqLimits> done);

  /**
   * Queues a read of the IQ settings.
   *
   * @param client who asks
   * @param done gets the settings as the instrument has them, or the error
   */
  void settings(ClientId client, Done<RfbenchIqSettings> done);

  /**
   * Queues a configure of the IQ stream. It needs control like any change; the driver restarts a running stream itself and drops the
   * samples taken before the change.
   *
   * @param client who asks
   * @param requested the settings, with the bits of the groups to change in fields
   * @param done gets the applied settings or the error
   */
  void configure(ClientId client, RfbenchIqSettings const &requested, Done<RfbenchIqSettings> done);

private:
  friend class InstrumentControl;

  void release_handles() noexcept override { handle.reset(); }
  void stop_stream() noexcept override;
  [[nodiscard]] bool stream_running() const noexcept override { return started; }
  void pause_stream() override;
  [[nodiscard]] bool active() const override { return class_active() && instance_active; }
  std::expected<Result, Error> round() override;

  std::optional<Iq> handle;
  bool started = false;                             // control thread only: the driver stream runs
  std::uint64_t generation = 0;                     // control thread only: the settings generation blocks must carry to be current
  bool generation_known = false;                    // control thread only: the generation was read or applied
  std::uint32_t block_samples = default_iq_samples; // the samples one pool block is sized for, of CF32 single-channel
};

// waveform.v1: the triggered record stream. The controller sizes its pool blocks from the applied settings it caches, arms once per
// settings load when the trigger is a SINGLE, and reloads the cache when a record does not fit or the generation moved on.
class WaveformController final : public StreamingController {
public:
  /**
   * Makes the controller of one waveform instance.
   *
   * @param owner the instrument core whose thread runs it
   * @param handle the capability, valid while the instrument is open
   * @param index the instance number within waveform.v1
   */
  WaveformController(InstrumentControl &owner, Waveform handle, std::uint32_t index);

  /**
   * Queues a read of the waveform limits.
   *
   * @param client who asks
   * @param done gets the limits or the error
   */
  void limits(ClientId client, Done<RfbenchWaveformLimits> done);

  /**
   * Queues a read of the waveform settings.
   *
   * @param client who asks
   * @param done gets the settings as the instrument has them, or the error
   */
  void settings(ClientId client, Done<WaveformSettings> done);

  /**
   * Queues a configure of the waveform instance. It needs control like any change; a request that names the trigger restarts the arming.
   *
   * @param client who asks
   * @param requested the settings, with the bits of the groups to change in fields
   * @param done gets the applied settings or the error
   */
  void configure(ClientId client, RfbenchWaveformSettings const &requested, Done<WaveformSettings> done);

private:
  friend class InstrumentControl;

  void release_handles() noexcept override { handle.reset(); }
  [[nodiscard]] bool active() const override { return class_active() && instance_active; }
  std::expected<Result, Error> round() override;

  std::optional<Waveform> handle;
  std::optional<WaveformSettings> cached; // control thread only: the applied settings the next record is sized from
  std::size_t record_bytes = 0;           // control thread only: the block size the cached settings need
  bool armed = false;                     // control thread only: the SINGLE trigger was armed since the last settings load
  std::uint64_t generation = 0;           // control thread only: the settings generation of the cached settings
};

// power_sensor.v1: the reading stream. A reading carries no data block, so it skips the BufferPool; subscribers and acquires see it like
// any other result.
class PowerSensorController final : public StreamingController {
public:
  /**
   * Makes the controller of one power-sensor instance.
   *
   * @param owner the instrument core whose thread runs it
   * @param handle the capability, valid while the instrument is open
   * @param index the instance number within power_sensor.v1
   */
  PowerSensorController(InstrumentControl &owner, PowerSensor handle, std::uint32_t index);

  /**
   * Queues a read of the sensor limits.
   *
   * @param client who asks
   * @param done gets the limits or the error
   */
  void limits(ClientId client, Done<RfbenchPowerSensorLimits> done);

  /**
   * Queues a read of the sensor settings.
   *
   * @param client who asks
   * @param done gets the settings as the instrument has them, or the error
   */
  void settings(ClientId client, Done<RfbenchPowerSensorSettings> done);

  /**
   * Queues a configure of the sensor. It needs control like any change.
   *
   * @param client who asks
   * @param requested the settings, with the bits of the groups to change in fields
   * @param done gets the applied settings or the error
   */
  void configure(ClientId client, RfbenchPowerSensorSettings const &requested, Done<RfbenchPowerSensorSettings> done);

private:
  friend class InstrumentControl;

  void release_handles() noexcept override { handle.reset(); }
  [[nodiscard]] bool active() const override { return class_active() && instance_active; }
  std::expected<Result, Error> round() override;

  std::optional<PowerSensor> handle;
  std::uint64_t generation = 0;  // control thread only: the settings generation readings must carry to be current
  bool generation_known = false; // control thread only: the generation was read or applied
};

// s_parameters.v1: the sweep stream of a VNA, whose stimulus puts power on a connector while sweeps run. The controller holds the
// stimulus level to the engine's maximum output level like a source level: a configure that requests a level above it is refused before
// the driver, an applied level above it (or unreadable) switches every output off and fails the configure, and an acquire whose
// applied level is above it is refused the same way. Sweeps come from the instrument's BufferPool sized from the applied settings.
class SParametersController final : public StreamingController {
public:
  /**
   * Makes the controller of one s-parameters instance.
   *
   * @param owner the instrument core whose thread runs it
   * @param handle the capability, valid while the instrument is open
   * @param index the instance number within s_parameters.v1
   */
  SParametersController(InstrumentControl &owner, SParameters handle, std::uint32_t index);

  /**
   * Queues a read of the limits.
   *
   * @param client who asks
   * @param done gets the limits or the error
   */
  void limits(ClientId client, Done<RfbenchSParametersLimits> done);

  /**
   * Queues a read of the settings.
   *
   * @param client who asks
   * @param done gets the settings as the instrument has them, or the error
   */
  void settings(ClientId client, Done<RfbenchSParametersSettings> done);

  /**
   * Queues a configure under the maximum output level. It needs control like any change.
   *
   * @param client who asks
   * @param requested the settings, with the bits of the groups to change in fields
   * @param done gets the applied settings or the error
   */
  void configure(ClientId client, RfbenchSParametersSettings const &requested, Done<RfbenchSParametersSettings> done);

private:
  friend class InstrumentControl;

  void release_handles() noexcept override { handle.reset(); }
  [[nodiscard]] bool active() const override { return class_active() && instance_active; }
  std::expected<Result, Error> round() override;

  /**
   * Switches the outputs off after an applied stimulus level the policy refuses and makes the refusal; it runs inside a round or a job.
   *
   * @param level_dbm the applied level
   * @param in_round true inside a round, where the driver call is direct
   *
   * @return the refusal with safety_limit_status
   */
  [[nodiscard]] Error refuse_applied_level(double level_dbm, bool in_round);

  std::optional<SParameters> handle;
  std::optional<RfbenchSParametersSettings> cached; // control thread only: the applied settings the next sweep is sized and checked from
};

// signal_source.v1: the CW output. Its configure enforces the engine's maximum output level: a requested level above it, or switching
// the output on at a level above it or unreadable, is refused with safety_limit_status, and an applied state above it switches every
// output off and fails the request the same way.
class SignalSourceController final : public CapabilityController {
public:
  /**
   * Makes the controller of one signal-source instance.
   *
   * @param owner the instrument core whose thread runs it
   * @param handle the capability, valid while the instrument is open
   * @param index the instance number within signal_source.v1
   */
  SignalSourceController(InstrumentControl &owner, SignalSource handle, std::uint32_t index);

  /**
   * Queues a read of the signal source limits.
   *
   * @param client who asks
   * @param done gets the limits or the error
   */
  void limits(ClientId client, Done<RfbenchSignalSourceLimits> done);

  /**
   * Queues a read of the signal source settings.
   *
   * @param client who asks
   * @param done gets the settings as the instrument has them, or the error
   */
  void settings(ClientId client, Done<RfbenchSignalSourceSettings> done);

  /**
   * Queues a configure of the signal source under the maximum output level. It needs control like any change.
   *
   * @param client who asks
   * @param requested the settings, with the bits of the groups to change in fields
   * @param done gets the applied settings or the error
   */
  void configure(ClientId client, RfbenchSignalSourceSettings const &requested, Done<RfbenchSignalSourceSettings> done);

  /**
   * Reads the instrument output level, which a device setting that switches outputs shares.
   *
   * @return the level in dBm, or why it cannot be read
   */
  [[nodiscard]] std::expected<double, Error> output_level();

private:
  friend class InstrumentControl;
  friend class DeviceSettingsController;

  void release_handles() noexcept override { handle.reset(); }

  std::optional<SignalSource> handle;
};

// device_settings.v1: the settings outside the capability classes, described by the device. A setting flagged RFBENCH_SETTING_OUTPUT
// goes through the engine's safety rules like a source configure — the level those rules can read is the signal source's — and a change
// reads the spectrum settings back, so that traces taken before it are dropped.
class DeviceSettingsController final : public CapabilityController {
public:
  /**
   * Makes the controller of one device-settings instance.
   *
   * @param owner the instrument core whose thread runs it
   * @param handle the capability, valid while the instrument is open
   * @param index the instance number within device_settings.v1
   */
  DeviceSettingsController(InstrumentControl &owner, DeviceSettings handle, std::uint32_t index);

  /**
   * Queues a read of the descriptions of the device settings.
   *
   * @param client who asks
   * @param done gets the descriptors or the error
   */
  void describe(ClientId client, Done<std::vector<SettingDescriptor>> done);

  /**
   * Queues a read of a device setting.
   *
   * @param client who asks
   * @param name the setting name
   * @param done gets the value or the error
   */
  void get(ClientId client, std::string name, Done<Value> done);

  /**
   * Queues a change of a device setting, which needs control like a configure.
   *
   * @param client who asks
   * @param name the setting name
   * @param value the new value
   * @param done gets the value the device took or the error
   */
  void set(ClientId client, std::string name, Value value, Done<Value> done);

private:
  friend class InstrumentControl;

  void release_handles() noexcept override { handle.reset(); }

  std::optional<DeviceSettings> handle;
};

// The core of an open instrument: the threads, the queue, the epoch, the lifecycle, the watchdog, the safety limit, the shared
// BufferPool and the table of capability controllers. Its control thread runs the queue and round-robins the controllers that want to
// stream; adding a capability class adds its controller, a row of the registration table, a forward declaration and a typed
// accessor, while the control thread, the queue, the epoch, the lifecycle and the watchdog do not change (see the file header).
class InstrumentControl : public std::enable_shared_from_this<InstrumentControl> {
public:
  /**
   * Starts the control thread of an open instrument; it is Opening until the thread has read its settings. The controllers of the
   * capability instances are made here, index 0 of every class the instrument offers; run() adds the further instances the driver
   * enumerates.
   *
   * @param instrument the instrument; nothing else calls it from now on
   * @param on_state called with every change of state on the thread that caused it, never with the instrument mutex held; it must not
   *                 call back into this instrument
   * @param on_mode_changed called on the control thread with the capabilities usable after each mode switch, nullptr for none
   * @param arbiter who may change the instrument, ExclusiveControl for nullptr
   * @param buffer_pool_bytes the byte budget of the instrument BufferPool, default_buffer_pool_bytes for 0
   */
  explicit InstrumentControl(Instrument instrument, std::move_only_function<void(LifecycleState)> on_state = nullptr,
                             std::move_only_function<void(std::vector<std::string>)> on_mode_changed = nullptr,
                             std::unique_ptr<ControlArbiter> arbiter = nullptr, std::size_t buffer_pool_bytes = 0);

  InstrumentControl(InstrumentControl const &) = delete;
  InstrumentControl &operator=(InstrumentControl const &) = delete;
  InstrumentControl(InstrumentControl &&) = delete;
  InstrumentControl &operator=(InstrumentControl &&) = delete;

  /**
   * Closes the instrument. A control held by a shared_ptr can never be destroyed while a hung call is still parked in its driver:
   * declare_hung pins it in the leak keeper, so the destructor only ever runs on an instrument that is closed or was never hung. A
   * control owned by a unique_ptr cannot be pinned; close blocks on its Hung path rather than let the destructor free memory the
   * abandoned thread may still write, since a driver stuck forever is the case process isolation, not this object, must solve.
   */
  ~InstrumentControl();

  /**
   * Tells the lifecycle state.
   *
   * @return the state now
   */
  [[nodiscard]] LifecycleState state() const noexcept;

  /**
   * Tells how often the control thread has passed through its scheduler loop; a test counts scheduler wake-ups with it, so that a
   * pause the loop should sleep through shows as a few passes and a spin shows as a flood.
   *
   * @return the passes since the thread started
   */
  [[nodiscard]] std::uint64_t scheduler_passes() const noexcept { return scheduler_passes_counter; }

  /**
   * Installs the test seam of the watchdog's gap: the hook runs on the watchdog thread, once per pass, between that thread releasing
   * the lock over a call whose deadline has passed and declare_hung taking it again, so a test can stand in for the thread that races
   * the verdict. Nothing but a test sets it; the empty hook is the production state.
   *
   * @param hook the callback, empty for none
   */
  void set_watchdog_gap_hook(std::move_only_function<void()> hook);

  /**
   * Tells whether the driver declares a spectrum of its own: false when the engine derives the instrument's spectrum from its IQ stream.
   *
   * @return true when spectrum.v1 is the driver's
   */
  [[nodiscard]] bool has_native_spectrum() const noexcept { return native_spectrum; }

  /**
   * Asks for control of the instrument. A take fails the queued changes the arbiter no longer allows with not_controller_status, and a
   * take that changes control also queues an outputs-off ahead of every later request.
   *
   * @param client who asks
   * @param force take it from the current controller when there is one
   *
   * @return the epoch to stamp changes with, RFBENCH_ERROR_IN_USE when someone else controls it and force is false,
   *         RFBENCH_ERROR_WRONG_STATE when the instrument is closed or closing, or RFBENCH_ERROR_DISCONNECTED when the device is gone
   */
  [[nodiscard]] std::expected<ControlEpoch, Error> take(ClientId client, bool force);

  /**
   * Gives control back, as the controller only: the epoch grows, the queued changes that carried it fail with not_controller_status and
   * every output switches off before a later request runs. Until someone takes control again, any client may change the instrument. A
   * release the lifecycle refuses (a closed, closing, disconnected or hung instrument) does nothing.
   *
   * @param client who releases
   */
  void release(ClientId client);

  /**
   * Tells the current control epoch.
   *
   * @return the epoch now
   */
  [[nodiscard]] ControlEpoch epoch();

  /**
   * Tells the controller of a spectrum instance.
   *
   * @param index the instance number within spectrum.v1
   *
   * @return the controller until this core dies, or nullptr when the instrument has no such instance
   */
  [[nodiscard]] SpectrumController *spectrum(std::uint32_t index = 0);

  /**
   * Tells the controller of an IQ instance.
   *
   * @param index the instance number within iq.v1
   *
   * @return the controller until this core dies, or nullptr when the instrument has no such instance
   */
  [[nodiscard]] IqController *iq(std::uint32_t index = 0);

  /**
   * Tells the controller of a waveform instance.
   *
   * @param index the instance number within waveform.v1
   *
   * @return the controller until this core dies, or nullptr when the instrument has no such instance
   */
  [[nodiscard]] WaveformController *waveform(std::uint32_t index = 0);

  /**
   * Tells the controller of a power-sensor instance.
   *
   * @param index the instance number within power_sensor.v1
   *
   * @return the controller until this core dies, or nullptr when the instrument has no such instance
   */
  [[nodiscard]] PowerSensorController *power_sensor(std::uint32_t index = 0);

  /**
   * Tells the controller of an s-parameters instance.
   *
   * @param index the instance number within s_parameters.v1
   *
   * @return the controller until this core dies, or nullptr when the instrument has no such instance
   */
  [[nodiscard]] SParametersController *s_parameters(std::uint32_t index = 0);

  /**
   * Tells the controller of a signal-source instance.
   *
   * @param index the instance number within signal_source.v1
   *
   * @return the controller until this core dies, or nullptr when the instrument has no such instance
   */
  [[nodiscard]] SignalSourceController *signal_source(std::uint32_t index = 0);

  /**
   * Tells the controller of a device-settings instance.
   *
   * @param index the instance number within device_settings.v1
   *
   * @return the controller until this core dies, or nullptr when the instrument has no such instance
   */
  [[nodiscard]] DeviceSettingsController *device_settings(std::uint32_t index = 0);

  /**
   * Queues switching every output off, as the engine's own request after those queued before.
   *
   * @param done gets nothing or the error
   */
  void outputs_off(Done<void> done);

  /**
   * Sets the maximum output level that a source configure and an OUTPUT setting enforce from the next request on.
   *
   * @param level_dbm the level
   */
  void set_max_output_level(double level_dbm) noexcept;

  /**
   * Tells the maximum output level.
   *
   * @return the level in dBm
   */
  [[nodiscard]] double max_output_level() const noexcept;

  /**
   * Tells whether the instrument has outputs to switch off.
   *
   * @return what the instrument said at construction
   */
  [[nodiscard]] bool has_outputs() const noexcept;

  /**
   * Tells the bytes of the instrument BufferPool that are out in blocks and not yet returned: zero when every block is back.
   *
   * @return the leased bytes
   */
  [[nodiscard]] std::size_t pool_leased_bytes() const noexcept;

  /** Ends the running driver call, whoever asked for it, and fails every waiting acquire of every class; queued requests still run. */
  void abort();

  /**
   * Ends the requests of one client: its queued requests and waiting acquires fail with RFBENCH_ERROR_ABORTED, and its running call is
   * aborted.
   *
   * @param client the client
   */
  void abort(ClientId client);

  /**
   * Refuses new requests, aborts the running call, fails the queued ones, stops the control thread and closes the instrument, taking it
   * through Closing to Closed. Any thread but the control thread may call it, also while others abort; a second call from a caller that
   * is not the watchdog waits for the first. A call from the watchdog thread, where the hang verdict answers callers, returns without
   * waiting at all: it must not join itself, and waiting for a close another thread runs would stop that close from joining it.
   * A Hung instrument closes without waiting for its abandoned thread and without reaching the driver again — only a control no shared_ptr
   * owns cannot pin itself for its abandoned thread, and its close waits for the abandoned call to return instead (see ~InstrumentControl).
   */
  void close();

private:
  // A queued request: run calls the driver and delivers the result, or delivers the refusal without calling the driver. A request that
  // changes the instrument carries the epoch submit stamps, and it is refused before its run when that epoch is not current or its client
  // may no longer configure. Both answers to the caller — run's own and fail — share one guard, so whichever the instrument meets first
  // (a result, a refusal, a hang) is the only one it gets.
  struct Job {
    ClientId client;
    bool needs_control = false;
    ControlEpoch epoch = 0;
    std::move_only_function<void(std::optional<Error> refusal)> run;
    std::move_only_function<void(Error error)> fail; // answers the caller when the request hangs inside its driver call
  };

  std::optional<Instrument> instrument;    // reset by close
  std::unique_ptr<ControlArbiter> arbiter; // under the mutex: who may change the instrument
  BufferPool pool;                         // the blocks of the streamed results of every class, one instrument budget
  bool outputs;                            // the instrument has outputs
  bool native_spectrum = false;            // the driver declares a spectrum of its own, not the engine's derived one
  std::move_only_function<void(LifecycleState)> on_state;
  std::move_only_function<void(std::vector<std::string>)> on_mode_changed;
  std::atomic<double> max_output_level_dbm = default_max_output_level_dbm;
  std::atomic<LifecycleState> current_state = LifecycleState::opening; // the transition table of instrument_lifecycle.hpp governs it
  std::atomic<bool> device_gone = false; // a driver call said DISCONNECTED: close must not reach the device again, not even for its outputs
  bool output_asked = false;             // control thread only: the driver call set or configure is about to make asks to switch the output on

  std::mutex mutex; // guards everything below
  std::condition_variable_any changed;
  bool closing = false;
  std::deque<Job> jobs;
  std::uint64_t arrivals = 0; // acquires and subscribers ever queued, only ever growing: the sleep wakes when it moves, so an
                              // arrival can never hide behind another client leaving (the level alone could net to nothing)
  std::vector<std::unique_ptr<CapabilityController>> controllers; // every (class, index) the instrument declares, in creation order
  std::size_t stream_cursor = 0;                                  // control thread only: the streaming controller the scheduler looked at last
  std::uint64_t last_call = 0;                                    // the ID of the last driver call
  std::uint64_t running_call = 0;                                 // the ID of the driver call that runs, 0 when none
  std::uint64_t aborted_call = 0;                                 // the ID of the last call that abort marked
  std::optional<ClientId> running_client;                         // whose request runs, nothing for a stream round
  std::move_only_function<void(Error)> running_fail;              // the running request's caller, for the hang path to answer
  bool job_aborted = false;                                       // the running request was aborted: it calls the driver no more
  bool close_started = false;        // under the mutex: some close runs or has run the body; the first caller to set it owns the body
  bool close_finished = false;       // under the mutex, with close_started: the body ended; a waiting second close wakes on it
  std::int64_t call_deadline_ns = 0; // under the mutex: when the running driver call has run long enough to be called hung, 0 when none
  std::shared_ptr<std::move_only_function<void()>> gap_hook; // under the mutex: the watchdog gap's test seam, empty in production
  std::atomic<bool> hung = false;        // a driver call passed its watchdog limit; the control thread is abandoned and this object is pinned in
                                         // the hang keeper, so its memory stays valid for the thread and the instrument is never really closed
  std::atomic<bool> hung_pinned = false; // declare_hung pinned this object; without it close cannot free it while its thread is parked
  std::atomic<std::uint64_t> scheduler_passes_counter{0}; // passes of run()'s scheduler loop, for tests that count wake-ups

  // The capability classes active in the instrument's current mode, read at open and at every mode switch; empty counts as "all active"
  // so that a driver without modes behaves as it did. Guarded by the mutex, read on the control thread.
  std::vector<std::string> active_capabilities;

  // The streaming controllers, in round-robin order; the scheduler round-robins these. Guarded by the mutex.
  std::vector<StreamingController *> streams;

  // aborter first: if control's thread cannot start, the unwind joins the aborter, whose loop takes its stop token; the other order would
  // unwind into a control thread that nothing can stop (run() ends only on closing) and the join would hang. watchdog next: it watches the
  // running call's deadline and is the one that declares the instrument hung; its stop source is an explicit member because close may
  // reach it from the watchdog's own thread and must be able to let go of it (detach) instead of joining it. control last: it is the
  // thread the watchdog may abandon — on Hung close detaches it, and the hang keeper keeps this object from ever being destroyed, so the
  // parked thread keeps valid memory for its whole life. All are declared last: the threads stop before the members they use go.
  std::jthread aborter;
  std::stop_source watchdog_stop;
  std::thread watchdog;
  std::thread control;
  std::atomic<std::thread::id> watchdog_id; // set by the watchdog thread itself at its start: close recognizes that thread without touching the
                                            // thread object, which join and detach would move at the same time

  /**
   * Makes the controllers of the capability instances the instrument has: index 0 of every class whose host handle exists. The
   * registration table of the classes lives with it in the cpp.
   */
  void build_controllers();

  /**
   * Adds the controllers of the instances a capabilities() listing names beyond what is built yet.
   *
   * @param instances the instances the driver enumerated
   */
  void add_controllers_for(std::vector<CapabilityInstance> const &instances);

  /**
   * Finds the controller of one instance; the mutex is held.
   *
   * @tparam C the controller type of the class
   * @param class_id the capability class ID
   * @param index the instance number within the class
   *
   * @return the controller, or nullptr when there is none
   */
  template <class C> [[nodiscard]] C *find_controller(std::string_view class_id, std::uint32_t index);

  /**
   * Queues a request, or answers the refusal the transition table gives for the (state, call) pair at once. The controllers reach it
   * through queue_job.
   *
   * @tparam T the value the caller gets
   * @tparam Run the callable the control thread runs
   * @param client who asks
   * @param call the lifecycle kind of this request, for the transition table
   * @param needs_control true for a request that changes the instrument; submit stamps it with the epoch of its submission
   * @param done gets the result
   * @param run runs on the control thread; it calls the driver through call_driver and returns the result
   */
  template <class T, class Run> void queue(ClientId client, LifecycleCall call, bool needs_control, Done<T> done, Run run);

  /**
   * Whether a control request may still reach the driver; the mutex is held.
   *
   * @param client whose request it is
   * @param stamp the epoch submit gave it
   *
   * @return true when the epoch is current and the client may configure
   */
  [[nodiscard]] bool control_allowed(ClientId client, ControlEpoch stamp) const;

  /**
   * The engine's own outputs-off job, for take and release to put ahead of the queue.
   *
   * @return the job; its result has no listener
   */
  [[nodiscard]] Job outputs_off_job();

  /**
   * Fails the queued requests that control_allowed refuses, so that a change of control answers them at once; the mutex is held.
   *
   * @return them, in their order, to run outside the lock
   */
  [[nodiscard]] std::deque<Job> take_stale_jobs();

  /** Marks the running driver call and the running request aborted; the mutex is held. */
  void mark_running_aborted();

  /**
   * Queues a request, or refuses it when the instrument is closing.
   *
   * @param job the request
   */
  void submit(Job job);

  /**
   * Calls the driver on the control thread with the call marked as running, so that abort reaches it and the watchdog measures it. A call
   * that abort marked never succeeds, a DISCONNECTED result marks the instrument disconnected, and the driver is not called once the
   * instrument is disconnected or hung or closing, or the running request is aborted. The controllers reach it through their base.
   *
   * @tparam Call a callable returning a std::expected
   * @param call the driver call
   * @param during the lifecycle state to report while the call runs
   * @param budget the timeout the call gives the driver; the watchdog calls the instrument hung when the call runs past ten times it,
   *               with a floor; a call without a timeout of its own uses default_call_budget
   *
   * @return the call result
   */
  template <class Call>
  [[nodiscard]] auto call_driver(Call &&call, LifecycleState during = LifecycleState::busy, std::chrono::nanoseconds budget = default_call_budget)
      -> decltype(call());

  /**
   * Refuses a call the Hung instrument cannot serve: the device is out of reach until the instrument is closed.
   *
   * @return the DISCONNECTED error, or nothing when the instrument is not hung
   */
  [[nodiscard]] std::optional<Error> hung_refusal() const;

  /**
   * Whether a capability class is usable in the instrument's current mode. Unknown yet counts as active.
   *
   * @param class_id the capability class ID, "spectrum.v1"
   *
   * @return true when the mode includes the class
   */
  [[nodiscard]] bool capability_active(std::string_view class_id) const;

  /**
   * Changes the lifecycle state and tells the listener; a disconnected, hung or closing instrument leaves that state only for Closed, and
   * a closed one for nothing.
   *
   * @param state the new state
   */
  void set_state(LifecycleState state);

  /**
   * The refusal the transition table gives for a call that meets the instrument in its state, for calls that answer without queueing.
   *
   * @param call the lifecycle kind of the request
   *
   * @return the error, or nothing when the table allows the call
   */
  [[nodiscard]] std::optional<Error> lifecycle_refusal(LifecycleCall call) const;

  /** The control thread: reads the modes and the instances, runs the queue, then the rounds of the controllers that want results, until
   * close or a hang. */
  void run();

  /**
   * The abort thread: repeats the driver abort every 10 ms until the aborted call returns.
   *
   * @param stop set by close after the control thread ended
   */
  void repeat_aborts(std::stop_token const &stop);

  /**
   * The watchdog thread: when a driver call runs past the limit its timeout gives (plan §2.6, review §3.6 pt 3), it moves the instrument
   * to Hung, answers the running request and the waiters and the queue, and abandons the control thread and the driver instance. It
   * watches one call ID and deadline at a time: the end of a call, the start of the next, or a deadline its round extended cancels the
   * verdict. The gap between the unlock and the verdict runs the test seam hook, when a test installed one.
   *
   * @param stop set by close after the control thread ended
   */
  void watch_for_hang(std::stop_token const &stop);

  /**
   * Gives the driver call that runs on the control thread more watchdog room, for one more driver call its wrapped call still makes:
   * extend_watchdog(budget) moves the deadline to the later of itself and the deadline a call with this budget begun now would get.
   *
   * @param budget the timeout the extra call gives the driver
   */
  void extend_watchdog(std::chrono::nanoseconds budget);

  /**
   * Moves the instrument to Hung, when the call the watchdog watched is still the call that runs with the very deadline it was watched
   * with: refuses every later call as Disconnected, answers the caller of the running request, fails the waiting acquires of every class
   * and the queued requests, stops the aborter from reaching the unreachable library, pins this object so the abandoned control thread
   * keeps valid memory, and logs an error. A call that ended, a fresh call, or a deadline its round extended in the gap cancels the
   * verdict. It marks the state under the held lock and runs the callbacks outside it.
   *
   * @param hung_call the ID of the call whose expired deadline declared the hang
   * @param hung_deadline_ns the deadline the watchdog watched that call against; changed, the verdict passes
   */
  void declare_hung(std::uint64_t hung_call, std::int64_t hung_deadline_ns);

  /**
   * Tells the streaming controller whose round is next, round-robin from the cursor over the classes that want to stream and may; the
   * mutex is held and the cursor advances.
   *
   * @param now the scheduler moment
   *
   * @return the controller to tick, or nullptr when none wants a round now
   */
  [[nodiscard]] StreamingController *next_stream(std::chrono::steady_clock::time_point now);

  /**
   * Tells a streaming controller whose driver stream runs while its class is inactive and the device is reachable; the mutex is held.
   *
   * @return the controller whose stream to stop, or nullptr when none has one running
   */
  [[nodiscard]] StreamingController *paused_stream();

  /**
   * Takes every waiting acquire of every streaming class, to fail them as the abort, close or hang path asks; the mutex is held.
   *
   * @return the callbacks, with the error each was waiting behind
   */
  [[nodiscard]] std::vector<StreamingController::Waiter> take_all_stream_waiters();

  /**
   * Takes the waiting acquires of one client of every streaming class, for a client abort; the mutex is held.
   *
   * @param client the client
   *
   * @return its callbacks
   */
  [[nodiscard]] std::vector<StreamingController::Waiter> take_client_waiters(ClientId client);

  /**
   * Runs, on the control thread inside the driver-call wrapper, what each controller needs read at open (the spectrum generation today).
   */
  void load_controllers_at_open();

  // The controllers drive the core through their base.
  friend class CapabilityController;
  friend class StreamingController;
};

// ---- inline definitions the controllers and the scheduler need in the header ----
// The SafetyPolicy messages are built with the log's formatter and live in the cpp; the templates that call into a core from a
// controller, and the core queue they target, must be visible to both translation units.

inline CapabilityController::CapabilityController(InstrumentControl &owner, std::string_view class_id, std::uint32_t index)
    : core{owner}, class_name{class_id}, instance{index} {}

inline std::string_view CapabilityController::capability() const noexcept { return class_name; }

inline std::uint32_t CapabilityController::index() const noexcept { return instance; }

inline std::optional<Error> CapabilityController::refusal_for(LifecycleCall call) const { return core.lifecycle_refusal(call); }

inline bool CapabilityController::class_active() const { return core.capability_active(class_name); }

inline bool CapabilityController::class_active(std::string_view class_id) const { return core.capability_active(class_id); }

inline void CapabilityController::extend_watchdog(std::chrono::nanoseconds budget) { core.extend_watchdog(budget); }

inline BufferPool &CapabilityController::pool() noexcept { return core.pool; }

inline SafetyPolicy CapabilityController::safety() const noexcept { return SafetyPolicy{core.max_output_level_dbm}; }

inline void CapabilityController::note_output_requested() noexcept { core.output_asked = true; }

inline std::string CapabilityController::address() const {
  return core.instrument.has_value() ? core.instrument->address() : std::string{}; // empty after close took the instrument back
}

template <class Call>
auto CapabilityController::call_driver(Call &&call, LifecycleState during, std::chrono::nanoseconds budget) -> decltype(call()) {
  return core.call_driver(std::forward<Call>(call), during, budget);
}

template <class T, class Run> void CapabilityController::queue_job(ClientId client, LifecycleCall call, bool needs_control, Done<T> done, Run run) {
  core.queue<T>(client, call, needs_control, std::move(done), std::move(run));
}

template <class T, class Run> void InstrumentControl::queue(ClientId client, LifecycleCall call, bool needs_control, Done<T> done, Run run) {
  if(auto const refusal = lifecycle_refusal(call); refusal.has_value()) { // the transition table answers this call without queueing
    done(std::unexpected{std::move(*refusal)});
    return;
  }
  // One guard for both answers of this request: run's own (its result or refusal) and the hang path's. Whoever reaches the answered
  // flag first owns the callback; the driver returning late from a hung call finds the request answered and delivers nothing.
  auto const shared_done = std::make_shared<Done<T>>(std::move(done));
  auto const answered = std::make_shared<std::atomic<bool>>(false);
  submit({.client = client,
          .needs_control = needs_control,
          .run =
              [shared_done, answered, run = std::move(run)](std::optional<Error> refusal) mutable {
                std::expected<T, Error> result = refusal.has_value() ? std::unexpected{std::move(*refusal)} : run();
                if(!answered->exchange(true)) {
                  (*shared_done)(std::move(result));
                }
              },
          .fail =
              [shared_done, answered](Error error) {
                if(!answered->exchange(true)) {
                  (*shared_done)(std::unexpected{std::move(error)});
                }
              }});
}

template <class C> C *InstrumentControl::find_controller(std::string_view class_id, std::uint32_t index) {
  std::scoped_lock const lock{mutex};
  for(auto &controller : controllers) {
    if(controller->class_name == class_id && controller->instance == index) {
      return static_cast<C *>(controller.get()); // each class has exactly one controller type, so the name identifies the type
    }
  }
  return nullptr;
}

template <class Call> auto InstrumentControl::call_driver(Call &&call, LifecycleState during, std::chrono::nanoseconds budget) -> decltype(call()) {
  bool const asked_output_on = output_asked; // whose own call this is: a configure or set that asked to switch the output on
  output_asked = false;                      // consumed here, even on a call that never reaches the driver
  if(current_state == LifecycleState::disconnected) {
    return std::unexpected{Error{.status = RFBENCH_ERROR_DISCONNECTED, .field = 0, .message = "the instrument is disconnected"}};
  }
  if(auto const refusal = hung_refusal(); refusal.has_value()) {
    return std::unexpected{std::move(*refusal)};
  }
  set_state(during);
  std::uint64_t call_id = 0;
  {
    std::scoped_lock const lock{mutex};
    if(closing || job_aborted) {
      return std::unexpected{Error{.status = RFBENCH_ERROR_ABORTED, .field = 0, .message = "aborted"}}; // the abort came before the call
    }
    call_id = ++last_call;
    running_call = call_id;
    call_deadline_ns = watchdog_deadline(budget); // the watchdog calls a call that outlives ten times its budget hung
    changed.notify_all();
  }
  auto result = std::forward<Call>(call)();
  bool aborted = false;
  {
    std::scoped_lock const lock{mutex};
    running_call = 0;
    call_deadline_ns = 0;
    aborted = aborted_call == call_id;
  }
  changed.notify_all();
  if(hung) {
    return result; // the call returned late from a hung instrument: its caller was answered by the verdict, the driver is leaked and its
  } // outputs_off, identity and capabilities stay untouched, as does the state — Closed is close's answer to give, not this thread's
  if(aborted && result.has_value()) {
    result =
        std::unexpected{Error{.status = RFBENCH_ERROR_ABORTED, .field = 0, .message = "aborted"}}; // plugin.h: the engine drops a call it aborted
  }
  if(instrument->take_mode_change()) {
    // plan §2.4: a mode switch takes the outputs with it, before any later call and before the listener runs; only the request that
    // switched modes, asked for that output at a level the safety policy has just guarded and applied it keeps it — a failed
    // asked call verified nothing and gets the kill
    if(outputs && !(asked_output_on && result.has_value())) {
      if(auto const off = instrument->outputs_off(); !off.has_value()) {
        log(RFBENCH_LOG_WARNING, instrument->address() + ": outputs_off at a mode switch failed: " + off.error().message); // no listener here
      }
    }
    std::vector<std::string> usable; // the capabilities the new mode leaves usable; an inactive class pauses with them
    if(auto const identity = instrument->identity(); identity.has_value()) {
      usable = identity->active_capabilities;
    }
    {
      std::scoped_lock const lock{mutex};
      active_capabilities = usable;
    }
    if(auto const instances = instrument->capabilities(); instances.has_value()) {
      add_controllers_for(*instances); // plugin.h: a mode switch makes the engine ask again for the capabilities, whose ACTIVE flags
    } // are per instance: the listing refreshes them, and instances the mode reveals beyond index 0 get their controllers
    changed.notify_all();
    if(on_mode_changed != nullptr) {
      on_mode_changed(usable);
    }
  }
  if(!result.has_value() && result.error().status == RFBENCH_ERROR_DISCONNECTED) {
    // the instrument stays disconnected until it is closed or reopened through the Engine
    device_gone = true; // the truth the Closing state hides from close(): the device is out of reach, its outputs cannot be switched
    log(RFBENCH_LOG_WARNING, instrument->address() + ": disconnected: " + result.error().message);
    set_state(LifecycleState::disconnected);
  }
  return result;
}

} // namespace rfbench

#endif
