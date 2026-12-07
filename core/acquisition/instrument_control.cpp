#include "rfbench/instrument_control.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <fmt/format.h>

#include "rfbench/driver.hpp"
#include "rfbench/log.hpp"

namespace rfbench {

namespace {

using namespace std::chrono_literals;

constexpr std::chrono::nanoseconds acquire_slice = 100ms; // how long a sweep holds the control thread before the queue is served again
constexpr std::chrono::milliseconds abort_repeat = 10ms;  // how often an abort is sent again until the call returns
constexpr std::chrono::seconds failed_sweep_pause = 1s;   // the pause after a failed acquire before a sweep tries again
constexpr std::chrono::nanoseconds longest_timeout = std::chrono::hours{24 * 365}; // a longer acquire timeout waits as long
constexpr std::chrono::milliseconds pool_retry_pause = 10ms;                       // the pause before a sweep asks the exhausted pool again
constexpr std::uint32_t default_trace_points = 1001;                               // the points a block is sized for before the first trace is known
constexpr std::uint32_t max_trace_points = 1U << 24U;                              // what a driver may ask for with BUFFER_TOO_SMALL

/**
 * The bytes of a block that holds a trace of this many points, two F32 channels: the levels and the negative peaks.
 *
 * @param points the points per channel
 *
 * @return the bytes
 */
[[nodiscard]] constexpr std::size_t trace_block_bytes(std::uint32_t points) noexcept { return static_cast<std::size_t>(points) * 2U * sizeof(float); }

/**
 * Makes an error of the engine's own.
 *
 * @param status the status
 * @param message the text for a person
 * @param field the fields bit the refusal concerns, 0 when none
 *
 * @return the error
 */
[[nodiscard]] Error make_error(RfbenchStatus status, std::string message, std::uint64_t field = 0) {
  return {.status = status, .field = field, .message = std::move(message)};
}

// The fixed safety rules of plan §2.4 in one place, shared by a source configure and a device setting: a level above the limit — NaN
// included — is refused, an output may switch on only at a level the engine can read and that is within the limit, and applied state over
// the limit switches the outputs off. A device setting carries no level of its own: the level the engine knows is the signal source's.
// The methods run on the control thread, where nothing else can change the instrument between a check and a call.
class SafetyPolicy {
public:
  /**
   * Makes the policy of an instrument's maximum output level, read fresh in every check.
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
  [[nodiscard]] std::optional<Error> requested_level(double level_dbm, std::uint64_t field, std::string_view what) const {
    double const limit = max;
    if(!(level_dbm <= limit)) {
      return make_error(safety_limit_status, fmt::format("{} {:g} is above the safety limit of {:g} dBm", what, level_dbm, limit), field);
    }
    return std::nullopt;
  }

  /**
   * Refuses switching an output on at a level that cannot be read or is above the limit.
   *
   * @param level the instrument's output level now, or why it cannot be read
   * @param field the fields bit to report with the refusal, 0 for a device setting
   * @param what the output being switched, for the message
   *
   * @return the refusal, or nothing when the output may switch on
   */
  [[nodiscard]] std::optional<Error> switch_on_level(std::expected<double, Error> const &level, std::uint64_t field, std::string_view what) const {
    double const limit = max;
    if(!level.has_value()) {
      return make_error(safety_limit_status, fmt::format("switching {} on needs its level, and it cannot be read: {}", what, level.error().message),
                        field);
    }
    if(!(level.value() <= limit)) {
      return make_error(safety_limit_status, fmt::format("the level of {:g} dBm is above the safety limit of {:g} dBm", level.value(), limit), field);
    }
    return std::nullopt;
  }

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

/**
 * Takes the items of one client out of a list.
 *
 * @param list a list of items with a client member
 * @param client the client
 *
 * @return its items, in their order
 */
template <class List> [[nodiscard]] List take_client(List &list, ClientId client) {
  List taken;
  List kept;
  for(auto &item : list) {
    (item.client == client ? taken : kept).push_back(std::move(item));
  }
  list = std::move(kept);
  return taken;
}

} // namespace

InstrumentControl::InstrumentControl(Instrument instrument, std::move_only_function<void(LifecycleState)> on_state,
                                     std::move_only_function<void(std::vector<std::string>)> on_mode_changed, std::unique_ptr<ControlArbiter> arbiter,
                                     std::size_t buffer_pool_bytes)
    : instrument{std::move(instrument)}, arbiter{arbiter != nullptr ? std::move(arbiter) : std::make_unique<ExclusiveControl>()},
      spectrum{this->instrument->spectrum()}, device_settings{this->instrument->device_settings()}, source{this->instrument->signal_source()},
      pool{buffer_pool_bytes != 0 ? buffer_pool_bytes : default_buffer_pool_bytes}, outputs{this->instrument->has_outputs()},
      on_state{std::move(on_state)}, on_mode_changed{std::move(on_mode_changed)},
      aborter{[this](std::stop_token const &stop) { repeat_aborts(stop); }}, // first of the threads: see the member note in the header
      control{[this] { run(); }} {}

InstrumentControl::~InstrumentControl() { close(); }

LifecycleState InstrumentControl::state() const noexcept { return current_state; }

std::optional<Error> InstrumentControl::lifecycle_refusal(LifecycleCall call) const {
  LifecycleState const state = current_state.load(); // read once: the message names the state the rule was judged in, not a newer one
  auto const outcome = lifecycle_rule(state, call).outcome;
  if(outcome == RFBENCH_OK) {
    return std::nullopt;
  }
  return make_error(outcome, "the instrument is " + std::string{to_string(state)});
}

template <class Call> auto InstrumentControl::call_driver(Call &&call, LifecycleState during) -> decltype(call()) {
  bool const asked_output_on = output_asked; // whose own call this is: a configure or set that asked to switch the output on
  output_asked = false;                      // consumed here, even on a call that never reaches the driver
  if(current_state == LifecycleState::disconnected) {
    return std::unexpected{make_error(RFBENCH_ERROR_DISCONNECTED, "the instrument is disconnected")};
  }
  set_state(during);
  std::uint64_t call_id = 0;
  {
    std::scoped_lock const lock{mutex};
    if(closing || job_aborted) {
      return std::unexpected{make_error(RFBENCH_ERROR_ABORTED, "aborted")}; // the abort came before the call
    }
    call_id = ++last_call;
    running_call = call_id;
  }
  auto result = std::forward<Call>(call)();
  bool aborted = false;
  {
    std::scoped_lock const lock{mutex};
    running_call = 0;
    aborted = aborted_call == call_id;
  }
  changed.notify_all();
  if(aborted && result.has_value()) {
    result = std::unexpected{make_error(RFBENCH_ERROR_ABORTED, "aborted")}; // plugin.h: the engine drops a call it aborted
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
    if(on_mode_changed != nullptr) {
      if(auto const identity = instrument->identity(); identity.has_value()) {
        on_mode_changed(identity->active_capabilities);
      }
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

void InstrumentControl::note_generation(std::expected<RfbenchSpectrumSettings, Error> const &applied) {
  if(applied.has_value()) {
    generation = applied->settings_generation;
  } else if(auto const read = call_driver([this] { return spectrum->settings(); }); read.has_value()) {
    generation = read->settings_generation; // a failed call may have changed settings too
  }
}

void InstrumentControl::add_trace_mode(RfbenchSpectrumSettings &applied) const {
  applied.fields |= RFBENCH_SPECTRUM_TRACE_MODE;
  applied.trace_mode = trace_mode;
  applied.average_count = average_count;
}

void InstrumentControl::restart_hold() {
  peaks = {};
  negatives = {};
}

void InstrumentControl::fold(Accumulator &held, std::span<float> levels) const {
  if(levels.empty()) {
    return;
  }
  if(held.sweeps == 0 || held.levels.size() != levels.size()) {
    held = {.levels = {levels.begin(), levels.end()}, .sweeps = 1};
    return;
  }
  held.sweeps = std::min(held.sweeps + 1, average_count);
  for(std::size_t index = 0; index < levels.size(); ++index) {
    float &old = held.levels[index];
    switch(trace_mode) {
    case RFBENCH_TRACE_MAX_HOLD:
      old = std::max(old, levels[index]);
      break;
    case RFBENCH_TRACE_MIN_HOLD:
      old = std::min(old, levels[index]);
      break;
    default: { // the running average of the power, so that the levels of a dB scale average as power does
      double const power = std::pow(10.0, static_cast<double>(old) / 10.0);
      double const next = std::pow(10.0, static_cast<double>(levels[index]) / 10.0);
      old = static_cast<float>(10.0 * std::log10(power + ((next - power) / held.sweeps)));
      break;
    }
    }
    levels[index] = old; // the sweep the subscribers see is the held one
  }
}

void InstrumentControl::apply_trace_mode(PooledTrace &pooled) {
  RfbenchTrace &trace = pooled.trace;
  add_trace_mode(pooled.applied);
  if(trace_mode == RFBENCH_TRACE_CLEAR_WRITE) {
    return;
  }
  if(trace.settings_generation != held_generation) {
    restart_hold();
    held_generation = trace.settings_generation;
  }
  using driver::buffer_channel;
  fold(peaks, std::span{buffer_channel<float>(trace.levels, 0), trace.points});
  if(trace.levels.channels > 1) {
    fold(negatives, std::span{buffer_channel<float>(trace.levels, 1), trace.points});
  }
  if(trace_mode == RFBENCH_TRACE_AVERAGE && peaks.sweeps < average_count) {
    trace.flags |= RFBENCH_RESULT_NOT_SETTLED;
  }
}

void InstrumentControl::set_state(LifecycleState state) {
  // Disconnected and Closing are one-way: only Closed, and from Disconnected also Closing, may follow them, so a late driver answer
  // cannot undo the Closing a close already announced. The rule is re-tested on every compare_exchange reload, so it also holds against
  // a close running on another thread.
  auto expected = current_state.load();
  for(;;) {
    if((expected == LifecycleState::disconnected || expected == LifecycleState::closing) && state != LifecycleState::closed &&
       state != LifecycleState::closing) {
      return;
    }
    if(expected == state) {
      return; // already there, nothing to tell the listener
    }
    if(current_state.compare_exchange_weak(expected, state)) {
      break;
    }
  }
  if(on_state != nullptr) {
    on_state(state);
  }
}

void InstrumentControl::mark_running_aborted() {
  if(running_call != 0) {
    aborted_call = running_call;
  }
  job_aborted = running_client.has_value();
}

void InstrumentControl::run() {
  if(spectrum.has_value()) {
    note_generation(call_driver([this] { return spectrum->settings(); }, LifecycleState::opening)); // the Opening state of the lifecycle
  }
  set_state(LifecycleState::open); // stays disconnected when that first read found the device gone
  std::unique_lock lock{mutex};
  while(!closing) {
    auto const now = std::chrono::steady_clock::now();
    std::erase_if(queues, [](std::weak_ptr<Subscriber> const &queue) { return queue.expired(); }); // a released queue stops the sweeps it started
    bool const can_sweep = spectrum.has_value() && current_state != LifecycleState::disconnected;
    std::vector<Waiter> failed;
    for(auto waiter = waiters.begin(); waiter != waiters.end();) {
      if(!can_sweep || waiter->deadline <= now) {
        failed.push_back(std::move(*waiter));
        waiter = waiters.erase(waiter);
      } else {
        ++waiter;
      }
    }
    if(!failed.empty()) {
      lock.unlock();
      Error const error = !spectrum.has_value() ? make_error(RFBENCH_ERROR_UNSUPPORTED, "the instrument does not offer spectrum.v1")
                          : can_sweep           ? make_error(RFBENCH_ERROR_TIMEOUT, "no trace within the timeout")
                                                : make_error(RFBENCH_ERROR_DISCONNECTED, "the instrument is disconnected");
      for(Waiter &waiter : failed) {
        waiter.done(std::unexpected{error});
      }
      lock.lock();
      continue;
    }
    if(!jobs.empty()) {
      Job job = std::move(jobs.front());
      jobs.pop_front();
      std::optional<Error> refusal;
      if(job.needs_control && !control_allowed(job.client, job.epoch)) {
        refusal = make_error(not_controller_status, "the client is not the controller");
      }
      running_client = job.client;
      job_aborted = false;
      lock.unlock();
      job.run(std::move(refusal));
      lock.lock();
      running_client.reset();
      continue;
    }
    bool const wanted = can_sweep && (!waiters.empty() || !queues.empty());
    if(wanted && now >= retry_time) {
      lock.unlock();
      sweep();
      lock.lock();
      continue;
    }
    if(!wanted && (current_state == LifecycleState::busy || current_state == LifecycleState::streaming)) {
      lock.unlock();
      set_state(LifecycleState::open);
      lock.lock();
      continue;
    }
    auto wake = std::chrono::steady_clock::time_point::max();
    for(Waiter const &waiter : waiters) {
      wake = std::min(wake, waiter.deadline);
    }
    if(wanted) {
      wake = std::min(wake, retry_time);
    }
    // a waiting acquire wakes the thread also when it cannot sweep, so that the acquire fails at once
    auto const has_work = [&] { return closing || !jobs.empty() || (!wanted && (!waiters.empty() || (can_sweep && !queues.empty()))); };
    if(wake == std::chrono::steady_clock::time_point::max()) {
      changed.wait(lock, has_work);
    } else {
      changed.wait_until(lock, wake, has_work);
    }
  }
}

void InstrumentControl::repeat_aborts(std::stop_token const &stop) {
  std::unique_lock lock{mutex};
  while(changed.wait(lock, stop, [&] { return running_call != 0 && aborted_call == running_call; })) {
    std::uint64_t const call_id = running_call;
    // under the lock, the call cannot end and the next one begin before the driver sees this abort
    do {
      instrument->abort();
    } while(!changed.wait_for(lock, stop, abort_repeat, [&] { return running_call != call_id; }) && !stop.stop_requested());
  }
}

std::expected<PooledTrace, Error> InstrumentControl::acquire_round() {
  std::size_t const bytes = trace_block_bytes(last_trace_points != 0 ? last_trace_points : default_trace_points);
  auto block = pool.try_acquire(bytes);
  if(!static_cast<bool>(block)) {
    gap_pending = true; // the trace goes to no one and the next one tells with a GAP
    retry_time = std::chrono::steady_clock::now() + pool_retry_pause;
    return std::unexpected{make_error(RFBENCH_ERROR_TIMEOUT, "the buffer pool is exhausted")};
  }
  auto pooled = spectrum->acquire_into(acquire_slice, std::move(block));
  if(!pooled.has_value() && pooled.error().error.status == RFBENCH_ERROR_BUFFER_TOO_SMALL) {
    std::uint32_t const needed = pooled.error().points_needed;
    if(needed <= max_trace_points) {
      std::size_t const bigger = trace_block_bytes(needed);
      if(auto grown = pool.try_acquire(bigger); static_cast<bool>(grown)) {
        last_trace_points = needed; // the next block is sized for this trace already
        pooled = spectrum->acquire_into(acquire_slice, std::move(grown));
      } else {
        gap_pending = true;
        retry_time = std::chrono::steady_clock::now() + pool_retry_pause;
        return std::unexpected{make_error(RFBENCH_ERROR_TIMEOUT, "the buffer pool cannot hold the trace")};
      }
    }
  }
  if(!pooled.has_value()) {
    return std::unexpected{std::move(pooled).error().error};
  }
  return std::move(pooled).value();
}

void InstrumentControl::sweep() {
  auto result = call_driver([this] { return acquire_round(); }, LifecycleState::streaming);
  if(!result.has_value() && result.error().status == RFBENCH_ERROR_TIMEOUT) {
    return; // the trace is not complete yet, or the pool has no block: the next slice continues
  }
  if(result.has_value() && result->trace.settings_generation == generation) {
    apply_trace_mode(*result);
  } else if(result.has_value()) {
    log(RFBENCH_LOG_DEBUG, instrument->address() + ": dropped a trace of settings generation " + std::to_string(result->trace.settings_generation) +
                               ", the current one is " + std::to_string(generation));
    note_generation(call_driver([this] { return spectrum->settings(); })); // the settings may have changed without a configure
    return;
  }
  std::vector<Waiter> served;
  std::vector<std::shared_ptr<Subscriber>> receivers_queues;
  {
    std::scoped_lock const lock{mutex};
    served.swap(waiters);
    if(result.has_value()) {
      for(auto const &queue : queues) {
        if(auto const alive = queue.lock(); alive != nullptr) {
          receivers_queues.push_back(alive);
        }
      }
    }
  }
  if(!result.has_value()) {
    if(result.error().status != RFBENCH_ERROR_ABORTED) {
      log(RFBENCH_LOG_WARNING, instrument->address() + ": acquire failed: " + result.error().message);
      retry_time = std::chrono::steady_clock::now() + failed_sweep_pause;
    }
    for(Waiter &waiter : served) {
      waiter.done(std::unexpected{result.error()});
    }
    return;
  }
  if(gap_pending) {
    result->trace.flags |= RFBENCH_RESULT_GAP; // every consumer sees that a trace was dropped before this one
    gap_pending = false;
  }
  last_trace_points = result->trace.points;
  auto const trace = std::make_shared<Result const>(
      make_spectrum_result(RFBENCH_SPECTRUM_V1, spectrum->index(), result->trace, result->applied, std::move(result->block)));
  for(auto const &queue : receivers_queues) {
    queue->publish(trace);
  }
  changed.notify_all();
  for(Waiter &waiter : served) {
    waiter.done(trace);
  }
}

void InstrumentControl::submit(Job job) {
  {
    std::scoped_lock const lock{mutex};
    if(!closing) {
      if(job.needs_control) {
        job.epoch = arbiter->epoch(); // the epoch of the submission: a takeover that raises it fails this request before the driver
      }
      jobs.push_back(std::move(job));
      changed.notify_all();
      return;
    }
  }
  job.run(make_error(RFBENCH_ERROR_ABORTED, "the instrument is closed"));
}

bool InstrumentControl::control_allowed(ClientId client, ControlEpoch stamp) const {
  return stamp == arbiter->epoch() && arbiter->may_configure(client);
}

std::deque<InstrumentControl::Job> InstrumentControl::take_stale_jobs() {
  std::deque<Job> stale;
  for(auto job = jobs.begin(); job != jobs.end();) {
    if(job->needs_control && !control_allowed(job->client, job->epoch)) {
      stale.push_back(std::move(*job));
      job = jobs.erase(job);
    } else {
      ++job;
    }
  }
  return stale;
}

InstrumentControl::Job InstrumentControl::outputs_off_job() {
  return {.client = engine_client, .needs_control = false, .run = [this](std::optional<Error> refusal) {
            if(!refusal.has_value()) {
              if(auto const off = call_driver([this] { return instrument->outputs_off(); }); !off.has_value()) {
                // the job has no listener, and an output that stayed on must not pass unnoticed
                log(RFBENCH_LOG_WARNING, instrument->address() + ": outputs_off at a change of control failed: " + off.error().message);
              }
            }
          }};
}

std::expected<ControlEpoch, Error> InstrumentControl::take(ClientId client, bool force) {
  if(auto const refusal = lifecycle_refusal(LifecycleCall::take); refusal.has_value()) {
    return std::unexpected{std::move(*refusal)};
  }
  std::deque<Job> stale;
  // a close between the table test and the lock: the not-yet-accepted races (take, acquire, subscribe) answer WRONG_STATE / null; ABORTED is
  // only for a call the close overtook after it had been queued (its job or waiter is failed with ABORTED in close()).
  std::expected<ControlEpoch, Error> result = std::unexpected{make_error(RFBENCH_ERROR_WRONG_STATE, "the instrument is closing")};
  bool changed_control = false;
  {
    std::scoped_lock const lock{mutex};
    if(!closing) {
      ControlEpoch const before = arbiter->epoch();
      result = arbiter->take(client, force);
      if(result.has_value()) {
        changed_control = arbiter->epoch() != before; // a takeover raised it; claiming an unclaimed instrument kept it
        stale = take_stale_jobs();
        if(changed_control && outputs) {
          jobs.push_front(outputs_off_job()); // the outputs go off before any later request runs
        }
        changed.notify_all();
      }
    }
  }
  for(Job &job : stale) {
    job.run(make_error(not_controller_status, "the control was taken"));
  }
  return result;
}

void InstrumentControl::release(ClientId client) {
  std::deque<Job> stale;
  {
    std::scoped_lock const lock{mutex};
    if(!closing && current_state != LifecycleState::disconnected) { // releasing control of a closing or gone instrument does nothing
      ControlEpoch const before = arbiter->epoch();
      arbiter->release(client);
      if(arbiter->epoch() != before) { // only the controller's release raised it
        stale = take_stale_jobs();     // the released controller's queued changes carried the old epoch and fall away
        if(outputs) {
          jobs.push_front(outputs_off_job());
        }
        changed.notify_all();
      }
    }
  }
  for(Job &job : stale) {
    job.run(make_error(not_controller_status, "the controller released the instrument"));
  }
}

ControlEpoch InstrumentControl::epoch() {
  std::scoped_lock const lock{mutex};
  return arbiter->epoch();
}

template <class T, class Capability, class Run>
void InstrumentControl::queue(ClientId client, LifecycleCall call, std::optional<Capability> InstrumentControl::*offered, bool needs_control,
                              Done<T> done, Run run) {
  if(auto const refusal = lifecycle_refusal(call); refusal.has_value()) { // the transition table answers this call without queueing
    done(std::unexpected{std::move(*refusal)});
    return;
  }
  submit({.client = client,
          .needs_control = needs_control,
          .run = [this, offered, done = std::move(done), run = std::move(run)](std::optional<Error> refusal) mutable {
            if(refusal.has_value()) {
              done(std::unexpected{*std::move(refusal)});
            } else if(!(this->*offered).has_value()) {
              done(std::unexpected{make_error(RFBENCH_ERROR_UNSUPPORTED, "the instrument does not offer the capability")});
            } else {
              done(run());
            }
          }});
}

void InstrumentControl::limits(ClientId client, Done<SpectrumLimits> done) {
  queue(client, LifecycleCall::read, &InstrumentControl::spectrum, false, std::move(done), [this] {
    auto read = call_driver([this] { return spectrum->limits(); });
    if(read.has_value()) {
      read->limits.fields |= RFBENCH_SPECTRUM_TRACE_MODE;
      read->limits.trace_modes =
          (1U << RFBENCH_TRACE_CLEAR_WRITE) | (1U << RFBENCH_TRACE_MAX_HOLD) | (1U << RFBENCH_TRACE_MIN_HOLD) | (1U << RFBENCH_TRACE_AVERAGE);
      read->limits.average_count = {.min = 1.0, .max = max_average_count};
    }
    return read;
  });
}

void InstrumentControl::settings(ClientId client, Done<RfbenchSpectrumSettings> done) {
  queue(client, LifecycleCall::read, &InstrumentControl::spectrum, false, std::move(done), [this] {
    auto applied = call_driver([this] { return spectrum->settings(); });
    note_generation(applied);
    if(applied.has_value()) {
      add_trace_mode(*applied);
    }
    return applied;
  });
}

std::expected<RfbenchSpectrumSettings, Error> InstrumentControl::apply_spectrum(RfbenchSpectrumSettings const &requested) {
  auto driver_request = requested;
  driver_request.fields &= ~static_cast<std::uint64_t>(RFBENCH_SPECTRUM_TRACE_MODE);
  bool const mode_requested = (requested.fields & RFBENCH_SPECTRUM_TRACE_MODE) != 0;
  if(mode_requested && (requested.average_count < 1 || requested.average_count > max_average_count)) {
    return std::unexpected{
        Error{.status = RFBENCH_ERROR_INVALID_ARGUMENT, .field = RFBENCH_SPECTRUM_TRACE_MODE, .message = "average_count is 1 to 1000"}};
  }
  auto applied = call_driver([&] { return driver_request.fields == 0 ? spectrum->settings() : spectrum->configure(driver_request); });
  note_generation(applied);
  if(applied.has_value()) {
    if(mode_requested) {
      trace_mode = requested.trace_mode;
      average_count = requested.average_count;
      restart_hold();
    }
    add_trace_mode(*applied);
  }
  return applied;
}

std::expected<RfbenchSpectrumSettings, Error>
InstrumentControl::read_modify_write(std::move_only_function<std::optional<RfbenchSpectrumSettings>(RfbenchSpectrumSettings const &)> &modify) {
  auto current = call_driver([this] { return spectrum->settings(); });
  note_generation(current);
  if(!current.has_value()) {
    return std::unexpected{current.error()};
  }
  auto const requested = modify(*current);
  if(requested.has_value()) {
    return apply_spectrum(*requested);
  }
  add_trace_mode(*current);
  return current;
}

void InstrumentControl::configure(ClientId client, RfbenchSpectrumSettings const &requested, Done<RfbenchSpectrumSettings> done) {
  queue(client, LifecycleCall::configure, &InstrumentControl::spectrum, true, std::move(done),
        [this, requested] { return apply_spectrum(requested); });
}

void InstrumentControl::update_settings(ClientId client,
                                        std::move_only_function<std::optional<RfbenchSpectrumSettings>(RfbenchSpectrumSettings const &)> modify,
                                        Done<RfbenchSpectrumSettings> done) {
  queue(client, LifecycleCall::configure, &InstrumentControl::spectrum, true, std::move(done),
        [this, modify = std::move(modify)]() mutable { return read_modify_write(modify); });
}

void InstrumentControl::describe_settings(ClientId client, Done<std::vector<SettingDescriptor>> done) {
  queue(client, LifecycleCall::read, &InstrumentControl::device_settings, false, std::move(done),
        [this] { return call_driver([this] { return device_settings->describe(); }); });
}

void InstrumentControl::get_setting(ClientId client, std::string name, Done<Value> done) {
  queue(client, LifecycleCall::read, &InstrumentControl::device_settings, false, std::move(done),
        [this, name = std::move(name)] { return call_driver([&] { return device_settings->get(name); }); });
}

void InstrumentControl::set_setting(ClientId client, std::string name, Value value, Done<Value> done) {
  queue(client, LifecycleCall::configure, &InstrumentControl::device_settings, true, std::move(done),
        [this, name = std::move(name), value]() -> std::expected<Value, Error> {
          SafetyPolicy const safety{max_output_level_dbm};
          auto const descriptors = call_driver([this] { return device_settings->describe(); }); // the flags of the name decide whether safety applies
          if(!descriptors.has_value()) {
            return std::unexpected{descriptors.error()};
          }
          auto const found = std::ranges::find(descriptors.value(), name, &SettingDescriptor::name);
          bool const is_output = found != descriptors->end() && (found->flags & RFBENCH_SETTING_OUTPUT) != 0;
          // the level a device setting carries is the instrument's own: the signal source's, which a switch of this instrument shares
          auto const output_level = [this] -> std::expected<double, Error> {
            if(!source.has_value()) {
              return std::unexpected{make_error(RFBENCH_ERROR_UNSUPPORTED, "the instrument has no signal source to read a level from")};
            }
            auto const current = call_driver([this] { return source->settings(); });
            if(!current.has_value()) {
              return std::unexpected{current.error()};
            }
            return current->level_dbm;
          };
          // the request and the applied state go through the same rules as a source configure; a value whose on state the engine
          // cannot tell (choice, text) counts as switching on
          auto const refuse = [&](RfbenchValueType type, bool on, double number) -> std::optional<Error> {
            if(type == RFBENCH_VALUE_BOOL) {
              return on ? safety.switch_on_level(output_level(), 0, name) : std::optional<Error>{};
            }
            if(type == RFBENCH_VALUE_NUMBER || type == RFBENCH_VALUE_INTEGER) {
              return safety.requested_level(number, 0, name);
            }
            return safety.switch_on_level(output_level(), 0, name);
          };
          if(is_output) {
            if(auto const refusal =
                   refuse(value.type, value.boolean, value.type == RFBENCH_VALUE_INTEGER ? static_cast<double>(value.integer) : value.number);
               refusal.has_value()) {
              return std::unexpected{std::move(*refusal)};
            }
          }
          output_asked =
              is_output && !(value.type == RFBENCH_VALUE_BOOL && !value.boolean); // an OUTPUT set, which may switch modes, asked for its output
          auto applied = call_driver([&] { return device_settings->set(name, value); });
          if(is_output && applied.has_value()) {
            if(auto const refusal = refuse(applied->type, applied->boolean,
                                           applied->type == RFBENCH_VALUE_INTEGER ? static_cast<double>(applied->integer) : applied->number);
               refusal.has_value()) {
              if(auto const off = call_driver([this] { return instrument->outputs_off(); }); !off.has_value()) {
                log(RFBENCH_LOG_WARNING, instrument->address() + ": outputs_off after an applied over-limit setting failed: " + off.error().message);
              }
              return std::unexpected{std::move(*refusal)};
            }
          }
          if(spectrum.has_value()) {
            note_generation(
                call_driver([this] { return spectrum->settings(); })); // a setting may restart the sweep: later traces carry the new generation
          }
          return applied;
        });
}

void InstrumentControl::source_limits(ClientId client, Done<RfbenchSignalSourceLimits> done) {
  queue(client, LifecycleCall::read, &InstrumentControl::source, false, std::move(done),
        [this] { return call_driver([this] { return source->limits(); }); });
}

void InstrumentControl::source_settings(ClientId client, Done<RfbenchSignalSourceSettings> done) {
  queue(client, LifecycleCall::read, &InstrumentControl::source, false, std::move(done),
        [this] { return call_driver([this] { return source->settings(); }); });
}

void InstrumentControl::configure_source(ClientId client, RfbenchSignalSourceSettings const &requested, Done<RfbenchSignalSourceSettings> done) {
  queue(client, LifecycleCall::configure, &InstrumentControl::source, true, std::move(done),
        [this, requested] -> std::expected<RfbenchSignalSourceSettings, Error> {
          SafetyPolicy const safety{max_output_level_dbm};
          auto const refuse = [&](std::string const &message) {
            return std::unexpected{Error{.status = safety_limit_status, .field = RFBENCH_SOURCE_LEVEL, .message = message}};
          };
          bool const sets_level = (requested.fields & RFBENCH_SOURCE_LEVEL) != 0;
          if(sets_level) {
            if(auto const refusal = safety.requested_level(requested.level_dbm, RFBENCH_SOURCE_LEVEL, "level_dbm"); refusal.has_value()) {
              return std::unexpected{std::move(*refusal)};
            }
          }
          if((requested.fields & RFBENCH_SOURCE_OUTPUT) != 0 && requested.output_on && !sets_level) {
            auto const current = call_driver([this] { return source->settings(); });
            auto const level = current.has_value() ? std::expected<double, Error>{current->level_dbm} : std::unexpected{current.error()};
            if(auto const refusal = safety.switch_on_level(level, RFBENCH_SOURCE_LEVEL, "the source's output"); refusal.has_value()) {
              return std::unexpected{std::move(*refusal)};
            }
          }
          output_asked =
              (requested.fields & RFBENCH_SOURCE_OUTPUT) != 0 && requested.output_on; // a mode switch inside this configure keeps its asked output
          auto applied = call_driver([&] { return requested.fields == 0 ? source->settings() : source->configure(requested); });
          if(applied.has_value() && applied->output_on && safety.applied_exceeds(applied->level_dbm)) {
            if(auto const off = call_driver([this] { return instrument->outputs_off(); }); !off.has_value()) {
              log(RFBENCH_LOG_WARNING, instrument->address() + ": outputs_off after an applied over-limit level failed: " + off.error().message);
            }
            return refuse(fmt::format("the source applied {:g} dBm, above the safety limit of {:g} dBm, so its outputs were switched off",
                                      applied->level_dbm, safety.limit()));
          }
          return applied;
        });
}

void InstrumentControl::outputs_off(Done<void> done) {
  if(auto const refusal = lifecycle_refusal(LifecycleCall::outputs_off); refusal.has_value()) {
    done(std::unexpected{std::move(*refusal)});
    return;
  }
  submit({.client = engine_client, .run = [this, done = std::move(done)](std::optional<Error> refusal) mutable {
            if(refusal.has_value()) {
              done(std::unexpected{*std::move(refusal)});
            } else {
              done(call_driver([this] { return instrument->outputs_off(); }));
            }
          }});
}

void InstrumentControl::set_max_output_level(double level_dbm) noexcept { max_output_level_dbm = level_dbm; }

double InstrumentControl::max_output_level() const noexcept { return max_output_level_dbm; }

bool InstrumentControl::has_outputs() const noexcept { return outputs; }

std::size_t InstrumentControl::pool_leased_bytes() const noexcept { return pool.leased_bytes(); }

void InstrumentControl::acquire(ClientId client, std::chrono::nanoseconds timeout, Done<std::shared_ptr<Result const>> done) {
  if(timeout < std::chrono::nanoseconds::zero()) {
    done(std::unexpected{make_error(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative")});
    return;
  }
  if(auto const refusal = lifecycle_refusal(LifecycleCall::acquire); refusal.has_value()) { // the table answers a refused acquire at once
    done(std::unexpected{std::move(*refusal)});
    return;
  }
  {
    std::scoped_lock const lock{mutex};
    if(!closing) {
      waiters.push_back(
          {.client = client, .deadline = std::chrono::steady_clock::now() + std::min(timeout, longest_timeout), .done = std::move(done)});
      changed.notify_all();
      return;
    }
  }
  done(std::unexpected{make_error(RFBENCH_ERROR_WRONG_STATE, "the instrument is closing")}); // the close came between the test and the queue
}

std::shared_ptr<Subscriber> InstrumentControl::add_subscriber(Subscriber::Policy policy, std::size_t capacity) {
  if(lifecycle_rule(current_state, LifecycleCall::subscribe).outcome != RFBENCH_OK) {
    return nullptr; // the table refuses a subscribe on a closed, closing or disconnected instrument
  }
  std::scoped_lock const lock{mutex};
  if(closing) {
    return nullptr; // a close came between the test and the lock: the queue would never be fed
  }
  auto subscriber = std::make_shared<Subscriber>(policy, capacity);
  queues.push_back(subscriber);
  changed.notify_all();
  return subscriber;
}

void InstrumentControl::remove_subscriber(std::shared_ptr<Subscriber> const &subscriber) {
  std::scoped_lock const lock{mutex};
  std::erase_if(queues, [&](std::weak_ptr<Subscriber> const &queue) { return queue.expired() || queue.lock() == subscriber; });
}

void InstrumentControl::abort() {
  std::vector<Waiter> waiting;
  {
    std::scoped_lock const lock{mutex};
    mark_running_aborted();
    waiting.swap(waiters);
    changed.notify_all();
  }
  for(Waiter &waiter : waiting) {
    waiter.done(std::unexpected{make_error(RFBENCH_ERROR_ABORTED, "aborted")});
  }
}

void InstrumentControl::abort(ClientId client) {
  std::deque<Job> refused;
  std::vector<Waiter> waiting;
  {
    std::scoped_lock const lock{mutex};
    refused = take_client(jobs, client);
    waiting = take_client(waiters, client);
    if(running_client == client) {
      mark_running_aborted();
    }
    changed.notify_all();
  }
  for(Job &job : refused) {
    job.run(make_error(RFBENCH_ERROR_ABORTED, "aborted"));
  }
  for(Waiter &waiter : waiting) {
    waiter.done(std::unexpected{make_error(RFBENCH_ERROR_ABORTED, "aborted")});
  }
}

void InstrumentControl::close() {
  std::call_once(closed, [this] {
    std::deque<Job> refused;
    std::vector<Waiter> waiting;
    {
      std::scoped_lock const lock{mutex};
      closing = true;
      refused.swap(jobs);
      waiting.swap(waiters);
      mark_running_aborted();
      changed.notify_all();
    }
    set_state(LifecycleState::closing); // Closing from here on, also out of Disconnected; the listener runs without the mutex held
    Error const error = make_error(RFBENCH_ERROR_ABORTED, "the instrument is closed");
    for(Job &job : refused) {
      job.run(error);
    }
    for(Waiter &waiter : waiting) {
      waiter.done(std::unexpected{error});
    }
    control.join();
    aborter.request_stop();
    aborter.join();
    if(outputs && !device_gone) { // every output goes off at close, before the driver closes the instrument; a device gone meanwhile is not reached
      if(auto const off = instrument->outputs_off(); !off.has_value()) {
        log(RFBENCH_LOG_WARNING, instrument->address() + ": outputs_off at close failed: " + off.error().message); // no listener here
      }
    }
    spectrum.reset();
    device_settings.reset();
    source.reset();
    instrument.reset();
    set_state(LifecycleState::closed); // any state may reach Closed
  });
}

std::expected<ControlEpoch, Error> ExclusiveControl::take(ClientId client, bool force) {
  if(owner.has_value() && owner != client) {
    if(!force) {
      return std::unexpected{make_error(RFBENCH_ERROR_IN_USE, "another client has control of the instrument")};
    }
    ++current_epoch; // a takeover: the old controller's queued changes carry the old epoch
  }
  owner = client;
  return current_epoch;
}

void ExclusiveControl::release(ClientId client) {
  if(owner == client) {
    owner.reset();
    ++current_epoch; // the released controller's queued changes carry the old epoch
  }
}

bool ExclusiveControl::may_configure(ClientId client) const { return !owner.has_value() || owner == client; }

ControlEpoch ExclusiveControl::epoch() const noexcept { return current_epoch; }

} // namespace rfbench
