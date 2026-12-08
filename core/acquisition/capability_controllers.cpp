#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <complex>
#include <expected>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

#include <fmt/format.h>

#include "rfbench/driver.hpp"
#include "rfbench/instrument_control.hpp"

// The capability controllers: one class per section, each with its queueing of the class calls and, for the streaming classes, its
// round() that takes a result from the driver. Everything they share — the request queue, the epoch, the lifecycle, the watchdog, the
// driver-call wrapper, the pool and the safety limit — is the core's (instrument_control.cpp). A class touches another's state only
// through the core's typed accessors, and only where the engine owes it that: a device setting reads the signal source's level for the
// safety rules and reloads the spectrum's generation after a change.

namespace rfbench {

namespace {

using namespace std::chrono_literals;

constexpr std::chrono::nanoseconds longest_timeout = std::chrono::hours{24 * 365}; // a longer acquire timeout waits as long
constexpr std::uint32_t default_trace_points = 1001;                               // the points a block is sized for before the first trace is known
constexpr std::uint32_t max_trace_points = 1U << 24U;                              // what a driver may ask for with BUFFER_TOO_SMALL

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

/**
 * The bytes of a block that holds a trace of this many points, two F32 channels: the levels and the negative peaks.
 *
 * @param points the points per channel
 *
 * @return the bytes
 */
[[nodiscard]] constexpr std::size_t trace_block_bytes(std::uint32_t points) noexcept { return static_cast<std::size_t>(points) * 2U * sizeof(float); }

/**
 * The bytes of a block that holds one CF32 single-channel IQ block of this many samples.
 *
 * @param samples the samples
 *
 * @return the bytes
 */
[[nodiscard]] constexpr std::size_t iq_block_bytes(std::uint32_t samples) noexcept {
  return static_cast<std::size_t>(samples) * sizeof(std::complex<float>);
}

/**
 * The steady clock moment that is now plus this delay.
 *
 * @param delay the pause
 *
 * @return the moment
 */
[[nodiscard]] std::chrono::steady_clock::time_point later(std::chrono::nanoseconds delay) { return std::chrono::steady_clock::now() + delay; }

/**
 * The error a round returns when this slice passes without a result: TIMEOUT, which the scheduler continues on without failing anyone.
 *
 * @return the error
 */
[[nodiscard]] Error pass_round() { return make_error(RFBENCH_ERROR_TIMEOUT, "no result in this slice"); }

} // namespace

std::expected<void, Error> CapabilityController::switch_outputs_off() {
  return call_driver([this] { return core.instrument->outputs_off(); });
}

std::expected<void, Error> CapabilityController::switch_outputs_off_in_round() {
  extend_watchdog(default_call_budget); // switching off may leave a mode, a call of its own and not the round's slice
  return core.instrument->outputs_off();
}

// ---- the streaming base: queues, acquires, delivery and the scheduler hooks ----

std::shared_ptr<Subscriber> StreamingController::add_subscriber(Subscriber::Policy policy, std::size_t capacity) {
  if(lifecycle_rule(core.current_state, LifecycleCall::subscribe).outcome != RFBENCH_OK) {
    return nullptr; // the table refuses a subscribe on a closed, closing, hung or disconnected instrument
  }
  std::scoped_lock const lock{core.mutex};
  if(core.closing) {
    return nullptr; // a close came between the test and the lock: the queue would never be fed
  }
  auto subscriber = std::make_shared<Subscriber>(policy, capacity);
  queues.push_back(subscriber);
  ++core.arrivals; // the scheduler's sleep wakes on the counter, not on the level, so an arrival cannot net away
  core.changed.notify_all();
  return subscriber;
}

void StreamingController::remove_subscriber(std::shared_ptr<Subscriber> const &subscriber) {
  std::scoped_lock const lock{core.mutex};
  std::erase_if(queues, [&](std::weak_ptr<Subscriber> const &queue) { return queue.expired() || queue.lock() == subscriber; });
}

void StreamingController::acquire(ClientId client, std::chrono::nanoseconds timeout, Done<std::shared_ptr<Result const>> done) {
  if(timeout < std::chrono::nanoseconds::zero()) {
    done(std::unexpected{make_error(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative")});
    return;
  }
  if(auto const refusal = refusal_for(LifecycleCall::acquire); refusal.has_value()) { // the table answers a refused acquire at once
    done(std::unexpected{std::move(*refusal)});
    return;
  }
  std::optional<Error> refuse; // the answer for an acquire the instrument will not serve, delivered off the core lock: a callback may
  bool queued = false;         // re-enter the control, and it must find the lock free
  {
    std::scoped_lock const lock{core.mutex};
    if(!active()) { // an inactive capability's acquire fails at once, it is not polled (review §3.6 pt 1)
      refuse = make_error(RFBENCH_ERROR_WRONG_MODE, class_name + " is not active in the instrument's mode");
    } else if(core.closing) { // the close came between the test and the queue
      refuse = make_error(RFBENCH_ERROR_WRONG_STATE, "the instrument is closing");
    } else {
      waiters.push_back(
          {.client = client, .deadline = std::chrono::steady_clock::now() + std::min(timeout, longest_timeout), .done = std::move(done)});
      ++core.arrivals; // the scheduler's sleep wakes on the counter, not on the level, so an arrival cannot net away
      core.changed.notify_all();
      queued = true;
    }
  }
  if(!queued) {
    done(std::unexpected{std::move(*refuse)});
  }
}

void StreamingController::deliver(Result &&result) {
  if(core.hung) {
    return; // a round that returned late from a hung instrument delivers nothing: the verdict already answered every wait and queue
  }
  if(gap_pending) {
    result.header.flags |= RFBENCH_RESULT_GAP; // every consumer sees that a result was dropped before this one
    gap_pending = false;
  }
  auto const shared_result = std::make_shared<Result const>(std::move(result));
  std::vector<Waiter> served;
  std::vector<std::shared_ptr<Subscriber>> receivers;
  {
    std::scoped_lock const lock{core.mutex};
    served.swap(waiters);
    for(auto const &queue : queues) {
      if(auto const alive = queue.lock(); alive != nullptr) {
        receivers.push_back(alive);
      }
    }
  }
  for(auto const &queue : receivers) {
    queue->publish(shared_result);
  }
  core.changed.notify_all();
  for(Waiter &waiter : served) {
    waiter.done(shared_result);
  }
}

void StreamingController::fail_waiters(Error error) {
  std::vector<Waiter> served;
  {
    std::scoped_lock const lock{core.mutex};
    served = take_all_waiters();
  }
  for(Waiter &waiter : served) {
    waiter.done(std::unexpected{error});
  }
}

bool StreamingController::can_stream() const {
  return !core.device_gone && !core.hung && core.current_state != LifecycleState::disconnected && active();
}

bool StreamingController::wanted() const { return !waiters.empty() || has_live_queues(); }

bool StreamingController::has_live_queues() const {
  return std::ranges::any_of(queues, [](std::weak_ptr<Subscriber> const &queue) { return !queue.expired(); });
}

bool StreamingController::needs_attention(std::chrono::steady_clock::time_point now) const {
  if(!can_stream()) {
    return !waiters.empty(); // the scheduler's next pass answers them with WRONG_MODE or DISCONNECTED
  }
  if(now >= retry_time) {
    return wanted(); // the round the scheduler may take now is the work
  }
  return std::ranges::any_of(waiters, [&](Waiter const &waiter) { return waiter.deadline <= now; }); // in the pause, only timeouts are due
}

void StreamingController::purge_queues() {
  std::erase_if(queues, [](std::weak_ptr<Subscriber> const &queue) { return queue.expired(); });
}

std::optional<std::pair<Error, std::vector<StreamingController::Waiter>>>
StreamingController::take_failed(std::chrono::steady_clock::time_point now) {
  if(waiters.empty()) {
    return std::nullopt;
  }
  if(can_stream()) {
    std::vector<Waiter> expired;
    std::erase_if(waiters, [&](Waiter &waiter) {
      if(waiter.deadline > now) {
        return false;
      }
      expired.push_back(std::move(waiter));
      return true;
    });
    if(expired.empty()) {
      return std::nullopt;
    }
    return std::pair{make_error(RFBENCH_ERROR_TIMEOUT, "no " + class_name + " result within the timeout"), std::move(expired)};
  }
  Error const error = active() ? make_error(RFBENCH_ERROR_DISCONNECTED, "the instrument is disconnected")
                               : make_error(RFBENCH_ERROR_WRONG_MODE, class_name + " is not active in the instrument's mode");
  return std::pair{error, take_all_waiters()};
}

std::vector<StreamingController::Waiter> StreamingController::take_all_waiters() {
  std::vector<Waiter> served;
  served.swap(waiters);
  return served;
}

std::vector<StreamingController::Waiter> StreamingController::take_waiters(ClientId client) {
  std::vector<Waiter> taken;
  std::vector<Waiter> kept;
  for(Waiter &waiter : waiters) {
    (waiter.client == client ? taken : kept).push_back(std::move(waiter));
  }
  waiters = std::move(kept);
  return taken;
}

std::optional<std::chrono::steady_clock::time_point> StreamingController::next_wake(std::chrono::steady_clock::time_point now) const {
  std::ignore = now; // every wake this reports is an absolute moment: the pause end and the waiter deadlines
  std::optional<std::chrono::steady_clock::time_point> wake;
  auto const keep_earlier = [&](std::chrono::steady_clock::time_point candidate) {
    if(!wake.has_value() || candidate < *wake) {
      wake = candidate;
    }
  };
  for(Waiter const &waiter : waiters) {
    keep_earlier(waiter.deadline);
  }
  if(can_stream() && wanted()) {
    keep_earlier(retry_time);
  }
  return wake;
}

void StreamingController::tick() {
  if(start_pending()) { // a start that needs more room than a slice runs in a wrapped call of its own, so the round keeps its floor
    if(auto const started = core.call_driver([this] { return start_sweep(); }, LifecycleState::streaming, default_call_budget);
       !started.has_value()) {
      if(started.error().status != RFBENCH_ERROR_ABORTED) {
        log(RFBENCH_LOG_WARNING, address() + ": " + class_name + " stream start failed: " + started.error().message);
        retry_time = later(failed_round_pause);
      }
      fail_waiters(started.error()); // like a failed round: nobody waits through a start that the driver refused
      return;
    }
  }
  auto outcome = core.call_driver([this] { return round(); }, LifecycleState::streaming, acquire_slice);
  if(!outcome.has_value()) { // the round or the wrapper failed; TIMEOUT means the round passed this slice
    if(outcome.error().status == RFBENCH_ERROR_TIMEOUT) {
      return;
    }
    if(outcome.error().status != RFBENCH_ERROR_ABORTED) {
      log(RFBENCH_LOG_WARNING, address() + ": " + class_name + " acquire failed: " + outcome.error().message);
      retry_time = later(failed_round_pause);
    }
    // A round dropped by abort answers its waiters with ABORTED; one that arrived after the abort is answered too rather than held for a
    // round the aborter just cancelled. The dropped trace is not a gap: the pool block was never a result anyone was promised.
    fail_waiters(outcome.error());
    return;
  }
  deliver(std::move(*outcome));
}

} // namespace rfbench
namespace rfbench {

// ---- spectrum.v1 ----

SpectrumController::SpectrumController(InstrumentControl &owner, Spectrum capability, std::uint32_t index, bool native_instance)
    : StreamingController{owner, RFBENCH_SPECTRUM_V1, index}, handle{capability}, native{native_instance} {}

bool SpectrumController::active() const {
  // an instrument whose spectrum the engine derives from IQ streams only while iq.v1 and its instance are active, and the derived
  // instance carries the IQ instance's flag (the host gives it)
  return class_active(native ? RFBENCH_SPECTRUM_V1 : RFBENCH_IQ_V1) && instance_active;
}

void SpectrumController::load_at_open() {
  if(!active()) {
    return; // an inactive class streams nothing; its generation arrives with the first configure after the mode switch
  }
  note_generation(call_driver([this] { return handle->settings(); }, LifecycleState::opening),
                  LifecycleState::opening); // the Opening state of the lifecycle
}

bool SpectrumController::start_pending() const noexcept { return native && sweep_starting && handle.has_value() && handle->has_start(); }

std::expected<void, Error> SpectrumController::start_sweep() {
  auto const on = handle->start();
  if(on.has_value()) {
    sweep_starting = false; // the next start comes with the next configure or settings read that may halt the sweep
  }
  return on;
}

void SpectrumController::pause_stream() {
  if(handle.has_value()) {
    std::ignore = call_driver([this] {
      handle->stop(); // the IQ stream this instance's acquires started; stopping a stopped stream does nothing
      return std::expected<void, Error>{};
    });
  }
  derived_running = false; // the next active round starts a fresh stream
}

void SpectrumController::note_generation(std::expected<RfbenchSpectrumSettings, Error> const &applied, LifecycleState during) {
  if(applied.has_value()) {
    generation = applied->settings_generation;
  } else if(auto const read = call_driver([this] { return handle->settings(); }, during); read.has_value()) {
    generation = read->settings_generation; // a failed call may have changed settings too
  }
  sweep_starting = true; // a settings read, and a configure that reached the driver, may have halted the sweep behind the engine's back
}

void SpectrumController::reload_generation() {
  note_generation(call_driver([this] { return handle->settings(); }));
}

void SpectrumController::add_trace_mode(RfbenchSpectrumSettings &applied) const {
  applied.fields |= RFBENCH_SPECTRUM_TRACE_MODE;
  applied.trace_mode = trace_mode;
  applied.average_count = average_count;
}

void SpectrumController::restart_hold() {
  peaks = {};
  negatives = {};
}

void SpectrumController::fold(Accumulator &held, std::span<float> levels) const {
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

void SpectrumController::apply_trace_mode(PooledTrace &pooled) {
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

std::expected<PooledTrace, Error> SpectrumController::acquire_round() {
  std::size_t const bytes = trace_block_bytes(last_trace_points != 0 ? last_trace_points : default_trace_points);
  auto block = pool().try_acquire(bytes);
  if(!static_cast<bool>(block)) {
    gap_pending = true; // the trace goes to no one and the next one tells with a GAP
    retry_time = later(pool_retry_pause);
    return std::unexpected{make_error(RFBENCH_ERROR_TIMEOUT, "the buffer pool is exhausted")};
  }
  auto pooled = handle->acquire_into(acquire_slice, std::move(block));
  if(!pooled.has_value() && pooled.error().error.status == RFBENCH_ERROR_BUFFER_TOO_SMALL) {
    std::uint32_t const needed = pooled.error().points_needed;
    if(needed <= max_trace_points) {
      std::size_t const bigger = trace_block_bytes(needed);
      if(auto grown = pool().try_acquire(bigger); static_cast<bool>(grown)) {
        last_trace_points = needed;     // the next block is sized for this trace already
        extend_watchdog(acquire_slice); // the second acquire is a full slice's work on top of the first one the round budget measured
        pooled = handle->acquire_into(acquire_slice, std::move(grown));
      } else {
        gap_pending = true;
        retry_time = later(pool_retry_pause);
        return std::unexpected{make_error(RFBENCH_ERROR_TIMEOUT, "the buffer pool cannot hold the trace")};
      }
    }
  }
  if(!pooled.has_value()) {
    return std::unexpected{std::move(pooled).error().error};
  }
  return std::move(pooled).value();
}

std::expected<Result, Error> SpectrumController::round() {
  if(!native) {
    // the derived spectrum's acquire starts the IQ stream and retunes segments inside this round: those driver calls are the work of
    // the round and get the budget of a call, not the one slice the round is timed with. A native driver whose start needs that room
    // declares it and gets a wrapped call of its own before the round, through start_pending and start_sweep.
    extend_watchdog(default_call_budget);
    derived_running = true; // the round may start the IQ stream inside acquire, so a pause must stop it until a later round runs it again
  }
  auto pooled = acquire_round();
  if(!pooled.has_value()) {
    if(pooled.error().status == RFBENCH_ERROR_TIMEOUT) {
      return std::unexpected{pass_round()}; // the trace is not complete yet, or the pool has no block: the next slice continues
    }
    return std::unexpected{pooled.error()};
  }
  if(pooled->trace.settings_generation != generation) {
    log(RFBENCH_LOG_DEBUG, address() + ": dropped a trace of settings generation " + std::to_string(pooled->trace.settings_generation) +
                               ", the current one is " + std::to_string(generation));
    extend_watchdog(default_call_budget); // the settings read is a call of its own inside the round
    if(auto const read = handle->settings(); read.has_value()) {
      generation = read->settings_generation; // the settings may have changed without a configure
    }
    sweep_starting = true; // a settings read may halt the sweep at the driver: the next round begins with its start call
    return std::unexpected{pass_round()};
  }
  apply_trace_mode(*pooled);
  last_trace_points = pooled->trace.points;
  return make_spectrum_result(RFBENCH_SPECTRUM_V1, index(), pooled->trace, pooled->applied, std::move(pooled->block));
}

std::expected<RfbenchSpectrumSettings, Error> SpectrumController::apply_spectrum(RfbenchSpectrumSettings const &requested) {
  auto driver_request = requested;
  driver_request.fields &= ~static_cast<std::uint64_t>(RFBENCH_SPECTRUM_TRACE_MODE);
  bool const mode_requested = (requested.fields & RFBENCH_SPECTRUM_TRACE_MODE) != 0;
  if(mode_requested && (requested.average_count < 1 || requested.average_count > max_average_count)) {
    return std::unexpected{
        Error{.status = RFBENCH_ERROR_INVALID_ARGUMENT, .field = RFBENCH_SPECTRUM_TRACE_MODE, .message = "average_count is 1 to 1000"}};
  }
  auto applied = call_driver([&] { return driver_request.fields == 0 ? handle->settings() : handle->configure(driver_request); });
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
SpectrumController::read_modify_write(std::move_only_function<std::optional<RfbenchSpectrumSettings>(RfbenchSpectrumSettings const &)> &modify) {
  auto current = call_driver([this] { return handle->settings(); });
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

void SpectrumController::limits(ClientId client, Done<SpectrumLimits> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done), [this] {
    auto read = call_driver([this] { return handle->limits(); });
    if(read.has_value()) {
      read->limits.fields |= RFBENCH_SPECTRUM_TRACE_MODE;
      read->limits.trace_modes =
          (1U << RFBENCH_TRACE_CLEAR_WRITE) | (1U << RFBENCH_TRACE_MAX_HOLD) | (1U << RFBENCH_TRACE_MIN_HOLD) | (1U << RFBENCH_TRACE_AVERAGE);
      read->limits.average_count = {.min = 1.0, .max = max_average_count};
    }
    return read;
  });
}

void SpectrumController::settings(ClientId client, Done<RfbenchSpectrumSettings> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done), [this] {
    auto applied = call_driver([this] { return handle->settings(); });
    note_generation(applied);
    if(applied.has_value()) {
      add_trace_mode(*applied);
    }
    return applied;
  });
}

void SpectrumController::configure(ClientId client, RfbenchSpectrumSettings const &requested, Done<RfbenchSpectrumSettings> done) {
  queue_job(client, LifecycleCall::configure, true, std::move(done), [this, requested] { return apply_spectrum(requested); });
}

void SpectrumController::update_settings(ClientId client,
                                         std::move_only_function<std::optional<RfbenchSpectrumSettings>(RfbenchSpectrumSettings const &)> modify,
                                         Done<RfbenchSpectrumSettings> done) {
  queue_job(client, LifecycleCall::configure, true, std::move(done),
            [this, modify = std::move(modify)]() mutable { return read_modify_write(modify); });
}

} // namespace rfbench
namespace rfbench {

// ---- iq.v1 ----

IqController::IqController(InstrumentControl &owner, Iq capability, std::uint32_t index)
    : StreamingController{owner, RFBENCH_IQ_V1, index}, handle{capability} {}

std::expected<Result, Error> IqController::round() {
  if(!generation_known) {
    extend_watchdog(default_call_budget); // the settings read is a call of its own, with a call's budget, not the round's slice
    auto const read = handle->settings(); // inside the wrapped call: the watchdog and abort cover the whole round
    if(!read.has_value()) {
      return std::unexpected{read.error()};
    }
    generation = read->settings_generation;
    generation_known = true;
  }
  if(!started) {
    extend_watchdog(default_call_budget); // starting a stream (an RSA run plus its stream setup) is slow on healthy devices too
    auto const on = handle->start();
    if(!on.has_value()) {
      return std::unexpected{on.error()};
    }
    started = true;
  }
  auto block = pool().try_acquire(iq_block_bytes(block_samples));
  if(!static_cast<bool>(block)) {
    gap_pending = true; // the block goes to no one and the next one tells with a GAP
    retry_time = later(pool_retry_pause);
    return std::unexpected{pass_round()};
  }
  auto filled = handle->read(acquire_slice, std::move(block)); // the host closes it into a result over the same block
  if(!filled.has_value()) {
    if(filled.error().status == RFBENCH_ERROR_TIMEOUT) {
      return std::unexpected{pass_round()}; // no samples yet: the next slice continues
    }
    if(filled.error().status == RFBENCH_ERROR_INVALID_ARGUMENT) {
      started = false; // the stream is gone at the driver: start again for the next round
    }
    return std::unexpected{filled.error()};
  }
  if(filled->header.settings_generation != generation) {
    extend_watchdog(default_call_budget); // the settings read is a call of its own inside the round
    if(auto const read = handle->settings(); read.has_value()) {
      generation = read->settings_generation; // the settings may have changed without a configure
    }
    return std::unexpected{pass_round()};
  }
  return std::move(*filled);
}

void IqController::pause_stream() {
  if(!started) {
    return;
  }
  if(handle.has_value()) {
    if(auto const off = call_driver([this] {
         handle->stop();
         return std::expected<void, Error>{};
       });
       !off.has_value() && off.error().status != RFBENCH_ERROR_DISCONNECTED && off.error().status != RFBENCH_ERROR_ABORTED) {
      log(RFBENCH_LOG_WARNING, address() + ": stopping the idle iq.v1 stream failed: " + off.error().message);
    }
  }
  started = false; // from here the next round starts the stream again, so reactivation begins on a fresh stream
}

void IqController::stop_stream() noexcept {
  if(started && handle.has_value()) {
    handle->stop();
  }
  started = false;
}

void IqController::limits(ClientId client, Done<RfbenchIqLimits> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done), [this] { return call_driver([this] { return handle->limits(); }); });
}

void IqController::settings(ClientId client, Done<RfbenchIqSettings> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done), [this] {
    auto applied = call_driver([this] { return handle->settings(); });
    if(applied.has_value()) {
      generation = applied->settings_generation;
      generation_known = true;
    }
    return applied;
  });
}

void IqController::configure(ClientId client, RfbenchIqSettings const &requested, Done<RfbenchIqSettings> done) {
  queue_job(client, LifecycleCall::configure, true, std::move(done), [this, requested]() -> std::expected<RfbenchIqSettings, Error> {
    auto applied = call_driver([&] { return handle->configure(requested); });
    if(applied.has_value()) {
      generation = applied->settings_generation; // a configure restarts the stream at the driver and drops older samples
      generation_known = true;
    } else {
      generation_known = false; // a failed call may have changed the settings; the next round reads them
    }
    return applied;
  });
}

// ---- waveform.v1 ----

WaveformController::WaveformController(InstrumentControl &owner, Waveform capability, std::uint32_t index)
    : StreamingController{owner, RFBENCH_WAVEFORM_V1, index}, handle{capability} {}

std::expected<Result, Error> WaveformController::round() {
  if(!cached.has_value()) {
    extend_watchdog(default_call_budget); // the settings read is a call of its own, with a call's budget, not the round's slice
    auto read = handle->settings();       // inside the wrapped call
    if(!read.has_value()) {
      return std::unexpected{read.error()};
    }
    std::size_t const bytes = waveform_record_bytes(read->settings, sample_bytes(read->settings.format));
    if(bytes == 0) {
      return std::unexpected{make_error(RFBENCH_ERROR_INTERNAL, "the waveform settings name no record to take")};
    }
    generation = read->settings.settings_generation;
    record_bytes = bytes;
    cached = std::move(read).value();
    armed = false;
  }
  auto block = pool().try_acquire(record_bytes);
  if(!static_cast<bool>(block)) {
    gap_pending = true; // the record goes to no one and the next one tells with a GAP
    retry_time = later(pool_retry_pause);
    return std::unexpected{pass_round()};
  }
  if(!armed && cached->settings.trigger.mode == RFBENCH_TRIGGER_MODE_SINGLE) {
    extend_watchdog(default_call_budget); // arming is a driver call of its own inside the round
    auto const on = handle->arm();        // a SINGLE fires once; it is armed again after each settings load
    if(!on.has_value()) {
      return std::unexpected{on.error()};
    }
    armed = true;
  }
  auto pooled = handle->acquire_into(acquire_slice, std::move(block));
  if(!pooled.has_value()) {
    if(pooled.error().status == RFBENCH_ERROR_TIMEOUT) {
      return std::unexpected{pass_round()}; // the record is not complete yet: the next slice continues
    }
    if(pooled.error().status == RFBENCH_ERROR_BUFFER_TOO_SMALL) {
      cached.reset(); // the settings moved on since the cache; the next round sizes the block from the fresh ones
      return std::unexpected{pass_round()};
    }
    if(pooled.error().status == RFBENCH_ERROR_INVALID_ARGUMENT) {
      armed = false; // a SINGLE that fired or was never armed: the next round arms again
      return std::unexpected{pass_round()};
    }
    return std::unexpected{pooled.error()};
  }
  if(pooled->record.settings_generation != generation) {
    cached.reset(); // the settings may have changed without a configure; the next round reloads them
    return std::unexpected{pass_round()};
  }
  return make_waveform_result(RFBENCH_WAVEFORM_V1, index(), pooled->record, std::move(pooled->applied.channels),
                              std::move(pooled->channel_of_position), std::move(pooled->segment_flags), std::move(pooled->segment_times),
                              std::move(pooled->block));
}

void WaveformController::limits(ClientId client, Done<RfbenchWaveformLimits> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done), [this] { return call_driver([this] { return handle->limits(); }); });
}

void WaveformController::settings(ClientId client, Done<WaveformSettings> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done), [this] { return call_driver([this] { return handle->settings(); }); });
}

void WaveformController::configure(ClientId client, RfbenchWaveformSettings const &requested, Done<WaveformSettings> done) {
  queue_job(client, LifecycleCall::configure, true, std::move(done), [this, requested]() -> std::expected<WaveformSettings, Error> {
    auto applied = call_driver([&] { return handle->configure(requested); });
    cached.reset(); // the record may have changed shape, and a trigger request restarts the arming
    return applied;
  });
}

// ---- power_sensor.v1 ----

PowerSensorController::PowerSensorController(InstrumentControl &owner, PowerSensor capability, std::uint32_t index)
    : StreamingController{owner, RFBENCH_POWER_SENSOR_V1, index}, handle{capability} {}

std::expected<Result, Error> PowerSensorController::round() {
  auto filled = handle->read(acquire_slice); // a reading carries no block, so the pool is not involved
  if(!filled.has_value()) {
    if(filled.error().status == RFBENCH_ERROR_TIMEOUT) {
      return std::unexpected{pass_round()}; // the sensor delivers none yet: the next slice continues
    }
    return std::unexpected{filled.error()};
  }
  if(!generation_known) {
    generation = filled->header.settings_generation;
    generation_known = true;
  } else if(filled->header.settings_generation != generation) {
    extend_watchdog(default_call_budget); // the settings read is a call of its own inside the round
    if(auto const read = handle->settings(); read.has_value()) {
      generation = read->settings_generation; // the settings may have changed without a configure
    }
    return std::unexpected{pass_round()};
  }
  return std::move(*filled);
}

void PowerSensorController::limits(ClientId client, Done<RfbenchPowerSensorLimits> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done), [this] { return call_driver([this] { return handle->limits(); }); });
}

void PowerSensorController::settings(ClientId client, Done<RfbenchPowerSensorSettings> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done), [this] {
    auto applied = call_driver([this] { return handle->settings(); });
    if(applied.has_value()) {
      generation = applied->settings_generation;
      generation_known = true;
    }
    return applied;
  });
}

void PowerSensorController::configure(ClientId client, RfbenchPowerSensorSettings const &requested, Done<RfbenchPowerSensorSettings> done) {
  queue_job(client, LifecycleCall::configure, true, std::move(done), [this, requested]() -> std::expected<RfbenchPowerSensorSettings, Error> {
    auto applied = call_driver([&] { return handle->configure(requested); });
    if(applied.has_value()) {
      generation = applied->settings_generation;
      generation_known = true;
    } else {
      generation_known = false; // a failed call may have changed the settings; the next round takes their generation
    }
    return applied;
  });
}

} // namespace rfbench
namespace rfbench {

// ---- s_parameters.v1 ----

SParametersController::SParametersController(InstrumentControl &owner, SParameters capability, std::uint32_t index)
    : StreamingController{owner, RFBENCH_S_PARAMETERS_V1, index}, handle{capability} {}

Error SParametersController::refuse_applied_level(double level_dbm, bool in_round) {
  if(auto const off = in_round ? switch_outputs_off_in_round() : switch_outputs_off(); !off.has_value()) {
    log(RFBENCH_LOG_WARNING, address() + ": outputs_off after an over-limit stimulus level failed: " + off.error().message);
  }
  cached.reset(); // the outputs-off may have left the VNA mode: the next round reads and checks the settings again
  return make_error(safety_limit_status,
                    fmt::format("the stimulus level is {:g} dBm, above the safety limit of {:g} dBm or unreadable, so the outputs were switched off",
                                level_dbm, safety().limit()),
                    RFBENCH_S_PARAMETERS_STIMULUS_LEVEL);
}

std::expected<Result, Error> SParametersController::round() {
  if(!cached.has_value()) {
    extend_watchdog(default_call_budget); // the settings read is a call of its own, with a call's budget, not the round's slice
    auto const read = handle->settings();
    if(!read.has_value()) {
      return std::unexpected{read.error()};
    }
    cached = *read;
  }
  // the limit may have been lowered since the configure, and the settings read above may have entered the VNA mode at an old level
  if(safety().applied_exceeds(cached->stimulus_level_dbm)) {
    return std::unexpected{refuse_applied_level(cached->stimulus_level_dbm, true)};
  }
  std::size_t const bytes =
      static_cast<std::size_t>(cached->points) * sizeof(std::complex<float>) * static_cast<std::size_t>(std::popcount(cached->parameters));
  if(bytes == 0) {
    cached.reset();
    return std::unexpected{make_error(RFBENCH_ERROR_INTERNAL, "the S-parameter settings name no sweep to take")};
  }
  auto block = pool().try_acquire(bytes);
  if(!static_cast<bool>(block)) {
    gap_pending = true; // the sweep goes to no one and the next one tells with a GAP
    retry_time = later(pool_retry_pause);
    return std::unexpected{pass_round()};
  }
  auto taken = handle->acquire_into(acquire_slice, *cached, std::move(block));
  if(!taken.has_value()) {
    if(taken.error().error.status == RFBENCH_ERROR_TIMEOUT) {
      return std::unexpected{pass_round()}; // the sweep is not complete yet: the next slice continues
    }
    if(taken.error().error.status == RFBENCH_ERROR_BUFFER_TOO_SMALL) {
      cached.reset(); // the settings moved on since the cache; the next round sizes the block from the fresh ones
      return std::unexpected{pass_round()};
    }
    return std::unexpected{std::move(taken.error().error)};
  }
  double const taken_level = taken->s_parameters()->applied.stimulus_level_dbm;
  if(safety().applied_exceeds(taken_level)) {
    return std::unexpected{refuse_applied_level(taken_level, true)}; // the sweep is dropped with its block
  }
  if(taken->header.settings_generation != cached->settings_generation) {
    cached.reset(); // the settings may have changed without a configure; the next round reloads them
    return std::unexpected{pass_round()};
  }
  return std::move(*taken);
}

void SParametersController::limits(ClientId client, Done<RfbenchSParametersLimits> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done), [this] { return call_driver([this] { return handle->limits(); }); });
}

void SParametersController::settings(ClientId client, Done<RfbenchSParametersSettings> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done), [this] { return call_driver([this] { return handle->settings(); }); });
}

void SParametersController::configure(ClientId client, RfbenchSParametersSettings const &requested, Done<RfbenchSParametersSettings> done) {
  queue_job(client, LifecycleCall::configure, true, std::move(done), [this, requested]() -> std::expected<RfbenchSParametersSettings, Error> {
    if((requested.fields & RFBENCH_S_PARAMETERS_STIMULUS_LEVEL) != 0) {
      if(auto const refusal = safety().requested_level(requested.stimulus_level_dbm, RFBENCH_S_PARAMETERS_STIMULUS_LEVEL, "stimulus_level_dbm");
         refusal.has_value()) {
        return std::unexpected{std::move(*refusal)};
      }
    }
    note_output_requested(); // a configure may enter the VNA mode, which starts the stimulus: that mode switch is not an unrequested one
    auto applied = call_driver([&] { return handle->configure(requested); });
    cached.reset(); // the sweep may have changed shape; the next round reads it
    if(!applied.has_value()) {
      return applied;
    }
    if(safety().applied_exceeds(applied->stimulus_level_dbm)) {
      return std::unexpected{refuse_applied_level(applied->stimulus_level_dbm, false)};
    }
    return applied;
  });
}

// ---- signal_source.v1 ----

SignalSourceController::SignalSourceController(InstrumentControl &owner, SignalSource capability, std::uint32_t index)
    : CapabilityController{owner, RFBENCH_SIGNAL_SOURCE_V1, index}, handle{capability} {}

void SignalSourceController::limits(ClientId client, Done<RfbenchSignalSourceLimits> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done), [this] { return call_driver([this] { return handle->limits(); }); });
}

void SignalSourceController::settings(ClientId client, Done<RfbenchSignalSourceSettings> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done), [this] { return call_driver([this] { return handle->settings(); }); });
}

std::expected<double, Error> SignalSourceController::output_level() {
  auto const current = call_driver([this] { return handle->settings(); });
  if(!current.has_value()) {
    return std::unexpected{current.error()};
  }
  return current->level_dbm;
}

void SignalSourceController::configure(ClientId client, RfbenchSignalSourceSettings const &requested, Done<RfbenchSignalSourceSettings> done) {
  queue_job(client, LifecycleCall::configure, true, std::move(done), [this, requested]() -> std::expected<RfbenchSignalSourceSettings, Error> {
    SafetyPolicy const safety{this->safety()};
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
      auto const level = output_level();
      if(auto const refusal = safety.switch_on_level(level, RFBENCH_SOURCE_LEVEL, "the source's output"); refusal.has_value()) {
        return std::unexpected{std::move(*refusal)};
      }
    }
    if((requested.fields & RFBENCH_SOURCE_OUTPUT) != 0 && requested.output_on) {
      note_output_requested(); // a mode switch inside this configure keeps its asked output
    }
    auto applied = call_driver([&] { return requested.fields == 0 ? handle->settings() : handle->configure(requested); });
    if(applied.has_value() && applied->output_on && safety.applied_exceeds(applied->level_dbm)) {
      if(auto const off = switch_outputs_off(); !off.has_value()) {
        log(RFBENCH_LOG_WARNING, address() + ": outputs_off after an applied over-limit level failed: " + off.error().message);
      }
      return refuse(fmt::format("the source applied {:g} dBm, above the safety limit of {:g} dBm, so its outputs were switched off",
                                applied->level_dbm, safety.limit()));
    }
    return applied;
  });
}

// ---- device_settings.v1 ----

DeviceSettingsController::DeviceSettingsController(InstrumentControl &owner, DeviceSettings capability, std::uint32_t index)
    : CapabilityController{owner, RFBENCH_DEVICE_SETTINGS_V1, index}, handle{capability} {}

void DeviceSettingsController::describe(ClientId client, Done<std::vector<SettingDescriptor>> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done), [this] { return call_driver([this] { return handle->describe(); }); });
}

void DeviceSettingsController::get(ClientId client, std::string name, Done<Value> done) {
  queue_job(client, LifecycleCall::read, false, std::move(done),
            [this, name = std::move(name)] { return call_driver([&] { return handle->get(name); }); });
}

void DeviceSettingsController::set(ClientId client, std::string name, Value value, Done<Value> done) {
  queue_job(client, LifecycleCall::configure, true, std::move(done), [this, name = std::move(name), value]() -> std::expected<Value, Error> {
    SafetyPolicy const safety{this->safety()};
    auto const descriptors = call_driver([this] { return handle->describe(); }); // the flags of the name decide whether safety applies
    if(!descriptors.has_value()) {
      return std::unexpected{descriptors.error()};
    }
    auto const found = std::ranges::find(descriptors.value(), name, &SettingDescriptor::name);
    bool const is_output = found != descriptors->end() && (found->flags & RFBENCH_SETTING_OUTPUT) != 0;
    // the level a device setting carries is the instrument's own: the signal source's, which a switch of this instrument shares
    auto const output_level = [this]() -> std::expected<double, Error> {
      auto *const source = core.signal_source(0);
      if(source == nullptr) {
        return std::unexpected{make_error(RFBENCH_ERROR_UNSUPPORTED, "the instrument has no signal source to read a level from")};
      }
      return source->output_level();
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
    if(is_output && !(value.type == RFBENCH_VALUE_BOOL && !value.boolean)) {
      note_output_requested(); // an OUTPUT set, which may switch modes, asked for its output
    }
    auto applied = call_driver([&] { return handle->set(name, value); });
    if(is_output && applied.has_value()) {
      if(auto const refusal = refuse(applied->type, applied->boolean,
                                     applied->type == RFBENCH_VALUE_INTEGER ? static_cast<double>(applied->integer) : applied->number);
         refusal.has_value()) {
        if(auto const off = switch_outputs_off(); !off.has_value()) {
          log(RFBENCH_LOG_WARNING, address() + ": outputs_off after an applied over-limit setting failed: " + off.error().message);
        }
        return std::unexpected{std::move(*refusal)};
      }
    }
    if(auto *const spectrum = core.spectrum(0); spectrum != nullptr) {
      spectrum->reload_generation(); // a setting may restart the sweep: later traces carry the new generation
    }
    return applied;
  });
}

} // namespace rfbench
