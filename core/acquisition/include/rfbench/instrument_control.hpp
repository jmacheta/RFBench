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
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "rfbench/buffer_pool.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/instrument_lifecycle.hpp"
#include "rfbench/result.hpp"
#include "rfbench/subscriber.hpp"

// An open instrument with its control thread, the only thread that calls into the driver after construction. Requests from any thread
// queue and run in order; while anybody waits for traces the thread sweeps in short acquire slices and serves the queue between them.
//
// The thread takes every trace block from its BufferPool and publishes the trace as an immutable Result that the driver wrote into
// that block without a further copy; every consumer holds the same shared_ptr and views the same memory. When the pool cannot give a
// block — even after it released its free ones for the wanted size — the thread drops the trace, never waits, and the next delivered
// Result carries RFBENCH_RESULT_GAP.
//
// Traces reach consumers only through Subscriber queues, which the sweep fills without waiting for any reader: the control thread runs no
// consumer code. The done callbacks of queued requests run on the control thread, or on the thread that aborts, closes, takes or releases
// when that ends a request before it ran; they must not close the instrument.
//
// The thread applies the trace modes (max hold, min hold, average) to the traces of every instrument, so that the drivers deliver clear
// write only; a mode restarts with a change of mode or count and with the settings generation of the traces.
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
// A read-modify-write of the settings is one request, so that nothing runs between its read and its write.
//
// The instrument lives in the lifecycle states of plan §2.6; every user call meets the outcome the transition table of instrument_lifecycle.hpp
// gives for its (state, call) pair, and no call hangs or throws: a refused call answers at once, with WRONG_STATE in a closed or closing
// instrument and with DISCONNECTED once the device is gone. Engine is the one place that opens instruments (Opening, and with it IN_USE and
// BUSY for a held or busy address); close runs through Closing into Closed.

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

// The MVP's policy: one controller per instrument, and any client may change an instrument that has no controller yet. A forced take and a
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
   * Releases control; the controller's release raises the epoch, another client's does nothing.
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

class InstrumentControl {
public:
  /**
   * Starts the control thread of an open instrument; it is Opening until the thread has read its settings.
   *
   * @param instrument the instrument; nothing else calls it from now on
   * @param on_state called with every change of state on the thread that caused it, never with the instrument's mutex held; it must not
   *                 call back into this instrument
   * @param on_mode_changed called on the control thread with the capabilities usable after each mode switch, nullptr for none
   * @param arbiter who may change the instrument, ExclusiveControl for nullptr
   * @param buffer_pool_bytes the byte budget of the instrument's BufferPool, default_buffer_pool_bytes for 0
   */
  explicit InstrumentControl(Instrument instrument, std::move_only_function<void(LifecycleState)> on_state = nullptr,
                             std::move_only_function<void(std::vector<std::string>)> on_mode_changed = nullptr,
                             std::unique_ptr<ControlArbiter> arbiter = nullptr, std::size_t buffer_pool_bytes = 0);

  InstrumentControl(InstrumentControl const &) = delete;
  InstrumentControl &operator=(InstrumentControl const &) = delete;
  InstrumentControl(InstrumentControl &&) = delete;
  InstrumentControl &operator=(InstrumentControl &&) = delete;

  /** Closes the instrument. */
  ~InstrumentControl();

  /**
   * Tells the lifecycle state.
   *
   * @return the state now
   */
  [[nodiscard]] LifecycleState state() const noexcept;

  /**
   * Asks for control of the instrument. A take fails the queued changes the arbiter no longer allows with not_controller_status, and a take
   * that changes control also queues an outputs-off ahead of every later request.
   *
   * @param client who asks
   * @param force take it from the current controller when there is one
   *
   * @return the epoch to stamp changes with, RFBENCH_ERROR_IN_USE when someone else controls it and force is false, RFBENCH_ERROR_WRONG_STATE
   *         when the instrument is closed or closing, or RFBENCH_ERROR_DISCONNECTED when the device is gone
   */
  [[nodiscard]] std::expected<ControlEpoch, Error> take(ClientId client, bool force);

  /**
   * Gives control back, as the controller only: the epoch grows, the queued changes that carried it fail with not_controller_status and
   * every output switches off before a later request runs. Until someone takes control again, any client may change the instrument. A
   * release the lifecycle refuses (a closed, closing or disconnected instrument) does nothing.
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
   * Queues a read of the descriptions of the device settings.
   *
   * @param client who asks
   * @param done gets the descriptors or the error
   */
  void describe_settings(ClientId client, Done<std::vector<SettingDescriptor>> done);

  /**
   * Queues a read of a device setting.
   *
   * @param client who asks
   * @param name the setting's name
   * @param done gets the value or the error
   */
  void get_setting(ClientId client, std::string name, Done<Value> done);

  /**
   * Queues a change of a device setting, which needs control like a configure. A setting flagged RFBENCH_SETTING_OUTPUT goes through the
   * engine's safety rules like a source configure: switching it on at a level above the maximum output level, or at a level the engine
   * cannot read, is refused with safety_limit_status, and an applied state above the limit switches the outputs off and fails the same
   * way. A change reads the spectrum settings back, so that traces taken before it are dropped.
   *
   * @param client who asks
   * @param name the setting's name
   * @param value the new value
   * @param done gets the value the device took or the error
   */
  void set_setting(ClientId client, std::string name, Value value, Done<Value> done);

  /**
   * Queues a read of the signal source's limits.
   *
   * @param client who asks
   * @param done gets the limits or the error
   */
  void source_limits(ClientId client, Done<RfbenchSignalSourceLimits> done);

  /**
   * Queues a read of the signal source's settings.
   *
   * @param client who asks
   * @param done gets the settings as the instrument has them, or the error
   */
  void source_settings(ClientId client, Done<RfbenchSignalSourceSettings> done);

  /**
   * Queues a configure of the signal source under the maximum output level: a level above it is refused with safety_limit_status, and so
   * is switching the output on at a level above it that the request leaves as it is. A source that applies a level above it with the
   * output on has its outputs switched off, and the request fails with safety_limit_status. It needs control like a configure.
   *
   * @param client who asks
   * @param requested the settings, with the bits of the groups to change in fields
   * @param done gets the applied settings or the error
   */
  void configure_source(ClientId client, RfbenchSignalSourceSettings const &requested, Done<RfbenchSignalSourceSettings> done);

  /**
   * Queues switching every output off, as the engine's own request after those queued before.
   *
   * @param done gets nothing or the error
   */
  void outputs_off(Done<void> done);

  /**
   * Sets the maximum output level that configure_source enforces from the next request on.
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
   * Tells the bytes of the instrument's BufferPool that are out in blocks and not yet returned: zero when every block is back.
   *
   * @return the leased bytes
   */
  [[nodiscard]] std::size_t pool_leased_bytes() const noexcept;

  /**
   * Asks for the next trace taken in the current settings generation: the next one of the running sweep, or a sweep of its own.
   *
   * @param client who asks
   * @param timeout how long to wait; when it passes, done gets RFBENCH_ERROR_TIMEOUT and the sweep that started goes on
   * @param done gets the result, the state refusal (WRONG_STATE or DISCONNECTED) when the lifecycle refuses the call, or the error
   */
  void acquire(ClientId client, std::chrono::nanoseconds timeout, Done<std::shared_ptr<Result const>> done);

  /**
   * Adds a result queue: while there is one, the instrument sweeps continuously and every queue gets every trace. The producer
   * publishes without waiting for the reader; see Subscriber. Letting go of the returned pointer ends the subscription: the queue and
   * the blocks of the results it holds go with it.
   *
   * @param policy the queue's policy, Latest or Lossless
   * @param capacity the results the lossless queue holds before its oldest drops out
   *
   * @return the subscriber, until it is released, removed or closed; nullptr when the lifecycle refuses the call (the instrument is
   *         closed, closing or disconnected)
   */
  [[nodiscard]] std::shared_ptr<Subscriber> add_subscriber(Subscriber::Policy policy, std::size_t capacity = 1);

  /**
   * Removes a result queue; results already in it stay for its reader, and a sweep that was delivering when the removal came can still
   * hand it one last result.
   *
   * @param subscriber the queue what add_subscriber returned
   */
  void remove_subscriber(std::shared_ptr<Subscriber> const &subscriber);

  /** Ends the running driver call, whoever asked for it, and fails every waiting acquire; queued requests still run. */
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
   * through Closing to Closed. Any thread but the control thread may call it, also while others abort; a second call waits for the first.
   */
  void close();

private:
  // The sweeps folded into one trace.
  struct Accumulator {
    std::vector<float> levels;
    std::uint32_t sweeps = 0; // folded in, at most the average count
  };

  static constexpr std::uint32_t default_average_count = 10;
  static constexpr std::uint32_t max_average_count = 1000;

  // A queued request: run calls the driver and delivers the result, or delivers the refusal without calling the driver. A request that
  // changes the instrument carries the epoch submit stamps, and it is refused before its run when that epoch is not current or its client
  // may no longer configure.
  struct Job {
    ClientId client;
    bool needs_control = false;
    ControlEpoch epoch = 0;
    std::move_only_function<void(std::optional<Error> refusal)> run;
  };

  struct Waiter {
    ClientId client;
    std::chrono::steady_clock::time_point deadline;
    Done<std::shared_ptr<Result const>> done;
  };

  std::optional<Instrument> instrument;    // reset by close
  std::unique_ptr<ControlArbiter> arbiter; // under the mutex: who may change the instrument
  std::optional<Spectrum> spectrum;
  std::optional<DeviceSettings> device_settings;
  std::optional<SignalSource> source;
  BufferPool pool; // the blocks of the sweeps, one instrument's budget
  bool outputs;    // the instrument has outputs
  std::move_only_function<void(LifecycleState)> on_state;
  std::move_only_function<void(std::vector<std::string>)> on_mode_changed;
  std::atomic<double> max_output_level_dbm = default_max_output_level_dbm;
  std::atomic<LifecycleState> current_state = LifecycleState::opening; // the transition table of instrument_lifecycle.hpp governs it
  std::atomic<bool> device_gone = false; // a driver call said DISCONNECTED: close must not reach the device again, not even for its outputs
  std::uint64_t generation = 0;          // control thread only: the settings generation of the last applied settings
  bool output_asked = false; // control thread only: the driver call set_setting or configure_source is about to make asks to switch the output on
  std::chrono::steady_clock::time_point retry_time;        // control thread only: when to sweep again after a failed acquire
  RfbenchTraceMode trace_mode = RFBENCH_TRACE_CLEAR_WRITE; // control thread only, with the members below
  std::uint32_t average_count = default_average_count;
  std::uint64_t held_generation = 0;   // the settings generation of the sweeps held
  Accumulator peaks;                   // the levels held or averaged
  Accumulator negatives;               // the same for the negative peaks
  std::uint32_t last_trace_points = 0; // control thread only: the points of the last trace, the size of the next block
  bool gap_pending = false;            // control thread only: a trace dropped for a full pool, told to the subscribers with the next one

  std::mutex mutex; // guards everything below
  std::condition_variable_any changed;
  bool closing = false;
  std::deque<Job> jobs;
  std::vector<Waiter> waiters;
  std::vector<std::weak_ptr<Subscriber>> queues; // the result queues that get every sweep; a dropped queue disappears from here
  std::uint64_t last_call = 0;                   // the ID of the last driver call
  std::uint64_t running_call = 0;                // the ID of the driver call that runs, 0 when none
  std::uint64_t aborted_call = 0;                // the ID of the last call that abort marked
  std::optional<ClientId> running_client;        // whose request runs, nothing for a sweep
  bool job_aborted = false;                      // the running request was aborted: it calls the driver no more
  std::once_flag closed;

  // aborter first: if control's thread cannot start, the unwind joins the aborter, whose loop takes its stop token; the other order would
  // unwind into a control thread that nothing can stop (run() ends only on closing) and the join would hang. Both are declared last:
  // the threads stop before the members they use go.
  std::jthread aborter;
  std::jthread control;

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
   * @param trace the trace of the driver
   */
  void apply_trace_mode(PooledTrace &trace);

  /** The control thread: runs the queue, then sweeps while anybody waits for traces, until close. */
  void run();

  /**
   * The abort thread: repeats the driver's abort every 10 ms until the aborted call returns.
   *
   * @param stop set by close after the control thread ended
   */
  void repeat_aborts(std::stop_token const &stop);

  /**
   * Queues a request, or answers the refusal the transition table gives for the (state, call) pair at once.
   *
   * @param client who asks
   * @param call the lifecycle kind of this request, for the transition table
   * @param offered the capability the request needs; when the instrument lacks it, done gets RFBENCH_ERROR_UNSUPPORTED
   * @param needs_control true for a request that changes the instrument; submit stamps it with the epoch of its submission
   * @param done gets the result
   * @param run run on the control thread; it calls the driver through call_driver and returns the result
   */
  template <class T, class Capability, class Run>
  void queue(ClientId client, LifecycleCall call, std::optional<Capability> InstrumentControl::*offered, bool needs_control, Done<T> done, Run run);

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
   * Calls the driver on the control thread with the call marked as running, so that abort reaches it. A call that abort marked never
   * succeeds, a DISCONNECTED result marks the instrument disconnected, and the driver is not called once the instrument is disconnected or
   * closing, or the running request is aborted.
   *
   * @param call the driver call, returning a std::expected
   * @param during the lifecycle state to report while the call runs
   *
   * @return its result
   */
  template <class Call> [[nodiscard]] auto call_driver(Call &&call, LifecycleState during = LifecycleState::busy) -> decltype(call());

  /**
   * Notes the settings generation of applied settings, or reads them back when a call failed, which may have changed them.
   *
   * @param applied the result of a settings or configure call
   */
  void note_generation(std::expected<RfbenchSpectrumSettings, Error> const &applied);

  /**
   * Takes one acquire slice from a pool block: a trace the driver wrote into a block of the instrument's BufferPool. When the pool
   * cannot give a block, the trace is dropped, gap_pending is set and the return is RFBENCH_ERROR_TIMEOUT; the thread never waits.
   *
   * @return the trace and its block, or why there is none
   */
  [[nodiscard]] std::expected<PooledTrace, Error> acquire_round();

  /** Takes one acquire slice and delivers a complete trace of the current generation to the subscribers and waiting acquires. */
  void sweep();

  /**
   * Changes the lifecycle state and tells the listener; a disconnected instrument leaves that state only for Closing or Closed, and a
   * closed one for nothing.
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
};

} // namespace rfbench

#endif
