// The DeviceRunner (doc/device_model.md §8): one thread per open device, the command queue, the acquire loop and the
// watchdog that reports an unresponsive device.

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "rfbench/device/runner.hpp"

namespace rfbench::device {
namespace {

// Every timed wait of the runner advances at most this much real time per pass, so that a command or close wakes it (§8).
constexpr auto wait_pass = std::chrono::milliseconds(10);
// A heartbeat moves the expected end to at least now + this.
constexpr auto heartbeat_span = std::chrono::seconds(30);
// The watchdog reports unresponsive this long after the expected end.
constexpr auto unresponsive_after = std::chrono::seconds(10);
// An acquire that returned without a stop is called again after this, doubling on repeated errors.
constexpr auto retry_first = std::chrono::seconds(1);
constexpr auto retry_max = std::chrono::seconds(10);

using steady_time = std::chrono::steady_clock::time_point;

// Runs a Device call; an exception becomes Error{device_error} (§4.1).
template <class T, class F>
Result<T> guard_call(Id id, F &&call) {
  try {
    return call(); // a T becomes a Result<T>; a Result<T> passes through
  } catch (std::exception const &e) {
    return std::unexpected(Error{Code::device_error, e.what(), std::move(id)});
  } catch (...) {
    return std::unexpected(Error{Code::device_error, "the device threw an exception", std::move(id)});
  }
}

} // namespace

class DeviceRunner::Impl {
public:
  Impl(std::shared_ptr<PluginLibrary> library,
       std::unique_ptr<Device> device,
       std::unique_ptr<Host> host,
       RunnerEvents &events,
       Clock const &clock)
    : library_(std::move(library)), device_(std::move(device)), host_(std::move(host)), events_(events), clock_(clock) {}

  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  Impl(Impl &&) = delete;
  Impl &operator=(Impl &&) = delete;

  void start() {
    // The watchdog first: the runner thread may halt (and join) it as early as its start failure, and must then see a
    // fully assigned thread object.
    watchdog_ = std::jthread([this] { watchdog_loop(); });
    runner_ = std::jthread([this] { run(); });
  }

  void close() {
    {
      std::lock_guard lock{mutex_};
      closing_ = true;
    }
    cv_.notify_all();
    if (runner_.joinable()) {
      runner_.join();
    }
    {
      std::lock_guard lock{mutex_};
      watchdog_stop_ = true;
    }
    cv_.notify_all();
    if (watchdog_.joinable()) {
      watchdog_.join();
    }
  }

  // The public DeviceRunner methods enqueue under the lock and return; nothing here calls done or an event.

  void post_read(std::vector<Id> ids, std::move_only_function<void(Result<Values>)> done) {
    Command command;
    command.kind = Command::Kind::read;
    command.op = next_op();
    command.ids = std::move(ids);
    command.done_values = std::move(done);
    enqueue(std::move(command));
  }

  void post_write(Values changes, std::move_only_function<void(Result<WriteReport>)> done) {
    Command command;
    command.kind = Command::Kind::write;
    command.op = next_op();
    command.changes = std::move(changes);
    command.done_write = std::move(done);
    enqueue(std::move(command));
  }

  OperationId post_run(Id action, Values arguments, std::move_only_function<void(Result<Values>)> done) {
    Command command;
    command.kind = Command::Kind::run;
    command.op = next_op();
    command.action = std::move(action);
    command.arguments = std::move(arguments);
    command.done_values = std::move(done);
    auto const op = command.op;
    enqueue(std::move(command));
    return op;
  }

  void cancel(OperationId operation) {
    if (operation == 0) { // 0 is the acquire loop; run() never hands it out (§8)
      return;
    }
    {
      std::lock_guard lock{mutex_};
      if (running_op_ && *running_op_ == operation) {
        cancel_op_ = operation;
        return;
      }
      for (auto &command : queue_) {
        if (command.op == operation) {
          command.cancelled = true;
          return;
        }
      }
    }
    cv_.notify_all();
  }

  void watch() {
    {
      std::lock_guard lock{mutex_};
      if (closing_ || fatal_) {
        return;
      }
      if (++watch_count_ == 1) {
        Command read;
        read.kind = Command::Kind::internal_read;
        read.op = next_op_locked();
        queue_.push_back(std::move(read));
        // A request-stop acquire may be finishing right now and would re-arm a 1 s deadline over ours (§8).
        acquire_now_ = true;
        pending_idle_acquire_ = false;
      }
    }
    cv_.notify_all();
  }

  void unwatch() {
    {
      std::lock_guard lock{mutex_};
      if (watch_count_ > 0) {
        --watch_count_;
      }
    }
    cv_.notify_all();
  }

private:
  // One queued call. done runs on the runner thread.
  struct Command {
    enum class Kind { internal_read, read, write, run } kind = Kind::read;
    OperationId op = 0;
    bool cancelled = false;
    std::vector<Id> ids;
    Values changes;
    Id action;
    Values arguments;
    std::move_only_function<void(Result<Values>)> done_values;
    std::move_only_function<void(Result<WriteReport>)> done_write;
  };

  // The Progress of a queued command; report is ignored in read and write (§4).
  class CallProgress final : public Progress {
  public:
    CallProgress(Impl &owner, OperationId op, bool reports_progress)
      : owner_(owner), op_(op), reports_progress_(reports_progress) {}

    void report(double fraction, std::string_view note) override {
      owner_.heartbeat();
      if (reports_progress_) {
        owner_.events_.progress(op_, fraction, std::string{note});
      }
    }

    void busy_until(steady_time expected_end, std::string_view note) override {
      owner_.report_busy_until(expected_end, note);
    }

    void not_busy() override { owner_.report_not_busy(); }

    [[nodiscard]] StopReason stop_requested() const override { return owner_.stop_for(op_, false); }

  private:
    Impl &owner_;
    OperationId op_;
    bool reports_progress_;
  };

  // The Sink of acquire: op 0, report is sweep progress (§8).
  class AcquireSink final : public Sink {
  public:
    explicit AcquireSink(Impl &owner) : owner_(owner) {}

    void report(double fraction, std::string_view note) override {
      owner_.heartbeat();
      owner_.events_.progress(0, fraction, std::string{note});
    }

    void busy_until(steady_time expected_end, std::string_view note) override {
      owner_.report_busy_until(expected_end, note);
    }

    void not_busy() override { owner_.report_not_busy(); }

    [[nodiscard]] StopReason stop_requested() const override { return owner_.stop_for(0, true); }

    void frame(Frame frame) override { owner_.emit_frame(std::move(frame)); }

    void changed(Values values, std::uint64_t settings_sequence) override {
      owner_.emit_changed(std::move(values), settings_sequence);
    }

    void schema_changed() override { owner_.mark_schema_pending(); }

  private:
    Impl &owner_;
  };

  [[nodiscard]] OperationId next_op() {
    std::lock_guard lock{mutex_};
    return next_op_locked();
  }

  [[nodiscard]] OperationId next_op_locked() { return next_op_++; }

  void enqueue(Command command) {
    {
      std::lock_guard lock{mutex_};
      queue_.push_back(std::move(command));
    }
    cv_.notify_all();
  }

  // The first stop that holds: close, cancel (the running command), idle then pause (in acquire), else none (§8).
  [[nodiscard]] StopReason stop_for(OperationId op, bool in_acquire) {
    std::lock_guard lock{mutex_};
    if (closing_) {
      return StopReason::close;
    }
    if (cancel_op_ && *cancel_op_ == op) {
      return StopReason::cancel;
    }
    if (in_acquire) {
      StopReason reason = StopReason::none;
      if (watch_count_ == 0) {
        reason = StopReason::idle;
      } else if (!queue_.empty() || schema_pending_) {
        reason = StopReason::pause;
      }
      if (reason != StopReason::none) {
        acquire_last_stop_ = reason; // the runner learns what the plugin last returned on (§8)
      }
      return reason;
    }
    return StopReason::none;
  }

  void heartbeat() {
    std::lock_guard lock{mutex_};
    heartbeat_locked();
  }

  void heartbeat_locked() {
    if (call_active_) {
      auto expected = clock_.now() + heartbeat_span;
      if (busy_floor_ && *busy_floor_ > expected) {
        expected = *busy_floor_;
      }
      expected_end_ = expected;
      ++heartbeat_seq_;
    }
  }

  void report_busy_until(steady_time expected_end, std::string_view note) {
    {
      std::lock_guard lock{mutex_};
      busy_floor_ = expected_end;
      heartbeat_locked();
    }
    events_.busy(expected_end, std::string{note});
  }

  void report_not_busy() {
    {
      std::lock_guard lock{mutex_};
      busy_floor_ = std::nullopt;
      heartbeat_locked();
    }
    events_.busy(std::nullopt, "");
  }

  void emit_frame(Frame frame) {
    std::shared_ptr<Frame const> shared;
    {
      std::lock_guard lock{mutex_};
      if (frame.settings_sequence != 0) {
        settings_sequence_ = frame.settings_sequence;
      }
      frame.sequence = ++stream_sequences_[frame.stream];
      heartbeat_locked();
      shared = std::make_shared<Frame const>(std::move(frame));
    }
    events_.frame(std::move(shared));
  }

  void emit_changed(Values values, std::uint64_t settings_sequence) {
    {
      std::lock_guard lock{mutex_};
      if (settings_sequence != 0) {
        settings_sequence_ = settings_sequence;
      }
      heartbeat_locked();
    }
    events_.values(std::move(values), settings_sequence);
  }

  void mark_schema_pending() {
    std::lock_guard lock{mutex_};
    schema_pending_ = true;
    heartbeat_locked();
  }

  [[nodiscard]] std::uint64_t settings_sequence() {
    std::lock_guard lock{mutex_};
    return settings_sequence_;
  }

  void log(Level level, std::string message) {
    if (host_) {
      host_->log(level, std::move(message));
    }
  }

  void begin_call(OperationId op) {
    std::lock_guard lock{mutex_};
    running_op_ = op;
    call_active_ = true;
    heartbeat_locked(); // the call start counts as the first heartbeat (§8)
  }

  void end_call() {
    std::lock_guard lock{mutex_};
    call_active_ = false;
    running_op_ = std::nullopt;
    cancel_op_ = std::nullopt;
  }

  // The guarded Device calls; each is a call of its own for the watchdog.

  [[nodiscard]] Result<Schema> call_schema() {
    begin_call(0); // a re-read is no command of its own; op 0 can never be cancelled
    auto result = guard_call<Schema>("", [this] { return device_->schema(); });
    end_call();
    return result;
  }

  [[nodiscard]] Result<Values> call_read(std::span<const Id> ids) {
    begin_call(0);
    CallProgress progress{*this, 0, false};
    auto result = guard_call<Values>("", [&] { return device_->read(ids, progress); });
    end_call();
    return result;
  }

  [[nodiscard]] Result<WriteReport> call_write(Command const &command) {
    begin_call(command.op);
    CallProgress progress{*this, command.op, false};
    auto result = guard_call<WriteReport>("", [&] { return device_->write(command.changes, progress); });
    end_call();
    return result;
  }

  [[nodiscard]] Result<Values> call_run(Command const &command) {
    begin_call(command.op);
    CallProgress progress{*this, command.op, true};
    auto result = guard_call<Values>(command.action, [&] { return device_->run(command.action, command.arguments, progress); });
    end_call();
    return result;
  }

  void execute(Command &command) {
    if (command.cancelled) {
      complete_cancelled(command, "the runner cancelled");
      return;
    }
    switch (command.kind) {
    case Command::Kind::internal_read: {
      auto result = call_read({});
      if (result) {
        events_.values(std::move(*result), settings_sequence());
      } else {
        log(Level::error, "the watch read failed: " + result.error().message);
      }
      break;
    }
    case Command::Kind::read: {
      auto result = call_read(command.ids);
      if (command.done_values) {
        command.done_values(std::move(result));
      }
      break;
    }
    case Command::Kind::write: {
      auto result = call_write(command);
      if (!result) {
        if (command.done_write) {
          command.done_write(std::move(result));
        }
        break;
      }
      std::uint64_t const sequence = result->settings_sequence;
      if (sequence != 0) {
        std::lock_guard lock{mutex_};
        settings_sequence_ = sequence;
      }
      if (result->schema_changed) {
        auto schema = call_schema();
        auto values = call_read({});
        if (schema && values) {
          events_.schema(std::move(*schema), std::move(*values), sequence);
        } else {
          log(Level::error, "the re-read after a schema change failed");
        }
      }
      events_.values(result->changed, sequence);
      if (command.done_write) {
        command.done_write(std::move(result));
      }
      break;
    }
    case Command::Kind::run: {
      auto result = call_run(command);
      if (command.done_values) {
        command.done_values(std::move(result));
      }
      break;
    }
    }
  }

  // Completes a command that will not reach the device; clears the running mark the main loop set when popping it.
  void complete_cancelled(Command &command, const char *why) {
    {
      std::lock_guard lock{mutex_};
      if (running_op_ && *running_op_ == command.op) {
        running_op_ = std::nullopt;
      }
    }
    Error error{Code::cancelled, why, command.action};
    if (command.kind == Command::Kind::write) {
      if (command.done_write) {
        command.done_write(std::unexpected(std::move(error)));
      }
    } else if (command.done_values) {
      command.done_values(std::unexpected(std::move(error)));
    }
  }

  // Stops and joins the watchdog; the closed event must be last, so nothing may follow it (§8).
  void halt_watchdog() {
    {
      std::lock_guard lock{mutex_};
      watchdog_stop_ = true;
    }
    cv_.notify_all();
    if (watchdog_.joinable()) {
      watchdog_.join();
    }
  }

  // One acquire call; then the waits, re-reads and outcomes of §8.
  void acquire_once() {
    {
      std::lock_guard lock{mutex_};
      pending_idle_acquire_ = false;
      acquire_now_ = false;
      acquire_last_stop_ = std::nullopt;
    }
    AcquireSink sink{*this};
    begin_call(0);
    events_.acquire_started();
    auto const result = guard_call<void>("", [&] { return device_->acquire(sink); });
    end_call();

    bool disconnected = false;
    Error disconnect_error{Code::disconnected, "", ""};
    bool schema_pending = false;
    std::optional<std::string> error_log;
    {
      std::lock_guard lock{mutex_};
      schema_pending = schema_pending_;
      schema_pending_ = false;
      bool const returned_on_pause = acquire_last_stop_ == StopReason::pause || schema_pending;
      if (result && returned_on_pause) {
        // When the watch count reaches 0 before the next acquire, it is called once more with the idle request already
        // in place before the runner goes idle (§8); the next acquire consumes this otherwise.
        pending_idle_acquire_ = true;
      }
      if (result) {
        acquire_backoff_ = retry_first;
        // A call that ran into a pause is taken up again at once; one that returned without a stop (a device that waits,
        // or that saw idle) after 1 s (§4.5, §8).
        acquire_deadline_ = clock_.now() + (returned_on_pause ? std::chrono::nanoseconds::zero() : retry_first);
      } else if (result.error().code == Code::disconnected) {
        disconnected = true;
        disconnect_error = result.error();
        fatal_ = true;
      } else if (!closing_) { // the error of an acquire that close() stopped is no failure (§8)
        error_log = "acquire failed: " + result.error().message;
        acquire_deadline_ = clock_.now() + acquire_backoff_;
        acquire_backoff_ = std::min(acquire_backoff_ * 2, std::chrono::nanoseconds{retry_max});
      }
    }
    if (error_log) {
      log(Level::error, std::move(*error_log)); // never under the runner's lock (§8)
    }
    if (disconnected) {
      device_.reset(); // the runner closes the device; the Host stays until close() (§8)
      closed_emitted_ = true;
      halt_watchdog(); // closed is the last event (§8)
      events_.closed(disconnect_error);
      return;
    }
    if (schema_pending) {
      reread_schema();
    }
  }

  void reread_schema() {
    auto schema = call_schema();
    auto values = call_read({});
    if (schema && values) {
      events_.schema(std::move(*schema), std::move(*values), settings_sequence());
    } else {
      log(Level::error, "the re-read after a schema change failed");
    }
  }

  // The runner thread.
  void run() {
    // On start: schema() and read({}); a failure there emits closed(error) and no schema event (§8).
    auto schema = call_schema();
    std::optional<Error> start_error;
    Values values;
    if (schema) {
      auto read = call_read({});
      if (read) {
        values = std::move(*read);
      } else {
        start_error = read.error();
      }
    } else {
      start_error = schema.error();
    }
    if (start_error) {
      bool emit = false;
      {
        std::lock_guard lock{mutex_};
        fatal_ = true;
        if (!closing_ && !closed_emitted_) {
          closed_emitted_ = true;
          emit = true;
        }
      }
      if (emit) {
        halt_watchdog(); // closed is the last event (§8)
        events_.closed(*start_error);
      }
    } else {
      events_.schema(std::move(*schema), std::move(values), settings_sequence());
    }
    for (;;) {
      std::unique_lock lock{mutex_};
      cv_.wait_for(lock, wait_pass, [this] { return closing_ || (!fatal_ && has_work_locked()); });
      if (closing_) {
        std::deque<Command> pending;
        pending.swap(queue_);
        lock.unlock();
        for (auto &command : pending) {
          complete_cancelled(command, "the runner closed");
        }
        break;
      }
      if (fatal_) {
        continue;
      }
      if (!queue_.empty()) {
        Command command = std::move(queue_.front());
        queue_.pop_front();
        running_op_ = command.op; // a cancel arriving before the call starts must already find it running (§8)
        lock.unlock();
        execute(command);
        continue;
      }
      if (watch_count_ == 0 && pending_idle_acquire_) {
        lock.unlock();
        acquire_once(); // stop_requested() is already idle; the plugin cleans up and returns (§8)
        continue;
      }
      if (watch_count_ > 0 && (acquire_now_ || clock_.now() >= acquire_deadline_)) {
        lock.unlock();
        acquire_once();
        continue;
      }
    }
    device_.reset();
    host_.reset();
    if (!closed_emitted_) {
      halt_watchdog(); // closed is the last event (§8)
      events_.closed(std::nullopt);
    }
  }

  [[nodiscard]] bool has_work_locked() {
    return !queue_.empty() || pending_idle_acquire_ || (watch_count_ > 0 && (acquire_now_ || clock_.now() >= acquire_deadline_));
  }

  // The watchdog thread: only it emits unresponsive (§8). It polls on the 10 ms pass and never sleeps past it; the
  // predicate stays false while it works, so an active call does not turn the poll into a spin.
  void watchdog_loop() {
    for (;;) {
      std::unique_lock lock{mutex_};
      cv_.wait_for(lock, wait_pass, [this] { return watchdog_stop_; });
      if (watchdog_stop_) {
        return;
      }
      if (closing_ || fatal_) { // no unresponsive event during a close or after closed(error): closed is the last event (§8)
        continue;
      }
      if (unresponsive_reported_ && (!call_active_ || heartbeat_seq_ != reported_seq_)) {
        unresponsive_reported_ = false;
        lock.unlock();
        events_.unresponsive(std::nullopt);
        continue;
      }
      if (call_active_ && !unresponsive_reported_ && expected_end_ != steady_time::max()) {
        if (clock_.now() >= expected_end_ + unresponsive_after) {
          unresponsive_reported_ = true;
          reported_seq_ = heartbeat_seq_;
          auto const since = expected_end_;
          lock.unlock();
          events_.unresponsive(since);
        }
      }
    }
  }

  std::shared_ptr<PluginLibrary> library_;
  std::unique_ptr<Device> device_;
  std::unique_ptr<Host> host_;
  RunnerEvents &events_;
  Clock const &clock_;

  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<Command> queue_;
  bool closing_ = false;
  bool fatal_ = false;      // closed(error) was emitted; commands wait for close()
  bool closed_emitted_ = false;
  bool watchdog_stop_ = false;
  int watch_count_ = 0;
  bool pending_idle_acquire_ = false;
  bool acquire_now_ = false; // watch() took the count 0→1: start acquire as soon as the queued read is done (§8)
  bool schema_pending_ = false;
  std::optional<StopReason> acquire_last_stop_; // the stop the acquire's plugin saw last
  steady_time acquire_deadline_{};
  std::chrono::nanoseconds acquire_backoff_ = retry_first;
  std::optional<OperationId> running_op_;
  std::optional<OperationId> cancel_op_;
  std::uint64_t next_op_ = 1;

  bool call_active_ = false;
  steady_time expected_end_{};
  std::optional<steady_time> busy_floor_;
  bool unresponsive_reported_ = false;
  std::uint64_t heartbeat_seq_ = 0;
  std::uint64_t reported_seq_ = 0;

  std::uint64_t settings_sequence_ = 1;
  std::map<Id, std::uint64_t> stream_sequences_;

  std::jthread runner_;
  std::jthread watchdog_;
};

DeviceRunner::DeviceRunner(std::shared_ptr<PluginLibrary> library,
                           std::unique_ptr<Device> device,
                           std::unique_ptr<Host> host,
                           RunnerEvents &events,
                           Clock const &clock)
  : impl_(std::make_unique<Impl>(std::move(library), std::move(device), std::move(host), events, clock)) {
  impl_->start();
}

DeviceRunner::~DeviceRunner() { impl_->close(); }

void DeviceRunner::read(std::vector<Id> ids, std::move_only_function<void(Result<Values>)> done) {
  impl_->post_read(std::move(ids), std::move(done));
}

void DeviceRunner::write(Values changes, std::move_only_function<void(Result<WriteReport>)> done) {
  impl_->post_write(std::move(changes), std::move(done));
}

OperationId DeviceRunner::run(Id action, Values arguments, std::move_only_function<void(Result<Values>)> done) {
  return impl_->post_run(std::move(action), std::move(arguments), std::move(done));
}

void DeviceRunner::cancel(OperationId operation) { impl_->cancel(operation); }

void DeviceRunner::watch() { impl_->watch(); }

void DeviceRunner::unwatch() { impl_->unwatch(); }

void DeviceRunner::close() { impl_->close(); }

} // namespace rfbench::device
