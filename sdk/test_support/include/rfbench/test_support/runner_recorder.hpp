#ifndef RFBENCH_TEST_SUPPORT_RUNNER_RECORDER_HPP
#define RFBENCH_TEST_SUPPORT_RUNNER_RECORDER_HPP

#include "rfbench/device/device.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/device/runner.hpp"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace rfbench::test_support {

using device::Error;
using device::Frame;
using device::Host;
using device::Level;
using device::OperationId;
using device::Schema;
using device::Value;
using device::Values;
using SteadyTime = std::chrono::steady_clock::time_point;

/** One event of a runner, or one note a test adds. */
struct Entry {
  std::string kind;               // schema, values, frame, busy, unresponsive, progress, closed, log,
                                  // done_values, done_write, acquire_begin, acquire, stop, run, at, begin
  std::uint64_t number = 0;       // settings sequence, frame sequence, operation id, call count
  std::optional<SteadyTime> time; // busy until, unresponsive since, clock at a device call
  std::string text;               // note, stream, label, message, code or reason name, "ok"
  Values values;                  // the values of a values event
  std::shared_ptr<Frame const> frame;
  std::optional<Schema> schema;
  std::thread::id thread = std::this_thread::get_id();
};

// The recursive mutex lets a wait_for predicate read the log.
class Recorder final : public device::RunnerEvents, public Host {
public:
  void schema(Schema schema, Values values, std::uint64_t settings_sequence) override {
    add(Entry{.kind = "schema", .number = settings_sequence, .text = schema.device_label, .values = std::move(values), .schema = std::move(schema)});
  }

  void values(Values values, std::uint64_t settings_sequence) override {
    add(Entry{.kind = "values", .number = settings_sequence, .values = std::move(values)});
  }

  std::function<void(Frame const &)> on_frame;

  void frame(std::shared_ptr<Frame const> frame) override {
    if(on_frame) {
      on_frame(*frame);
    }
    add(Entry{.kind = "frame", .number = frame->sequence, .text = frame->stream, .frame = std::move(frame)});
  }

  void acquire_started() override { add(Entry{.kind = "acquire_begin"}); }

  void busy(std::optional<SteadyTime> until, std::string note) override { add(Entry{.kind = "busy", .time = until, .text = std::move(note)}); }

  void unresponsive(std::optional<SteadyTime> since) override { add(Entry{.kind = "unresponsive", .time = since}); }

  void progress(OperationId operation, double fraction, std::string note) override {
    add(Entry{.kind = "progress", .number = operation, .text = std::move(note), .values = {{device::Id{"f"}, Value{fraction}}}});
  }

  void closed(std::optional<Error> reason) override {
    add(Entry{.kind = "closed", .text = reason.has_value() ? std::string{device::enum_name(reason->code)} : std::string{"requested"}});
  }

  void log(Level level, std::string message) override {
    add(Entry{.kind = "log", .number = static_cast<std::uint64_t>(level), .text = std::move(message)});
  }

  [[nodiscard]] std::filesystem::path data_directory() const override { return {}; }

  void add(Entry entry) {
    std::scoped_lock const lock{mutex};
    entries.push_back(entry);
    if(on_add) {
      on_add(entries.back()); // under the recursive mutex, on the caller's thread
    }
    condition.notify_all();
  }

  std::function<void(Entry const &)> on_add; // what an event handler does to the runner

  [[nodiscard]] std::size_t count(std::string_view kind) {
    std::scoped_lock const lock{mutex};
    std::size_t n = 0;
    for(auto const &entry : entries) {
      n += entry.kind == kind && (entry.frame == nullptr || !entry.frame->swept.has_value()); // not the running sweeps
    }
    return n;
  }

  [[nodiscard]] std::optional<Entry> last(std::string_view kind) {
    std::scoped_lock const lock{mutex};
    for(auto it = entries.rbegin(); it != entries.rend(); ++it) {
      if(it->kind == kind) {
        return *it;
      }
    }
    return std::nullopt;
  }

  // The n-th entry of the kind, or entries.size().
  [[nodiscard]] std::size_t index_of(std::string_view kind, std::size_t occurrence) {
    std::scoped_lock const lock{mutex};
    for(std::size_t index = 0; index < entries.size(); ++index) {
      if(entries[index].kind == kind && occurrence-- == 0) {
        return index;
      }
    }
    return entries.size();
  }

  [[nodiscard]] std::vector<Entry> of(std::string_view kind) {
    std::scoped_lock const lock{mutex};
    std::vector<Entry> found;
    for(auto const &entry : entries) {
      if(entry.kind == kind) {
        found.push_back(entry);
      }
    }
    return found;
  }

  // Predicates touch only this recorder and atomics.
  template <class Predicate> bool wait_for(Predicate &&predicate, std::chrono::milliseconds timeout = std::chrono::seconds{30}) {
    std::unique_lock lock{mutex};
    return condition.wait_for(lock, timeout, [&] { return predicate(); });
  }

private:
  mutable std::recursive_mutex mutex;
  std::condition_variable_any condition;
  std::vector<Entry> entries;
};

class HostProxy final : public Host {
public:
  explicit HostProxy(Recorder &recorder) : recorder(recorder) {}
  void log(Level level, std::string message) override { recorder.log(level, std::move(message)); }
  [[nodiscard]] std::filesystem::path data_directory() const override { return {}; }

private:
  // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members): the proxy borrows the recorder the test owns; a pointer would only add a check that can never fail
  Recorder &recorder;
};

} // namespace rfbench::test_support

#endif
