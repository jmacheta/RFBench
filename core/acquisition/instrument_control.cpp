#include "rfbench/instrument_control.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <fmt/format.h>

namespace rfbench {

namespace {

using namespace std::chrono_literals;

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

// The controls a hang abandoned: their parked control threads may still touch the objects, so the memory must never be freed — not even
// at process exit. The keeper is a heap vector behind a static pointer that nothing destroys: its references outlive every static
// destructor, the Instrument inside never closes, and a thread that returns late (or never) writes only live memory. exit() does not
// wait for the parked threads; the leak is reachable, so the leak check stays quiet.
std::mutex hung_leaks_mutex;
auto &hung_leaks = *new std::vector<std::shared_ptr<InstrumentControl>>;

/**
 * Takes the items of one client out of a list.
 *
 * @tparam List a list of items with a client member
 * @param list the list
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

std::optional<Error> SafetyPolicy::requested_level(double level_dbm, std::uint64_t field, std::string_view what) const {
  double const limit = max;
  if(!(level_dbm <= limit)) {
    return make_error(safety_limit_status, fmt::format("{} {:g} is above the safety limit of {:g} dBm", what, level_dbm, limit), field);
  }
  return std::nullopt;
}

std::optional<Error> SafetyPolicy::switch_on_level(std::expected<double, Error> const &level, std::uint64_t field, std::string_view what) const {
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

InstrumentControl::InstrumentControl(Instrument instrument, std::move_only_function<void(LifecycleState)> on_state,
                                     std::move_only_function<void(std::vector<std::string>)> on_mode_changed, std::unique_ptr<ControlArbiter> arbiter,
                                     std::size_t buffer_pool_bytes)
    : instrument{std::move(instrument)}, arbiter{arbiter != nullptr ? std::move(arbiter) : std::make_unique<ExclusiveControl>()},
      pool{buffer_pool_bytes != 0 ? buffer_pool_bytes : default_buffer_pool_bytes}, outputs{this->instrument->has_outputs()},
      native_spectrum{this->instrument->has_own_spectrum()}, on_state{std::move(on_state)}, on_mode_changed{std::move(on_mode_changed)} {
  build_controllers(); // before the threads: run() and the accessors see the full index-0 table from their first moment
  aborter = std::jthread{[this](std::stop_token const &stop) { repeat_aborts(stop); }}; // first of the threads: see the member note in the header
  watchdog = std::thread{[this] {
    watchdog_id = std::this_thread::get_id(); // before any wait: close must be able to recognize this thread from its first moment
    watch_for_hang(watchdog_stop.get_token());
  }};
  try {
    control = std::thread{[this] { run(); }};
  } catch(...) { // a control that cannot start must not unwind through a joinable std::thread: stop the watchdog, join it, and rethrow
    watchdog_stop.request_stop();
    changed.notify_all();
    if(watchdog.joinable()) {
      watchdog.join();
    }
    throw;
  }
}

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

std::optional<Error> InstrumentControl::hung_refusal() const {
  if(hung) {
    return make_error(RFBENCH_ERROR_DISCONNECTED, "the instrument hung in a driver call and is out of reach until it is closed");
  }
  return std::nullopt;
}

bool InstrumentControl::capability_active(std::string_view class_id) const {
  if(active_capabilities.empty()) {
    return true; // the modes are not known yet: a driver without modes has every class active
  }
  return std::ranges::find(active_capabilities, class_id) != active_capabilities.end();
}

void InstrumentControl::set_state(LifecycleState state) {
  // Disconnected, Hung and Closing are one-way: only Closed, and from Disconnected also Closing, may follow them, so a late driver answer
  // cannot undo the Closing a close already announced. The rule is re-tested on every compare_exchange reload, so it also holds against
  // a close running on another thread.
  auto expected = current_state.load();
  for(;;) {
    if((expected == LifecycleState::disconnected || expected == LifecycleState::hung || expected == LifecycleState::closing) &&
       state != LifecycleState::closed && state != LifecycleState::closing) {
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
namespace rfbench {

namespace {

// The registration table: one entry per capability class, making the class's controller for one instance out of the instrument's handle,
// or nothing when the instrument does not offer that instance. Adding a capability class means writing its controller and naming it in
// the core: one line here, a forward declaration and a typed accessor; the core's threads, queue, epoch, lifecycle, watchdog and safety
// limit do not change (doc/development/architecture.md).
struct ControllerEntry {
  std::string_view class_id;
  std::unique_ptr<CapabilityController> (*make)(InstrumentControl &owner, Instrument const &instrument, std::uint32_t index);
};

/**
 * The table of the capability classes the engine knows, in streaming round-robin order.
 *
 * @return the entries
 */
[[nodiscard]] std::array<ControllerEntry, 7> const &class_table() {
  static constexpr std::array<ControllerEntry, 7> const table{{
      ControllerEntry{RFBENCH_SPECTRUM_V1,
                      +[](InstrumentControl &owner, Instrument const &instrument, std::uint32_t index) {
                        if(auto const handle = instrument.spectrum(index); handle.has_value()) {
                          return std::unique_ptr<CapabilityController>{
                              std::make_unique<SpectrumController>(owner, *handle, index, owner.has_native_spectrum())};
                        }
                        return std::unique_ptr<CapabilityController>{};
                      }},
      ControllerEntry{RFBENCH_IQ_V1,
                      +[](InstrumentControl &owner, Instrument const &instrument, std::uint32_t index) {
                        if(auto const handle = instrument.iq(index); handle.has_value()) {
                          return std::unique_ptr<CapabilityController>{std::make_unique<IqController>(owner, *handle, index)};
                        }
                        return std::unique_ptr<CapabilityController>{};
                      }},
      ControllerEntry{RFBENCH_WAVEFORM_V1,
                      +[](InstrumentControl &owner, Instrument const &instrument, std::uint32_t index) {
                        if(auto const handle = instrument.waveform(index); handle.has_value()) {
                          return std::unique_ptr<CapabilityController>{std::make_unique<WaveformController>(owner, *handle, index)};
                        }
                        return std::unique_ptr<CapabilityController>{};
                      }},
      ControllerEntry{RFBENCH_POWER_SENSOR_V1,
                      +[](InstrumentControl &owner, Instrument const &instrument, std::uint32_t index) {
                        if(auto const handle = instrument.power_sensor(index); handle.has_value()) {
                          return std::unique_ptr<CapabilityController>{std::make_unique<PowerSensorController>(owner, *handle, index)};
                        }
                        return std::unique_ptr<CapabilityController>{};
                      }},
      ControllerEntry{RFBENCH_S_PARAMETERS_V1,
                      +[](InstrumentControl &owner, Instrument const &instrument, std::uint32_t index) {
                        if(auto const handle = instrument.s_parameters(index); handle.has_value()) {
                          return std::unique_ptr<CapabilityController>{std::make_unique<SParametersController>(owner, *handle, index)};
                        }
                        return std::unique_ptr<CapabilityController>{};
                      }},
      ControllerEntry{RFBENCH_SIGNAL_SOURCE_V1,
                      +[](InstrumentControl &owner, Instrument const &instrument, std::uint32_t index) {
                        if(auto const handle = instrument.signal_source(index); handle.has_value()) {
                          return std::unique_ptr<CapabilityController>{std::make_unique<SignalSourceController>(owner, *handle, index)};
                        }
                        return std::unique_ptr<CapabilityController>{};
                      }},
      ControllerEntry{RFBENCH_DEVICE_SETTINGS_V1,
                      +[](InstrumentControl &owner, Instrument const &instrument, std::uint32_t index) {
                        if(auto const handle = instrument.device_settings(index); handle.has_value()) {
                          return std::unique_ptr<CapabilityController>{std::make_unique<DeviceSettingsController>(owner, *handle, index)};
                        }
                        return std::unique_ptr<CapabilityController>{};
                      }},
  }};
  return table;
}

} // namespace

void InstrumentControl::build_controllers() {
  std::scoped_lock const lock{mutex};
  for(auto const &entry : class_table()) {
    if(auto controller = entry.make(*this, *instrument, 0); controller != nullptr) {
      if(controller->streaming()) {
        streams.push_back(static_cast<StreamingController *>(controller.get()));
      }
      controllers.push_back(std::move(controller));
    }
  }
}

void InstrumentControl::add_controllers_for(std::vector<CapabilityInstance> const &instances) {
  std::scoped_lock const lock{mutex};
  for(CapabilityInstance const &instance : instances) {
    auto const found = std::ranges::find_if(controllers, [&](std::unique_ptr<CapabilityController> const &controller) {
      return controller->class_name == instance.id && controller->instance == instance.index;
    });
    if(found != controllers.end()) { // known: the listing still refreshes the instance's ACTIVE flag, which follows the mode
      found->get()->instance_active = (instance.flags & RFBENCH_CAPABILITY_ACTIVE) != 0U;
      continue;
    }
    for(auto const &entry : class_table()) {
      if(entry.class_id != instance.id) {
        continue;
      }
      if(auto controller = entry.make(*this, *instrument, instance.index); controller != nullptr) {
        controller->instance_active = (instance.flags & RFBENCH_CAPABILITY_ACTIVE) != 0U;
        if(controller->streaming()) {
          streams.push_back(static_cast<StreamingController *>(controller.get()));
        }
        controllers.push_back(std::move(controller));
      }
      break;
    }
  }
  changed.notify_all();
}

SpectrumController *InstrumentControl::spectrum(std::uint32_t index) { return find_controller<SpectrumController>(RFBENCH_SPECTRUM_V1, index); }

IqController *InstrumentControl::iq(std::uint32_t index) { return find_controller<IqController>(RFBENCH_IQ_V1, index); }

WaveformController *InstrumentControl::waveform(std::uint32_t index) { return find_controller<WaveformController>(RFBENCH_WAVEFORM_V1, index); }

PowerSensorController *InstrumentControl::power_sensor(std::uint32_t index) {
  return find_controller<PowerSensorController>(RFBENCH_POWER_SENSOR_V1, index);
}

SParametersController *InstrumentControl::s_parameters(std::uint32_t index) {
  return find_controller<SParametersController>(RFBENCH_S_PARAMETERS_V1, index);
}

SignalSourceController *InstrumentControl::signal_source(std::uint32_t index) {
  return find_controller<SignalSourceController>(RFBENCH_SIGNAL_SOURCE_V1, index);
}

DeviceSettingsController *InstrumentControl::device_settings(std::uint32_t index) {
  return find_controller<DeviceSettingsController>(RFBENCH_DEVICE_SETTINGS_V1, index);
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
    if(!closing && current_state != LifecycleState::disconnected &&
       current_state != LifecycleState::hung) { // control of a closing or gone or hung instrument cannot be released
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

void InstrumentControl::outputs_off(Done<void> done) {
  queue<void>(engine_client, LifecycleCall::outputs_off, false, std::move(done),
              [this] { return call_driver([this] { return instrument->outputs_off(); }); });
}

void InstrumentControl::set_max_output_level(double level_dbm) noexcept { max_output_level_dbm = level_dbm; }

double InstrumentControl::max_output_level() const noexcept { return max_output_level_dbm; }

bool InstrumentControl::has_outputs() const noexcept { return outputs; }

std::size_t InstrumentControl::pool_leased_bytes() const noexcept { return pool.leased_bytes(); }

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

} // namespace rfbench
namespace rfbench {

namespace {

using namespace std::chrono_literals;

constexpr std::chrono::milliseconds abort_repeat = 10ms; // how often an abort is sent again until the call returns

} // namespace

void InstrumentControl::run() {
  if(auto const identity = call_driver([this] { return instrument->identity(); }, LifecycleState::opening);
     identity.has_value()) { // the modes the instrument opens in: the capabilities this mode leaves usable
    std::scoped_lock const lock{mutex};
    active_capabilities = identity->active_capabilities;
  }
  if(auto const instances = call_driver([this] { return instrument->capabilities(); }, LifecycleState::opening);
     instances.has_value()) { // the further instances of each class, beyond the index 0 built at construction
    add_controllers_for(*instances);
  } else if(instances.error().status != RFBENCH_ERROR_DISCONNECTED) { // a gone device is told by the call above, not twice
    log(RFBENCH_LOG_WARNING,
        instrument->address() + ": capabilities() failed, only the first instance of each class is served: " + instances.error().message);
  }
  load_controllers_at_open();      // the classes read their settings while the instrument is Opening
  set_state(LifecycleState::open); // stays disconnected when those first reads found the device gone
  std::unique_lock lock{mutex};
  while(!closing && !hung) {
    ++scheduler_passes_counter;
    auto const now = std::chrono::steady_clock::now();
    for(auto *stream : streams) {
      stream->purge_queues(); // a released queue stops the streaming it started
    }
    // An inactive capability is not polled: its subscribers are paused and its waiting acquires fail at once (review §3.6 pt 1).
    bool answered = false;
    for(auto *stream : streams) {
      if(auto refused = stream->take_failed(now); refused.has_value()) {
        lock.unlock(); // the callbacks run off the lock, as every done callback must
        for(StreamingController::Waiter &waiter : refused->second) {
          waiter.done(std::unexpected{refused->first});
        }
        lock.lock();
        answered = true;
      }
    }
    if(answered) {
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
      running_fail = std::move(job.fail); // the hang path answers this caller too, once, while the driver call runs
      job_aborted = false;
      lock.unlock();
      job.run(std::move(refusal));
      lock.lock();
      running_fail = nullptr;
      running_client.reset();
      job_aborted = false; // the job that abort may have flagged is over: the flag only guarded its own remaining driver calls
      continue;
    }
    // A class the mode left inactive must not keep its driver stream running: the engine may call no function of an inactive
    // capability, and reactivation has to start a fresh stream rather than continue a stale one. This comes before the rounds: a
    // class that is still streaming must not starve the stop of one that is not.
    if(auto *paused = paused_stream(); paused != nullptr) {
      lock.unlock();
      paused->pause_stream();
      lock.lock();
      continue;
    }
    if(auto *stream = next_stream(now); stream != nullptr) {
      lock.unlock();
      stream->tick(); // one round of one class: the queue and the other classes are served again after it
      lock.lock();
      continue;
    }
    bool any_wanted = false;
    for(auto *stream : streams) {
      any_wanted = any_wanted || (stream->can_stream() && stream->wanted());
    }
    if(!any_wanted && (current_state == LifecycleState::busy || current_state == LifecycleState::streaming)) {
      lock.unlock();
      set_state(LifecycleState::open);
      lock.lock();
      continue;
    }
    auto wake = std::chrono::steady_clock::time_point::max();
    for(auto *stream : streams) {
      if(auto const next = stream->next_wake(now); next.has_value() && *next < wake) {
        wake = *next;
      }
    }
    // The thread sleeps until the earliest work is due: a stream in a retry pause is not work until the pause ends, and waiting
    // on the wake time (not on "somebody wants results", which stays true through the pause) is what keeps a failing device from
    // spinning the control thread. An acquire or a subscriber that ARRIVES during the sleep is not due work either, but it must
    // be seen: the arrival counter moves with every one and never with a departure, so the loop wakes on arrivals alone and
    // re-arms its timer (the arrival's timeout, or the end of the pause) on the next pass.
    std::uint64_t const asleep_arrivals = arrivals;
    auto const has_work = [&] {
      if(closing || !jobs.empty() || arrivals != asleep_arrivals) {
        return true;
      }
      for(auto *stream : streams) {
        if(stream->needs_attention(now)) {
          return true;
        }
      }
      return false;
    };
    if(wake == std::chrono::steady_clock::time_point::max()) {
      changed.wait(lock, has_work);
    } else {
      changed.wait_until(lock, wake, has_work);
    }
  }
}

StreamingController *InstrumentControl::paused_stream() {
  for(auto *stream : streams) {
    if(stream->stream_running() && !stream->active() && !device_gone && !hung) {
      return stream;
    }
  }
  return nullptr;
}

void InstrumentControl::load_controllers_at_open() {
  std::vector<CapabilityController *> snapshot;
  {
    std::scoped_lock const lock{mutex};
    for(auto &controller : controllers) {
      snapshot.push_back(controller.get());
    }
  }
  for(auto *controller : snapshot) {
    controller->load_at_open();
  }
}

StreamingController *InstrumentControl::next_stream(std::chrono::steady_clock::time_point now) {
  if(streams.empty()) {
    return nullptr;
  }
  for(std::size_t step = 1; step <= streams.size(); ++step) {
    auto index = (stream_cursor + step) % streams.size();
    if(streams[index]->can_stream() && streams[index]->wanted() && now >= streams[index]->retry_time) {
      stream_cursor = index; // the next search starts after the class that just got its round
      return streams[index];
    }
  }
  return nullptr;
}

std::vector<StreamingController::Waiter> InstrumentControl::take_all_stream_waiters() {
  std::vector<StreamingController::Waiter> waiting;
  for(auto *stream : streams) {
    auto taken = stream->take_all_waiters();
    waiting.insert(waiting.end(), std::make_move_iterator(taken.begin()), std::make_move_iterator(taken.end()));
  }
  return waiting;
}

std::vector<StreamingController::Waiter> InstrumentControl::take_client_waiters(ClientId client) {
  std::vector<StreamingController::Waiter> waiting;
  for(auto *stream : streams) {
    auto taken = stream->take_waiters(client);
    waiting.insert(waiting.end(), std::make_move_iterator(taken.begin()), std::make_move_iterator(taken.end()));
  }
  return waiting;
}

void InstrumentControl::repeat_aborts(std::stop_token const &stop) {
  std::unique_lock lock{mutex};
  while(!hung && changed.wait(lock, stop, [&] { return running_call != 0 && aborted_call == running_call; })) {
    std::uint64_t const call_id = running_call;
    // under the lock, the call cannot end and the next one begin before the driver sees this abort; plugin.h: abort must not block
    do {
      instrument->abort();
    } while(!changed.wait_for(lock, stop, abort_repeat, [&] { return running_call != call_id || hung; }) && !stop.stop_requested() && !hung);
  }
}

void InstrumentControl::extend_watchdog(std::chrono::nanoseconds budget) {
  std::scoped_lock const lock{mutex};
  if(running_call != 0 && !hung) {
    // the round the watchdog is timing may still make driver calls of its own; give the call the room its budget says it needs,
    // never taking back a roomier deadline an earlier extension already gave
    call_deadline_ns = std::max(call_deadline_ns, watchdog_deadline(budget));
    changed.notify_all();
  }
}

void InstrumentControl::watch_for_hang(std::stop_token const &stop) {
  std::unique_lock lock{mutex};
  while(!stop.stop_requested() && !hung) {
    if(running_call == 0 || call_deadline_ns == 0) {
      changed.wait(lock, stop, [&] { return stop.stop_requested() || hung || (running_call != 0 && call_deadline_ns != 0); });
      continue;
    }
    auto const watched_call = running_call; // the verdict belongs to this call alone: a call that ended and the next that began are
                                            // different calls, and the fresh one is not hung no matter what the old deadline says
    auto const watched_deadline_ns = call_deadline_ns;
    auto const deadline = std::chrono::steady_clock::time_point{std::chrono::nanoseconds{watched_deadline_ns}};
    // wait until this call ends or its limit passes; a new call or a moved deadline resets it and wakes us to recompute
    changed.wait_until(lock, stop, deadline,
                       [&] { return stop.stop_requested() || hung || running_call != watched_call || call_deadline_ns != watched_deadline_ns; });
    if(hung || stop.stop_requested() || running_call != watched_call || call_deadline_ns != watched_deadline_ns) {
      continue; // the call returned, another began, the round extended its room, or we are closing: re-evaluate
    }
    if(std::chrono::steady_clock::now() >= deadline) {
      auto hook = gap_hook; // under the lock: the test seam standing in the gap that opens now
      lock.unlock();        // declare_hung re-checks this call ID and this deadline under the lock again: a call that ended in the gap,
      if(hook != nullptr) { // its successor, or a deadline its round extended cannot be hung by this verdict
        (*hook)();          // the callbacks run off the lock either way
      }
      declare_hung(watched_call, watched_deadline_ns);
      lock.lock();
    }
  }
}

void InstrumentControl::set_watchdog_gap_hook(std::move_only_function<void()> hook) {
  std::scoped_lock const lock{mutex};
  gap_hook = hook ? std::make_shared<std::move_only_function<void()>>(std::move(hook)) : nullptr;
}

void InstrumentControl::declare_hung(std::uint64_t hung_call, std::int64_t hung_deadline_ns) {
  // Mark Hung only when the watched call is still the running one with the very deadline it was watched against: a call that ended in
  // the watchdog's unlocked gap, whatever began after it, or a round that extended the deadline in the gap cannot be hung by a verdict
  // about the old call. Stop the aborter (the library is out of reach, repeating abort is
  // pointless), and take everything that waits out of the queue. Then, outside the lock, pin this object (its control thread is stuck
  // in the driver and may touch these members if the call ever returns, so the memory must never be freed), answer the running
  // request's caller, tell the listener, and fail the taken requests. The instrument is deliberately never closed — the leak is the
  // point.
  std::deque<Job> refused;
  std::vector<StreamingController::Waiter> waiting;
  std::move_only_function<void(Error)> running_answer;
  std::string where;
  {
    std::scoped_lock const lock{mutex};
    if(running_call != hung_call || call_deadline_ns != hung_deadline_ns || hung) { // the watched call returned, moved on, or bought
      return; // itself more room with a fresh extension, or another thread already hung us, before this lock
    }
    hung = true;
    running_call = 0;
    call_deadline_ns = 0;
    where = instrument->address(); // read here: the close a concurrent waiter takes never touches the instrument after Hung
    refused.swap(jobs);
    waiting = take_all_stream_waiters();
    running_answer = std::move(running_fail); // the popped-and-running request's caller: declare_hung answers it, once, and the
    running_fail = nullptr;                   // driver's late return finds the request answered and delivers nothing
    changed.notify_all();
  }
  if(auto self = weak_from_this().lock(); self) { // a control not held by a shared_ptr cannot be pinned; the Engine always shares its controls
    std::scoped_lock const leaks{hung_leaks_mutex};
    hung_leaks.push_back(self);
    hung_pinned = true;
  } else {
    log(RFBENCH_LOG_WARNING, where + ": the hung instrument's control is not shared and cannot be pinned for its abandoned thread");
  }
  set_state(LifecycleState::hung);
  log(RFBENCH_LOG_ERROR, where + ": HUNG: a driver call did not return within its watchdog limit; the control thread is abandoned, the driver "
                                 "instance leaked, and its outputs cannot be switched off");
  Error const error = make_error(RFBENCH_ERROR_DISCONNECTED, "the instrument hung in a driver call");
  if(running_answer != nullptr) {
    running_answer(error);
  }
  for(Job &job : refused) {
    job.run(error);
  }
  for(StreamingController::Waiter &waiter : waiting) {
    waiter.done(std::unexpected{error});
  }
}

void InstrumentControl::abort() {
  std::vector<StreamingController::Waiter> waiting;
  {
    std::scoped_lock const lock{mutex};
    mark_running_aborted();
    waiting = take_all_stream_waiters();
    changed.notify_all();
  }
  for(StreamingController::Waiter &waiter : waiting) {
    waiter.done(std::unexpected{make_error(RFBENCH_ERROR_ABORTED, "aborted")});
  }
}

void InstrumentControl::abort(ClientId client) {
  std::deque<Job> refused;
  std::vector<StreamingController::Waiter> waiting;
  {
    std::scoped_lock const lock{mutex};
    refused = take_client(jobs, client);
    waiting = take_client_waiters(client);
    if(running_client == client) {
      mark_running_aborted();
    }
    changed.notify_all();
  }
  for(Job &job : refused) {
    job.run(make_error(RFBENCH_ERROR_ABORTED, "aborted"));
  }
  for(StreamingController::Waiter &waiter : waiting) {
    waiter.done(std::unexpected{make_error(RFBENCH_ERROR_ABORTED, "aborted")});
  }
}

void InstrumentControl::close() {
  {
    std::unique_lock lock{mutex};
    if(close_started) {
      if(std::this_thread::get_id() == watchdog_id) { // the hang answer's callback runs on that thread
        return; // the running close joins the watchdog thread: this thread waiting for that close would stop its join forever
      }
      changed.wait(lock, [this] { return close_finished; }); // a second close waits out the whole body of the one that runs
      return;
    }
    close_started = true; // this call owns the body; whoever comes next waits for it to finish, or lets go if it runs on the watchdog
  }
  auto const run_close = [this] {
    std::deque<Job> refused;
    std::vector<StreamingController::Waiter> waiting;
    {
      std::scoped_lock const lock{mutex};
      closing = true;
      refused.swap(jobs);
      waiting = take_all_stream_waiters();
      mark_running_aborted();
      changed.notify_all();
    }
    set_state(LifecycleState::closing); // Closing from here on, also out of Disconnected or Hung; the listener runs without the mutex held
    Error const error = make_error(RFBENCH_ERROR_ABORTED, "the instrument is closed");
    for(Job &job : refused) {
      job.run(error);
    }
    for(StreamingController::Waiter &waiter : waiting) {
      waiter.done(std::unexpected{error});
    }
    // The watchdog may still call the call in flight hung while close is running: wait for the call's outcome — the one or the other
    // arrives, since no new wrapped call starts once closing is set — and take the hung path if it arrives as Hung.
    {
      std::unique_lock waiting_lock{mutex};
      changed.wait(waiting_lock, [this] { return hung || running_call == 0; });
    }
    if(hung) {
      // The control thread is stuck in the driver call and the driver instance is leaked on purpose (review §3.6 pt 3). Do not join the
      // control thread and do not reach the unreachable library: its outputs stay on, and that is reported, not hidden.
      aborter.request_stop();
      aborter.join();
      watchdog_stop.request_stop();
      if(watchdog.get_id() == std::this_thread::get_id()) { // a callback of the hang verdict closes on the watchdog thread: it cannot
        watchdog.detach(); // wait for itself, and it must not end unjoined — its loop ends at once on the stop it just got
      } else {
        watchdog.join();
      }
      if(!hung_pinned) {
        // declare_hung could not pin this object (no shared owner — see ~InstrumentControl), so nothing may free the memory while the
        // abandoned thread can still wake and write it: wait for the parked call to return and let the thread end instead of detaching
        // it. A driver stuck forever keeps this close, and the destructor that called it, from completing; that is the truth of a stuck
        // library without a process to isolate it, and the better half of use-after-free.
        if(control.joinable()) {
          control.join();
        }
      } else if(control.joinable()) {
        control.detach(); // the thread stays where it stands; the keeper in declare_hung holds this object past every destructor, so the
      } // thread's memory — and the driver instance it is inside — are never freed while it may still write
      if(outputs) {
        log(RFBENCH_LOG_ERROR, instrument->address() + ": closed a hung instrument with its outputs NOT switched off — the driver library is "
                                                       "stuck and cannot be reached; a process restart is the only way to clear it");
      }
      set_state(LifecycleState::closed); // the Engine sees Closed and frees the address; the object itself stays pinned and leaked
      return;
    }
    if(control.joinable()) {
      control.join(); // the thread has left run() (closing is set) or never started; a driver hung in an unwrapped engine-internal call
    } // (the mode-switch kill) waits here until process isolation — see architecture.md
    aborter.request_stop();
    aborter.join();
    watchdog_stop.request_stop();
    watchdog.join();
    if(outputs && !device_gone) { // plan §2.3: every output goes off first, before the driver closes the instrument (review §3.6 pt 3)
      if(auto const off = instrument->outputs_off(); !off.has_value()) {
        log(RFBENCH_LOG_WARNING, instrument->address() + ": outputs_off at close failed: " + off.error().message); // no listener here
      }
    }
    if(!device_gone) { // the control thread ended, so these driver calls have no concurrent caller: a running stream stops after the outputs
      for(auto &controller : controllers) {
        controller->stop_stream();
      }
    }
    for(auto &controller : controllers) {
      controller->release_handles(); // the controllers stay, so refused calls still answer by state
    }
    instrument.reset();
    set_state(LifecycleState::closed); // any state may reach Closed
  };
  // A thrown callback must not strand the closes waiting on close_finished, so the owner ends its turn on every way out.
  struct close_turn {
    InstrumentControl &core;
    ~close_turn() {
      {
        std::scoped_lock const lock{core.mutex}; // the waiting closes wake when the body has truly ended, on every way it ended
        core.close_finished = true;
      }
      core.changed.notify_all();
    }
  } const turn{*this};
  run_close();
}

} // namespace rfbench
