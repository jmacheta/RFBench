#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/mutex.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::device {
namespace {

// Real time, so that a command or close wakes every wait.
constexpr auto wait_pass = std::chrono::milliseconds(10);
// An acquire that returned without a stop is called again after this, doubling on repeated errors.
constexpr auto retry_first = std::chrono::seconds(1);
constexpr auto retry_max = std::chrono::seconds(10);

using SteadyTime = std::chrono::steady_clock::time_point;

// An exception becomes Error{device_error}.
template <class T, class F> Result<T> guard_call(Id id, F &&call) {
  try {
    return std::forward<F>(call)(); // a T becomes a Result<T>; a Result<T> passes through
  } catch(std::exception const &e) {
    return std::unexpected(Error{.code = Code::device_error, .message = e.what(), .id = std::move(id)});
  } catch(...) {
    return std::unexpected(Error{.code = Code::device_error, .message = "the device threw an exception", .id = std::move(id)});
  }
}

// What a frame breaks of the device model, or "".
std::string breach_of(Frame const &frame, Schema const &schema) {
  auto const stream = std::ranges::find(schema.streams, frame.stream, &Stream::id);
  if(stream == schema.streams.end()) {
    return "a frame of the unknown stream " + frame.stream;
  }
  if(!std::ranges::equal(frame.channels, stream->channels, {}, &Channel::id)) {
    return "a frame of " + frame.stream + " without exactly the channels of its stream";
  }
  std::size_t const points = frame_points(frame);
  for(auto const &channel : frame.channels) {
    if(std::visit([](auto const &data) { return data.size(); }, channel.data) != points) {
      return "channel " + channel.id + " has another number of values than the axes of " + frame.stream;
    }
  }
  return {};
}

// Apart from the others: `swept` also comes from another server.
std::string swept_breach_of(Frame const &frame) {
  if(frame.swept.has_value() && (frame.complete || *frame.swept > frame_points(frame))) {
    return "a running sweep of " + frame.stream + " that is complete or has more points than its axis";
  }
  return {};
}

std::string breach_of(WriteReport const &report, Values const &changes) {
  return std::ranges::equal(report.results, changes, {}, &WriteResult::id, &Values::value_type::first) ? std::string{}
                                                                                                       : "a write without one result per change";
}

} // namespace

class DeviceRunner::Impl {
public:
  Impl(std::shared_ptr<PluginLibrary> library, std::unique_ptr<Device> device, std::unique_ptr<Host> host, RunnerEvents &events, Clock const &clock,
       WatchdogTiming const &watchdog)
      : library(std::move(library)), device(std::move(device)), host(std::move(host)), events(events), clock(clock), watchdog_timing(watchdog) {
    RFBENCH_ASSERT(this->device != nullptr);
  }

  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  Impl(Impl &&) = delete;
  Impl &operator=(Impl &&) = delete;
  ~Impl() = default;

  void start() {
    // First: the runner thread may halt and join it as early as its start failure, and must see a fully assigned thread object.
    watchdog = std::jthread([this] { watchdog_loop(); });
    runner = std::jthread([this] { run(); });
  }

  void close() {
    RFBENCH_ASSERT(std::this_thread::get_id() != runner.get_id());
    {
      Lock const lock{mutex};
      closing = true;
    }
    condition.notify_all();
    if(runner.joinable()) {
      runner.join(); // it has joined the watchdog
    }
    close_returned = true;
  }

  // The public methods enqueue under the lock and return; nothing here calls done or an event.

  void post_read(std::vector<Id> ids, std::move_only_function<void(Result<Values>)> done) {
    Command command;
    command.kind = Command::Kind::read;
    command.operation = next_op();
    command.ids = std::move(ids);
    command.done_values = std::move(done);
    enqueue(std::move(command));
  }

  void post_write(Values changes, std::move_only_function<void(Result<WriteReport>)> done) {
    Command command;
    command.kind = Command::Kind::write;
    command.operation = next_op();
    command.changes = std::move(changes);
    command.done_write = std::move(done);
    enqueue(std::move(command));
  }

  OperationId post_run(Id action, Values arguments, std::move_only_function<void(Result<Values>)> done) {
    Command command;
    command.kind = Command::Kind::run;
    command.operation = next_op();
    command.action = std::move(action);
    command.arguments = std::move(arguments);
    command.done_values = std::move(done);
    auto const operation = command.operation;
    enqueue(std::move(command));
    return operation;
  }

  void cancel(OperationId operation) {
    if(operation == 0) { // 0 is the acquire loop; run() never hands it out
      return;
    }
    {
      Lock const lock{mutex};
      if(running_op.has_value() && *running_op == operation) {
        cancel_op = operation;
        return;
      }
      for(auto &command : queue) {
        if(command.operation == operation) {
          command.cancelled = true;
          return;
        }
      }
    }
    condition.notify_all();
  }

  void watch() {
    {
      Lock const lock{mutex};
      if(closing || fatal) {
        return;
      }
      if(++watch_count == 1) {
        Command read;
        read.kind = Command::Kind::internal_read;
        read.operation = next_op_locked();
        queue.push_back(std::move(read));
        // A request-stop acquire may be finishing right now and would re-arm a 1 s deadline over ours.
        acquire_now = true;
        pending_idle_acquire = false;
      }
    }
    condition.notify_all();
  }

  void unwatch() {
    {
      Lock const lock{mutex};
      RFBENCH_ASSERT(watch_count > 0 || closing || fatal);
      if(watch_count > 0) {
        --watch_count;
      }
    }
    condition.notify_all();
  }

private:
  // done runs on the runner thread.
  struct Command {
    enum class Kind : std::uint8_t { internal_read, read, write, run } kind = Kind::read;
    OperationId operation = 0;
    bool cancelled = false;
    std::vector<Id> ids;
    Values changes;
    Id action;
    Values arguments;
    std::move_only_function<void(Result<Values>)> done_values;
    std::move_only_function<void(Result<WriteReport>)> done_write;
  };

  // report is ignored in read and write.
  class CallProgress final : public Progress {
  public:
    CallProgress(Impl &owner, OperationId operation, bool reports_progress)
        : owner(owner), operation(operation), reports_progress(reports_progress) {}

    void report(double fraction, std::string_view note) override {
      owner.heartbeat();
      if(reports_progress) {
        owner.events.progress(operation, fraction, std::string{note});
      }
    }

    void busy_until(SteadyTime expected_end, std::string_view note) override { owner.report_busy_until(expected_end, note); }

    void not_busy() override { owner.report_not_busy(); }

    [[nodiscard]] StopReason stop_requested() const override { return owner.stop_for(operation, false); }

  private:
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members): the progress borrows the runner that owns it; a pointer would only add a check that can never fail
    Impl &owner;
    OperationId operation;
    bool reports_progress;
  };

  // Operation 0; report is sweep progress.
  class AcquireSink final : public Sink {
  public:
    explicit AcquireSink(Impl &owner) : owner(owner) {}

    void report(double fraction, std::string_view note) override {
      owner.heartbeat();
      owner.events.progress(0, fraction, std::string{note});
    }

    void busy_until(SteadyTime expected_end, std::string_view note) override { owner.report_busy_until(expected_end, note); }

    void not_busy() override { owner.report_not_busy(); }

    [[nodiscard]] StopReason stop_requested() const override { return owner.stop_for(0, true); }

    void frame(Frame frame) override { owner.emit_frame(std::move(frame)); }

    void changed(Values values, std::uint64_t settings_sequence) override { owner.emit_changed(std::move(values), settings_sequence); }

    void schema_changed() override { owner.mark_schema_pending(); }

  private:
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members): the sink borrows the runner that owns it; a pointer would only add a check that can never fail
    Impl &owner;
  };

  [[nodiscard]] OperationId next_op() {
    Lock const lock{mutex};
    return next_op_locked();
  }

  [[nodiscard]] OperationId next_op_locked() RFBENCH_REQUIRES(mutex) { return next_operation_id++; }

  void enqueue(Command command) {
    RFBENCH_ASSERT(!close_returned); // its done would never run
    {
      Lock const lock{mutex};
      queue.push_back(std::move(command));
    }
    condition.notify_all();
  }

  // In this order: close, cancel (the running command), idle then pause (in acquire).
  [[nodiscard]] StopReason stop_for(OperationId operation, bool in_acquire) {
    Lock const lock{mutex};
    if(closing) {
      return StopReason::close;
    }
    if(cancel_op.has_value() && *cancel_op == operation) {
      return StopReason::cancel;
    }
    if(in_acquire) {
      StopReason reason = StopReason::none;
      if(watch_count == 0) {
        reason = StopReason::idle;
      } else if(!queue.empty() || schema_pending) {
        reason = StopReason::pause;
      }
      if(reason != StopReason::none) {
        acquire_last_stop = reason; // the runner learns what the plugin last returned on
      }
      return reason;
    }
    return StopReason::none;
  }

  void heartbeat() {
    Lock const lock{mutex};
    heartbeat_locked();
  }

  void heartbeat_locked() RFBENCH_REQUIRES(mutex) {
    if(call_active) {
      auto expected = clock.now() + watchdog_timing.heartbeat_span;
      if(busy_floor.has_value() && *busy_floor > expected) {
        expected = *busy_floor;
      }
      expected_end = expected;
      ++heartbeat_sequence;
    }
  }

  void report_busy_until(SteadyTime expected_end, std::string_view note) {
    {
      Lock const lock{mutex};
      busy_floor = expected_end;
      heartbeat_locked();
    }
    events.busy(expected_end, std::string{note});
  }

  void report_not_busy() {
    {
      Lock const lock{mutex};
      busy_floor = std::nullopt;
      heartbeat_locked();
    }
    events.busy(std::nullopt, "");
  }

  // Each breach is logged once.
  [[nodiscard]] bool logged(std::string const &breach) {
    if(!breach.empty() && breaches.insert(breach).second) {
      log(Level::error, "the plugin breaks the device model: " + breach);
    }
    return breach.empty();
  }

  [[nodiscard]] bool kept(std::string const &breach) {
    static_cast<void>(logged(breach));
    RFBENCH_ASSERT(breach.empty());
    return breach.empty();
  }

  // A schema the plugin announced and the runner did not read yet describes nothing.
  [[nodiscard]] bool schema_holds() {
    Lock const lock{mutex};
    return !schema_pending;
  }

  void emit_frame(Frame frame) {
    {
      Lock const lock{mutex};
      RFBENCH_ASSERT(call_active); // a frame comes only out of acquire
    }
    if(!logged(swept_breach_of(frame)) || (schema_holds() && !kept(breach_of(frame, held_schema)))) {
      return;
    }
    std::shared_ptr<Frame const> shared;
    {
      Lock const lock{mutex};
      if(frame.settings_sequence != 0) {
        current_settings_sequence = frame.settings_sequence;
      }
      // A running sweep already has the number its complete frame will take.
      auto &sequence = stream_sequences[frame.stream];
      frame.sequence = sequence + 1;
      if(!frame.swept.has_value()) {
        ++sequence;
      }
      heartbeat_locked();
      shared = std::make_shared<Frame const>(std::move(frame));
    }
    events.frame(std::move(shared));
  }

  // A write that switches the mode also changes values the new mode does not have.
  void drop_unknown(Values &values) const {
    std::erase_if(values, [this](auto const &item) { return find_parameter(held_schema.parameters, item.first) == nullptr; });
  }

  void emit_changed(Values values, std::uint64_t settings_sequence) {
    drop_unknown(values);
    {
      Lock const lock{mutex};
      if(settings_sequence != 0) {
        current_settings_sequence = settings_sequence;
      }
      heartbeat_locked();
    }
    events.values(std::move(values), settings_sequence);
  }

  void mark_schema_pending() {
    Lock const lock{mutex};
    schema_pending = true;
    heartbeat_locked();
  }

  [[nodiscard]] std::uint64_t settings_sequence() {
    Lock const lock{mutex};
    return current_settings_sequence;
  }

  void log(Level level, std::string message) { host->log(level, std::move(message)); }

  void begin_call(OperationId operation) {
    Lock const lock{mutex};
    RFBENCH_ASSERT(!call_active);
    running_op = operation;
    call_active = true;
    heartbeat_locked(); // the call start counts as the first heartbeat
  }

  void end_call() {
    Lock const lock{mutex};
    RFBENCH_ASSERT(call_active);
    call_active = false;
    running_op = std::nullopt;
    cancel_op = std::nullopt;
  }

  // Each is a call of its own for the watchdog.

  [[nodiscard]] Result<Schema> call_schema() {
    begin_call(0); // a re-read is no command of its own; operation 0 can never be cancelled
    auto result = guard_call<Schema>("", [this] { return device->schema(); });
    end_call();
    if(result.has_value()) {
      held_schema = *result;
    }
    return result;
  }

  [[nodiscard]] Result<Values> call_read(std::span<Id const> ids) {
    begin_call(0);
    CallProgress progress{*this, 0, false};
    auto result = guard_call<Values>("", [&] { return device->read(ids, progress); });
    end_call();
    return result;
  }

  [[nodiscard]] Result<WriteReport> call_write(Command const &command) {
    begin_call(command.operation);
    CallProgress progress{*this, command.operation, false};
    auto result = guard_call<WriteReport>("", [&] { return device->write(command.changes, progress); });
    end_call();
    return result;
  }

  [[nodiscard]] Result<Values> call_run(Command const &command) {
    begin_call(command.operation);
    CallProgress progress{*this, command.operation, true};
    auto result = guard_call<Values>(command.action, [&] { return device->run(command.action, command.arguments, progress); });
    end_call();
    return result;
  }

  // The error of a device that is gone.
  [[nodiscard]] std::optional<Error> execute(Command &command) {
    RFBENCH_ASSERT(device != nullptr);
    if(command.cancelled) {
      complete_cancelled(command, "the runner cancelled");
      return std::nullopt;
    }
    std::optional<Error> gone;
    auto const note = [&gone](auto const &result) {
      if(!result.has_value() && result.error().code == Code::disconnected) {
        gone = result.error();
      }
    };
    switch(command.kind) {
    case Command::Kind::internal_read:
      gone = emit_all_values("the watch read failed: ");
      break;
    case Command::Kind::read: {
      auto result = call_read(command.ids);
      note(result);
      if(command.done_values) {
        command.done_values(std::move(result));
      }
      break;
    }
    case Command::Kind::write: {
      auto result = call_write(command);
      if(!result.has_value()) {
        note(result);
        // The device may have taken a part of it, a mode switch too: the owner gets what the plugin holds now.
        if(!gone.has_value() && !is_closing()) {
          gone = reread_schema();
        }
        if(command.done_write) {
          command.done_write(std::move(result));
        }
        break;
      }
      static_cast<void>(kept(breach_of(*result, command.changes))); // the server fills in a result that is missing
      std::uint64_t const sequence = result->settings_sequence;
      if(sequence != 0) {
        Lock const lock{mutex};
        current_settings_sequence = sequence;
      }
      if(result->schema_changed) {
        gone = reread_schema();
      }
      drop_unknown(result->changed);
      events.values(result->changed, sequence);
      if(command.done_write) {
        command.done_write(std::move(result));
      }
      break;
    }
    case Command::Kind::run: {
      auto result = call_run(command);
      note(result);
      if(!gone.has_value() && !is_closing() && is_preset(command.action)) { // it moves any setting, the mode too, also when it fails halfway
        gone = reread_schema();
      }
      if(command.done_values) {
        command.done_values(std::move(result));
      }
      break;
    }
    }
    return gone;
  }

  [[nodiscard]] bool is_preset(Id const &action) const {
    return std::ranges::any_of(held_schema.actions, [&action](Action const &known) { return known.id == action && known.tag == "device.preset"; });
  }

  // `failure` goes before the logged message. Returns the error of a device that is gone.
  [[nodiscard]] std::optional<Error> emit_all_values(std::string const &failure) {
    auto result = call_read({});
    if(result.has_value()) {
      events.values(std::move(*result), settings_sequence());
      return std::nullopt;
    }
    return failed_read(failure, std::move(result).error());
  }

  [[nodiscard]] std::optional<Error> failed_read(std::string const &failure, Error error) {
    log(Level::error, failure + error.message);
    return error.code == Code::disconnected ? std::optional{std::move(error)} : std::nullopt;
  }

  // Closes the device; `closed` is the last event. The Host stays until close().
  void fail(Error reason) {
    {
      Lock const lock{mutex};
      fatal = true;
    }
    device.reset();
    halt_watchdog();
    events.closed(std::move(reason));
  }

  [[nodiscard]] bool is_closing() {
    Lock const lock{mutex};
    return closing;
  }

  // Clears the running mark the main loop set when popping it.
  void complete_cancelled(Command &command, char const *why) {
    {
      Lock const lock{mutex};
      if(running_op.has_value() && *running_op == command.operation) {
        running_op = std::nullopt;
      }
    }
    Error error{.code = Code::cancelled, .message = why, .id = command.action};
    if(command.kind == Command::Kind::write) {
      if(command.done_write) {
        command.done_write(std::unexpected(std::move(error)));
      }
    } else if(command.done_values) {
      command.done_values(std::unexpected(std::move(error)));
    }
  }

  // The closed event must be last, so nothing may follow it.
  void halt_watchdog() {
    {
      Lock const lock{mutex};
      watchdog_stop = true;
    }
    condition.notify_all();
    if(watchdog.joinable()) {
      watchdog.join();
    }
  }

  // A failure emits closed(error) and no schema event.
  void emit_initial_state() {
    auto schema = call_schema();
    std::optional<Error> start_error;
    Values values;
    if(schema.has_value()) {
      auto read = call_read({});
      if(read.has_value()) {
        values = std::move(*read);
      } else {
        start_error = read.error();
      }
    } else {
      start_error = schema.error();
    }
    if(start_error.has_value()) {
      if(!is_closing()) {
        fail(std::move(*start_error));
      }
    } else {
      events.schema(std::move(*schema), std::move(values), settings_sequence());
    }
  }

  void acquire_once() {
    {
      Lock const lock{mutex};
      pending_idle_acquire = false;
      acquire_now = false;
      acquire_last_stop = std::nullopt;
    }
    RFBENCH_ASSERT(device != nullptr);
    AcquireSink sink{*this};
    begin_call(0);
    events.acquire_started();
    auto const result = guard_call<void>("", [&] { return device->acquire(sink); });
    end_call();

    std::optional<Error> gone;
    bool schema_pending_now = false;
    std::optional<std::string> error_log;
    {
      Lock const lock{mutex};
      schema_pending_now = schema_pending;
      schema_pending = false;
      bool const returned_on_pause = acquire_last_stop == StopReason::pause || schema_pending_now;
      if(result.has_value() && returned_on_pause) {
        // The plugin must see idle once: when the watch count reaches 0 before the next acquire, it is called once more with the idle
        // request already in place.
        pending_idle_acquire = true;
      }
      if(result.has_value()) {
        acquire_backoff = retry_first;
        // A call that ran into a pause is taken up again at once; one that returned without a stop after 1 s.
        acquire_deadline = clock.now() + (returned_on_pause ? std::chrono::nanoseconds::zero() : retry_first);
      } else if(result.error().code == Code::disconnected) {
        gone = result.error();
      } else if(!closing) { // the error of an acquire that close() stopped is no failure
        error_log = "acquire failed: " + result.error().message;
        acquire_deadline = clock.now() + acquire_backoff;
        acquire_backoff = std::min(acquire_backoff * 2, std::chrono::nanoseconds{retry_max});
      }
    }
    if(error_log.has_value()) {
      log(Level::error, std::move(*error_log)); // never under the runner's lock
    }
    if(!gone.has_value() && schema_pending_now) {
      gone = reread_schema();
    }
    if(gone.has_value()) {
      fail(std::move(*gone));
    }
  }

  // Returns the error of a device that is gone.
  [[nodiscard]] std::optional<Error> reread_schema() {
    auto schema = call_schema();
    if(!schema.has_value()) {
      return failed_read("the re-read of the schema failed: ", std::move(schema).error());
    }
    auto values = call_read({});
    // the new schema holds for the coming frames also when the values cannot be read
    events.schema(std::move(*schema), values.value_or(Values{}), settings_sequence());
    return values.has_value() ? std::nullopt : failed_read("the re-read of the values failed: ", std::move(values).error());
  }

  void run() {
    emit_initial_state();
    for(;;) {
      Lock lock{mutex};
      condition.wait_for(lock, wait_pass, [this]() RFBENCH_REQUIRES(mutex) { return closing || (!fatal && has_work_locked()); });
      if(closing) {
        std::deque<Command> pending;
        pending.swap(queue);
        lock.unlock();
        for(auto &command : pending) {
          complete_cancelled(command, "the runner closed");
        }
        break;
      }
      if(fatal) {
        continue;
      }
      if(!queue.empty()) {
        Command command = std::move(queue.front());
        queue.pop_front();
        running_op = command.operation; // a cancel arriving before the call starts must already find it running
        // A write or an action may start the device or arm a sweep: acquire follows at once.
        acquire_now = acquire_now || command.kind == Command::Kind::write || command.kind == Command::Kind::run;
        lock.unlock();
        if(auto gone = execute(command)) {
          fail(std::move(*gone));
        }
        continue;
      }
      if(watch_count == 0 && pending_idle_acquire) {
        lock.unlock();
        acquire_once(); // stop_requested() is already idle; the plugin cleans up and returns
        continue;
      }
      if(watch_count > 0 && (acquire_now || clock.now() >= acquire_deadline)) {
        lock.unlock();
        acquire_once();
        continue;
      }
    }
    device.reset();
    host.reset();
    bool const closed_emitted = [this] {
      Lock const lock{mutex};
      return fatal;
    }();
    if(!closed_emitted) {
      halt_watchdog(); // closed is the last event
      events.closed(std::nullopt);
    }
  }

  [[nodiscard]] bool has_work_locked() RFBENCH_REQUIRES(mutex) {
    return !queue.empty() || pending_idle_acquire || (watch_count > 0 && (acquire_now || clock.now() >= acquire_deadline));
  }

  // Only this thread emits unresponsive. The predicate stays false while it works, so an active call does not turn the poll
  // into a spin.
  void watchdog_loop() {
    for(;;) {
      Lock lock{mutex};
      condition.wait_for(lock, wait_pass, [this]() RFBENCH_REQUIRES(mutex) { return watchdog_stop; });
      if(watchdog_stop) {
        return;
      }
      if(closing || fatal) { // closed is the last event
        continue;
      }
      if(unresponsive_reported && (!call_active || heartbeat_sequence != reported_heartbeat_sequence)) {
        unresponsive_reported = false;
        lock.unlock();
        events.unresponsive(std::nullopt);
        continue;
      }
      if(call_active && !unresponsive_reported && expected_end != SteadyTime::max()) {
        if(clock.now() >= expected_end + watchdog_timing.unresponsive_after) {
          unresponsive_reported = true;
          reported_heartbeat_sequence = heartbeat_sequence;
          auto const since = expected_end;
          lock.unlock();
          events.unresponsive(since);
        }
      }
    }
  }

  std::shared_ptr<PluginLibrary> library;
  std::unique_ptr<Device> device;
  std::unique_ptr<Host> host;
  // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members): the runner borrows the events and the clock that outlive it; pointers would only
  // add checks that can never fail
  RunnerEvents &events;
  Clock const &clock;
  // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
  WatchdogTiming watchdog_timing;

  Mutex mutex;
  std::condition_variable condition;
  std::deque<Command> queue RFBENCH_GUARDED_BY(mutex);
  bool closing RFBENCH_GUARDED_BY(mutex) = false;
  std::atomic<bool> close_returned = false;
  bool fatal RFBENCH_GUARDED_BY(mutex) = false; // closed(error) was emitted; commands wait for close()
  bool watchdog_stop RFBENCH_GUARDED_BY(mutex) = false;
  int watch_count RFBENCH_GUARDED_BY(mutex) = 0;
  bool pending_idle_acquire RFBENCH_GUARDED_BY(mutex) = false;
  bool acquire_now RFBENCH_GUARDED_BY(mutex) = false; // watch() took the count 0→1: start acquire as soon as the queued read is done
  bool schema_pending RFBENCH_GUARDED_BY(mutex) = false;
  std::optional<StopReason> acquire_last_stop RFBENCH_GUARDED_BY(mutex); // the stop the acquire's plugin saw last
  SteadyTime acquire_deadline RFBENCH_GUARDED_BY(mutex);
  std::chrono::nanoseconds acquire_backoff RFBENCH_GUARDED_BY(mutex) = retry_first;
  std::optional<OperationId> running_op RFBENCH_GUARDED_BY(mutex);
  std::optional<OperationId> cancel_op RFBENCH_GUARDED_BY(mutex);
  std::uint64_t next_operation_id RFBENCH_GUARDED_BY(mutex) = 1;

  bool call_active RFBENCH_GUARDED_BY(mutex) = false;
  SteadyTime expected_end RFBENCH_GUARDED_BY(mutex);
  std::optional<SteadyTime> busy_floor RFBENCH_GUARDED_BY(mutex);
  bool unresponsive_reported RFBENCH_GUARDED_BY(mutex) = false;
  std::uint64_t heartbeat_sequence RFBENCH_GUARDED_BY(mutex) = 0;
  std::uint64_t reported_heartbeat_sequence RFBENCH_GUARDED_BY(mutex) = 0;

  std::uint64_t current_settings_sequence RFBENCH_GUARDED_BY(mutex) = 1;
  std::map<Id, std::uint64_t> stream_sequences RFBENCH_GUARDED_BY(mutex);
  Schema held_schema; // the runner thread alone uses it
  std::set<std::string> breaches;

  std::jthread runner;
  std::jthread watchdog;
};

DeviceRunner::DeviceRunner(std::shared_ptr<PluginLibrary> library, std::unique_ptr<Device> device, std::unique_ptr<Host> host, RunnerEvents &events,
                           Clock const &clock, WatchdogTiming const &watchdog)
    : impl(std::make_unique<Impl>(std::move(library), std::move(device), std::move(host), events, clock, watchdog)) {
  impl->start();
}

DeviceRunner::~DeviceRunner() { impl->close(); }

void DeviceRunner::read(std::vector<Id> ids, std::move_only_function<void(Result<Values>)> done) { impl->post_read(std::move(ids), std::move(done)); }

void DeviceRunner::write(Values changes, std::move_only_function<void(Result<WriteReport>)> done) {
  impl->post_write(std::move(changes), std::move(done));
}

OperationId DeviceRunner::run(Id action, Values arguments, std::move_only_function<void(Result<Values>)> done) {
  return impl->post_run(std::move(action), std::move(arguments), std::move(done));
}

void DeviceRunner::cancel(OperationId operation) { impl->cancel(operation); }

void DeviceRunner::watch() { impl->watch(); }

void DeviceRunner::unwatch() { impl->unwatch(); }

void DeviceRunner::close() { impl->close(); }

} // namespace rfbench::device
