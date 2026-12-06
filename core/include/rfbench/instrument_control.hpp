#ifndef RFBENCH_INSTRUMENT_CONTROL_HPP
#define RFBENCH_INSTRUMENT_CONTROL_HPP

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "rfbench/instrument.hpp"

// An open instrument with its control thread, the only thread that calls into the driver after construction. Requests from any thread
// queue and run in order; while anybody waits for traces the thread sweeps in short acquire slices and serves the queue between them.
//
// Results come back through callbacks rather than futures, so that an event loop gets them without a thread blocked on a future: a callback
// posts its result into the loop. A callback runs on the control thread, or on the thread that aborts or closes when that ends a request
// before it ran; it must not close the instrument.
//
// The thread applies the trace modes (max hold, min hold, average) to the traces of every instrument, so that the drivers deliver clear
// write only; a mode restarts with a change of mode or count and with the settings generation of the traces.

namespace rfbench {

// Who made a request, so that a client can abort its own: the API server passes its session's ID, the command line 0.
using ClientId = std::uint64_t;

using SubscriptionId = std::uint64_t;

template <class T> using Done = std::move_only_function<void(std::expected<T, Error>)>;

// The status of a request that the engine's safety limits refuse; it is the engine's own, and no driver returns it.
inline constexpr auto safety_limit_status = static_cast<RfbenchStatus>(1000);

// The maximum output level of an instrument until an operator sets another one.
inline constexpr double default_max_output_level_dbm = -10.0;

// The client of the requests that the engine makes itself.
inline constexpr ClientId engine_client = ~ClientId{0};

// Every subscriber gets the same immutable trace.
using TraceCallback = std::move_only_function<void(std::shared_ptr<Trace const> const &)>;

enum class InstrumentState : std::uint8_t {
  open,         // idle
  busy,         // a blocking driver call runs: open, configure, settings
  sweeping,     // the instrument sweeps for subscribers or an acquire
  disconnected, // the device is gone; every request fails with RFBENCH_ERROR_DISCONNECTED
  closed,
};

class InstrumentControl {
public:
  /**
   * Starts the control thread of an open instrument.
   *
   * @param instrument the instrument; nothing else calls it from now on
   * @param on_state called with every change of state, nullptr for none
   * @param on_mode_changed called on the control thread with the capabilities usable after each mode switch, nullptr for none
   */
  explicit InstrumentControl(Instrument instrument, std::move_only_function<void(InstrumentState)> on_state = nullptr,
                             std::move_only_function<void(std::vector<std::string>)> on_mode_changed = nullptr);

  InstrumentControl(InstrumentControl const &) = delete;
  InstrumentControl &operator=(InstrumentControl const &) = delete;
  InstrumentControl(InstrumentControl &&) = delete;
  InstrumentControl &operator=(InstrumentControl &&) = delete;

  /** Closes the instrument. */
  ~InstrumentControl();

  /**
   * Tells the state.
   *
   * @return the state now
   */
  [[nodiscard]] InstrumentState state() const noexcept;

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
   * Queues a configure; it takes effect before the next trace of a running sweep.
   *
   * @param client who asks
   * @param requested the settings, with the bits of the groups to change in fields
   * @param done gets the applied settings or the error
   */
  void configure(ClientId client, RfbenchSpectrumSettings const &requested, Done<RfbenchSpectrumSettings> done);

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
  void get_setting(ClientId client, std::string name, Done<RfbenchValue> done);

  /**
   * Queues a change of a device setting. A change reads the spectrum settings back, so that traces taken before it are dropped.
   *
   * @param client who asks
   * @param name the setting's name
   * @param value the new value
   * @param done gets the value the device took or the error
   */
  void set_setting(ClientId client, std::string name, RfbenchValue value, Done<RfbenchValue> done);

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
   * output on has its outputs switched off, and the request fails with safety_limit_status.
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
   * Asks for the next trace taken in the current settings generation: the next one of the running sweep, or a sweep of its own.
   *
   * @param client who asks
   * @param timeout how long to wait; when it passes, done gets RFBENCH_ERROR_TIMEOUT and the sweep that started goes on
   * @param done gets the trace or the error
   */
  void acquire(ClientId client, std::chrono::nanoseconds timeout, Done<std::shared_ptr<Trace const>> done);

  /**
   * Adds a subscriber: while there is one, the instrument sweeps continuously and every subscriber gets every trace.
   *
   * @param on_trace called on the control thread with each trace
   *
   * @return the subscription
   */
  [[nodiscard]] SubscriptionId subscribe(TraceCallback on_trace);

  /**
   * Removes a subscriber. Once it returns, its callback is not running and is never called again, except when called from the callback.
   *
   * @param subscription what subscribe returned
   */
  void unsubscribe(SubscriptionId subscription);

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
   * Refuses new requests, aborts the running call, fails the queued ones, stops the control thread and closes the instrument. Any thread
   * but the control thread may call it, also while others abort; a second call waits for the first.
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

  // A queued request: run calls the driver and delivers the result, or delivers the refusal without calling the driver.
  struct Job {
    ClientId client;
    std::move_only_function<void(std::optional<Error> refusal)> run;
  };

  struct Waiter {
    ClientId client;
    std::chrono::steady_clock::time_point deadline;
    Done<std::shared_ptr<Trace const>> done;
  };

  std::optional<Instrument> instrument; // reset by close
  std::optional<Spectrum> spectrum;
  std::optional<DeviceSettings> device_settings;
  std::optional<SignalSource> source;
  bool outputs; // the instrument has outputs
  std::move_only_function<void(InstrumentState)> on_state;
  std::move_only_function<void(std::vector<std::string>)> on_mode_changed;
  std::atomic<double> max_output_level_dbm = default_max_output_level_dbm;
  std::atomic<InstrumentState> current_state = InstrumentState::open;
  std::uint64_t generation = 0;                            // control thread only: the settings generation of the last applied settings
  std::chrono::steady_clock::time_point retry_time;        // control thread only: when to sweep again after a failed acquire
  RfbenchTraceMode trace_mode = RFBENCH_TRACE_CLEAR_WRITE; // control thread only, with the members below
  std::uint32_t average_count = default_average_count;
  std::uint64_t held_generation = 0; // the settings generation of the sweeps held
  Accumulator peaks;                 // the levels held or averaged
  Accumulator negatives;             // the same for the negative peaks

  std::mutex mutex; // guards everything below
  std::condition_variable_any changed;
  bool closing = false;
  std::deque<Job> jobs;
  std::vector<Waiter> waiters;
  std::map<SubscriptionId, std::shared_ptr<TraceCallback>> subscribers;
  SubscriptionId last_subscription = 0;
  bool delivering = false;                // the control thread calls subscribers
  std::uint64_t last_call = 0;            // the ID of the last driver call
  std::uint64_t running_call = 0;         // the ID of the driver call that runs, 0 when none
  std::uint64_t aborted_call = 0;         // the ID of the last call that abort marked
  std::optional<ClientId> running_client; // whose request runs, nothing for a sweep
  bool job_aborted = false;               // the running request was aborted: it calls the driver no more
  std::once_flag closed;

  std::jthread control; // declared last: the threads stop before the members they use go
  std::jthread aborter;

  /**
   * Adds the engine's trace modes to settings, as the instrument has them.
   *
   * @param applied settings read from the driver
   */
  void add_trace_mode(RfbenchSpectrumSettings &applied) const;

  /** Forgets the sweeps held. */
  void restart_hold();

  /**
   * Folds a sweep into the held levels per the trace mode and replaces the sweep with the result.
   *
   * @param held the sweeps held
   * @param levels the new sweep
   */
  void fold(Accumulator &held, std::vector<float> &levels) const;

  /**
   * Applies the trace mode to a trace of the driver and says what the instrument has.
   *
   * @param trace the trace
   */
  void apply_trace_mode(Trace &trace);

  /** The control thread: runs the queue, then sweeps while anybody waits for traces, until close. */
  void run();

  /**
   * The abort thread: repeats the driver's abort every 10 ms until the aborted call returns.
   *
   * @param stop set by close after the control thread ended
   */
  void repeat_aborts(std::stop_token const &stop);

  /**
   * Queues a request.
   *
   * @param client who asks
   * @param offered the capability the request needs; when the instrument lacks it, done gets RFBENCH_ERROR_UNSUPPORTED
   * @param done gets the result
   * @param call run on the control thread; it calls the driver through call_driver and returns the result
   */
  template <class T, class Capability, class Call>
  void queue(ClientId client, std::optional<Capability> InstrumentControl::*offered, Done<T> done, Call call);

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
   * @param during the state to report while the call runs
   *
   * @return its result
   */
  template <class Call> [[nodiscard]] auto call_driver(Call &&call, InstrumentState during = InstrumentState::busy) -> decltype(call());

  /**
   * Notes the settings generation of applied settings, or reads them back when a call failed, which may have changed them.
   *
   * @param applied the result of a settings or configure call
   */
  void note_generation(std::expected<RfbenchSpectrumSettings, Error> const &applied);

  /** Takes one acquire slice and delivers a complete trace of the current generation to the subscribers and waiting acquires. */
  void sweep();

  /**
   * Changes the state and tells the listener; a disconnected instrument stays disconnected until it closes.
   *
   * @param state the new state
   */
  void set_state(InstrumentState state);
};

} // namespace rfbench

#endif
