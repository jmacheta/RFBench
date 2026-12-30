#ifndef RFBENCH_SERVER_INTERNAL_HPP
#define RFBENCH_SERVER_INTERNAL_HPP

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <expected>

#include <nlohmann/json.hpp>

#include "../calibration.hpp"
#include "../recorder.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/device/mutex.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/measure/level.hpp"
#include "rfbench/measure/measure.hpp"
#include "rfbench/measure/run.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/logging.hpp"
#include "rfbench/transport/usb_serial.hpp"

namespace rfbench::server {

using device::user_data_directory;
using std::views::enumerate;
using std::views::iota;

constexpr auto discover_deadline = std::chrono::seconds(5);
// For discovery, Driver::open and DeviceRunner::close.
constexpr std::size_t worker_count = 4;

using steady_time = std::chrono::steady_clock::time_point;

// As the device.log event spells it.
inline std::string level_name(device::Level level) {
  switch(level) {
  case device::Level::trace:
    return "trace";
  case device::Level::debug:
    return "debug";
  case device::Level::info:
    return "info";
  case device::Level::warning:
    return "warning";
  case device::Level::error:
    return "error";
  }
  return "info";
}

// event() takes no other name.
inline constexpr std::array<std::string_view, 16> event_names{
    "calibration.level", "calibration.level.prompt", "calibration.manual", "device.busy",   "device.closed",       "device.log",
    "device.opening",    "device.recording",         "device.progress",    "device.schema", "device.unresponsive", "device.values",
    "monitor.status",    "operation.done",           "operation.progress", "run.status"};

// Checked against the list at compile time.
struct EventName {
  std::string_view name;
  // NOLINTNEXTLINE(google-explicit-constructor,hicpp-explicit-conversions): event("device.log", ...) reads as before
  consteval EventName(char const *event_name) : name{event_name} {
    if(std::ranges::find(event_names, name) == event_names.end()) {
      throw "not a protocol event";
    }
  }
};

// {"event": name, "params": ...}
inline nlohmann::json event(EventName event_name, nlohmann::json params) {
  return nlohmann::json{{"event", std::string(event_name.name)}, {"params", std::move(params)}};
}

struct RequestLog {
  std::string method;
  std::string id;
  steady_time begin;
};

// The line is logged once the manager mutex is released.
struct QueuedAnswer {
  std::string line;                           // empty when nothing was answered
  device::Level level = device::Level::debug; // warning for a refusal
};

// Of the window that has not been logged yet.
struct FrameStats {
  steady_time window_begin{}; // with the first watcher
  std::uint64_t frames = 0;
  double interval_sum_ms = 0; // between two frames
  double interval_max_ms = 0;
  double acquire_sum_ms = 0; // from the start of an acquire to a frame
  steady_time last_frame{};
  bool has_last_frame = false;
  steady_time acquire_begin{}; // when the running acquire began

  // The acquire that is running keeps its start.
  void new_window(steady_time now) {
    auto const acquire = acquire_begin;
    *this = FrameStats{};
    window_begin = now;
    acquire_begin = acquire;
  }
};

struct IqJob;
struct DeviceMonitor; // monitor_internal.hpp

// watch.cpp
[[nodiscard]] nlohmann::json input_warning_json(measure::InputWarning const &warning);

// The protocol's code and the text.
struct Refusal {
  std::string code;
  std::string message;
};

using Answer = std::expected<nlohmann::json, Refusal>;

inline std::unexpected<Refusal> refused(std::string code, std::string message) {
  return std::unexpected(Refusal{.code = std::move(code), .message = std::move(message)});
}

// The bytes of a request's file. Null converts to "no value" of any type, and is no file.
inline std::expected<device::Bytes, std::string> file_of(nlohmann::json const &file) {
  auto decoded = device::value_from_json(file, device::Type::bytes);
  if(!decoded.has_value()) {
    return std::unexpected(decoded.error().message);
  }
  auto *const bytes = std::get_if<device::Bytes>(&*decoded);
  if(bytes == nullptr) {
    return std::unexpected("there is no file");
  }
  return std::move(*bytes);
}

inline device::Bytes to_bytes(std::string const &text) {
  device::Bytes out(text.size());
  for(auto [index, character] : enumerate(text)) {
    out[static_cast<std::size_t>(index)] = static_cast<std::byte>(character);
  }
  return out;
}

inline std::string to_string(device::Bytes const &bytes) {
  std::string out(bytes.size(), '\0');
  for(auto [index, byte] : enumerate(bytes)) {
    out[static_cast<std::size_t>(index)] = static_cast<char>(byte);
  }
  return out;
}

// {"file": {"base64": ...}}
inline nlohmann::json file_reply(std::string const &file) { return nlohmann::json{{"file", device::to_json(device::Value{to_bytes(file)})}}; }

// Comma-separated, without blanks around them.
inline std::vector<std::string> tag_values(std::string_view list) {
  std::vector<std::string> out;
  for(auto const part : std::views::split(list, ',')) {
    std::string_view const token{part};
    if(auto const first = token.find_first_not_of(" \t"); first != std::string_view::npos) {
      out.emplace_back(token.substr(first, token.find_last_not_of(" \t") - first + 1));
    }
  }
  return out;
}

struct Vna;                                                         // calibration_internal.hpp
struct Ecal;                                                        // calibration_internal.hpp
struct ModuleRequest;                                               // calibration_internal.hpp
struct MeasurementRun;                                              // run_internal.hpp
template <typename T> using Parsed = std::expected<T, std::string>; // or why it was refused

struct Job;     // job_internal.hpp
struct JobKind; // job_internal.hpp

// record.cpp: <serial or device id>_<yyyymmdd-hhmmss>, numbered when a file of one of the extensions has the name.
[[nodiscard]] std::string unused_file_name(std::filesystem::path const &directory, std::string const &device,
                                           std::initializer_list<std::string_view> extensions);

// The computed stream that holds a run's result.
constexpr std::string_view run_suffix = ".run";

/** The tests of every *.json of the directory, a list each, in the order of run.profiles. */
nlohmann::json load_profiles(std::filesystem::path const &dir);

class DeviceManager::Impl {
public:
  struct Client {
    ClientId id;
    std::shared_ptr<SendQueue> queue;
    bool greeted = false;
  };

  struct Cache {
    device::Schema schema;
    bool has_schema = false;
    device::Values values;
    std::uint64_t settings_sequence = 1;
    std::optional<steady_time> busy_until;
    std::string busy_note;
    std::optional<steady_time> unresponsive_since;
    device::Value plugin_calibration; // what the plugin itself last reported as `vna.calibration`
    // The threads of the computed streams read IQ frames with the first, layer 2 their results with the second.
    std::shared_ptr<device::Schema const> schema_of_iq;
    std::shared_ptr<device::Schema const> spectrum_schema;
  };

  struct OpenWaiter {
    nlohmann::json id;
    std::weak_ptr<Client> client;
    RequestLog log;
  };

  struct DeviceEntry;

  // oN for the protocol, the runner's id for cancel. A reopened device of the same id is another entry.
  struct Operation {
    std::string id;
    device::OperationId runner_op = 0;
    std::string device;
    std::weak_ptr<DeviceEntry> entry;
    ClientId client;
    std::shared_ptr<Job> job; // set for an operation the server runs itself
  };

  class DeviceEvents final : public device::RunnerEvents {
  public:
    DeviceEvents(Impl &manager, DeviceEntry &entry) : manager(manager), entry(entry) {}

    void schema(device::Schema schema, device::Values values, std::uint64_t settings_sequence) override {
      manager.on_schema(entry, std::move(schema), std::move(values), settings_sequence);
    }
    void values(device::Values values, std::uint64_t settings_sequence) override { manager.on_values(entry, std::move(values), settings_sequence); }
    void frame(std::shared_ptr<device::Frame const> frame) override { manager.on_frame(entry, std::move(frame)); }
    void acquire_started() override { manager.on_acquire_started(entry); }
    void busy(std::optional<steady_time> until, std::string note) override { manager.on_busy(entry, until, std::move(note)); }
    void unresponsive(std::optional<steady_time> since) override { manager.on_unresponsive(entry, since); }
    void progress(device::OperationId operation, double fraction, std::string note) override {
      manager.on_progress(entry, operation, fraction, std::move(note));
    }
    void closed(std::optional<device::Error> reason) override { manager.on_closed(entry, std::move(reason)); }

  private:
    Impl &manager;
    DeviceEntry &entry;
  };

  // Logs to the device's watchers and, while the open runs, to the client that asked.
  class PluginHost final : public device::Host {
  public:
    PluginHost(Impl &manager, std::weak_ptr<DeviceEntry> entry, std::string plugin, std::weak_ptr<Client> client)
        : manager(manager), entry(std::move(entry)), plugin(std::move(plugin)), opening(std::move(client)) {}

    void log(device::Level level, std::string message) override {
      logging::plugin_log(plugin, level, message); // the logger writes outside the manager mutex
      if(level == device::Level::trace) {
        return; // device traffic stays in the server log
      }
      manager.send_log(entry.lock(), level_name(level), std::move(message), opening);
    }

    [[nodiscard]] device::Level log_level() const override { return logging::level(); }

    [[nodiscard]] std::filesystem::path data_directory() const override {
      std::call_once(data_once, [this] { directory = user_data_directory(plugin); });
      return directory;
    }

    // Under the manager mutex: send_log reads `opening` under it, and a plugin thread may still be logging.
    void open_finished() {
      device::Lock const lock{manager.mutex};
      opening.reset();
    }

  private:
    Impl &manager;
    std::weak_ptr<DeviceEntry> entry;
    std::string plugin;
    std::optional<std::weak_ptr<Client>> opening;
    mutable std::once_flag data_once;
    mutable std::filesystem::path directory;
  };

  struct DeviceEntry {
    std::string id; // <plugin>_<serial> or <plugin>_<n>
    std::string address;
    std::string plugin;
    std::string label;
    std::string serial; // from the remembered discovery
    std::shared_ptr<DeviceEvents> events;
    // Null until the first schema event; declared after the events, so that closing the runner still finds them alive.
    std::shared_ptr<device::DeviceRunner> runner;
    std::set<ClientId> watchers;
    std::set<ClientId> users; // who opened or watched it and has not closed or disconnected: a close by one of several leaves it
    Cache cache;
    FrameStats stats;
    std::vector<OpenWaiter> opening;
    std::shared_ptr<device::PluginLibrary> library;
    bool dead = false;                           // the device closed itself; no request joins it any more
    bool closing = false;                        // device.close took it; it keeps its id and address until the runner has closed
    std::optional<ClientId> closer;              // whose device.close it was
    std::shared_ptr<Job> job;                    // uses the device; nobody else writes to it
    std::shared_ptr<MeasurementRun> measurement; // the last run.start, until run.clear
    std::shared_ptr<DeviceMonitor> monitor;      // the last monitor.start, until monitor.clear
    measure::SweepTimes times;
    std::optional<std::pair<std::uint64_t, steady_time>> sweep_before; // its settings sequence and when it came
    std::uint64_t timed_sequence = 0;                                  // the settings already timed outside a run
    std::unique_ptr<ActiveCalibration> calibration;
    std::shared_ptr<ManualCalibration> manual; // it outlives its client
    // And per stream what it last said of the channels.
    std::shared_ptr<measure::LevelCalibration const> level;
    std::map<device::Id, std::vector<measure::LevelChannel>> level_status;
    // Opens that arrived while it was closing.
    std::vector<std::function<void()>> after_close;
    // Per client and trace stream that has settings.
    std::map<std::pair<ClientId, device::Id>, measure::Processor> measures;
    // Cleared without the mutex once the runner is closed.
    std::vector<std::shared_ptr<IqJob>> iq_jobs;
    // Per client and trace stream.
    std::map<std::pair<ClientId, device::Id>, measure::Memory> memories;
    std::map<device::Id, std::shared_ptr<device::Frame const>> last_raw; // the last whole sweep before any correction
    // The last one sent, for the check of a measure.load's channel units and a change of layer 2 between two sweeps.
    std::map<device::Id, std::shared_ptr<device::Frame const>> last_frames;
    // Destroyed, and so joined, without the mutex.
    bool recording = false;
    std::shared_ptr<Recorder> recorder;

    // Only once the first schema event filled the cache.
    [[nodiscard]] bool ready() const { return runner != nullptr && cache.has_schema && !dead && !closing; }
  };

  // Reports to the clients that asked, and returns close once the server shuts down.
  class OpenProgress final : public device::Progress {
  public:
    OpenProgress(Impl &manager, std::shared_ptr<DeviceEntry> entry) : manager(manager), entry(std::move(entry)) {}

    void report(double fraction, std::string_view note) override {
      manager.send_opening(entry, {{"fraction", manager.fraction_json(fraction)}, {"until", nlohmann::json{}}}, std::string{note});
    }

    void busy_until(steady_time expected_end, std::string_view note) override {
      manager.send_opening(entry, {{"fraction", nlohmann::json{}}, {"until", manager.until_json(expected_end)}}, std::string{note});
    }

    void not_busy() override {}

    [[nodiscard]] device::StopReason stop_requested() const override {
      return manager.shutting_down ? device::StopReason::close : device::StopReason::none;
    }

  private:
    Impl &manager;
    std::shared_ptr<DeviceEntry> entry;
  };

  // First, so that it outlives every runner and its thread.
  device::SteadyClock clock;
  // The pairing the plugins' steady times are converted with.
  steady_time steady_base;
  std::chrono::system_clock::time_point system_base;
  // The tests lower them.
  device::WatchdogTiming watchdog;

  std::vector<std::string> configured;
  std::map<std::string, std::shared_ptr<device::PluginLibrary>> loaded_plugins; // by plugin name
  std::vector<std::string> plugin_order;
  nlohmann::json profiles;                                                                             // the reply of run.profiles
  std::string const run = std::to_string(std::chrono::system_clock::now().time_since_epoch().count()); // in `hello`

  device::Mutex mutex;
  std::map<ClientId, std::shared_ptr<Client>> clients RFBENCH_GUARDED_BY(mutex);
  std::map<std::string, std::shared_ptr<DeviceEntry>> devices RFBENCH_GUARDED_BY(mutex);  // by id
  std::map<std::string, std::weak_ptr<DeviceEntry>> by_address RFBENCH_GUARDED_BY(mutex); // open or being opened
  std::map<std::string, device::Found> discovered RFBENCH_GUARDED_BY(mutex);              // what discovery said last of an address
  std::set<std::string> probed RFBENCH_GUARDED_BY(mutex);                                 // addresses the open asked its plugin's discovery about
  std::map<std::string, std::string> address_ids RFBENCH_GUARDED_BY(mutex);               // address -> the id a device without serial got
  // By the protocol id (oN), set before run(), so that the done callback always finds it.
  std::map<std::string, std::shared_ptr<Operation>> operations RFBENCH_GUARDED_BY(mutex);
  std::uint64_t next_client RFBENCH_GUARDED_BY(mutex) = 1;
  std::map<std::string, std::uint64_t> device_counters RFBENCH_GUARDED_BY(mutex); // plugin name -> the last number a device without serial got
  std::uint64_t next_operation RFBENCH_GUARDED_BY(mutex) = 1;
  std::atomic<bool> shutting_down{false}; // read without the mutex by the Progress of a running open

  // A finished one is dropped at the next calibration request.
  std::vector<std::pair<std::shared_ptr<Job>, std::jthread>> jobs RFBENCH_GUARDED_BY(mutex);

  std::vector<std::jthread> workers;
  std::deque<std::function<void()>> tasks RFBENCH_GUARDED_BY(pool_mutex);
  device::Mutex pool_mutex;
  std::condition_variable pool_cv;
  bool pool_stopping RFBENCH_GUARDED_BY(pool_mutex) = false;

  // Per plugin: opens of one driver run one at a time.
  std::map<std::string, std::shared_ptr<device::Mutex>> open_mutexes RFBENCH_GUARDED_BY(mutex);

  // One line per watched device.
  std::chrono::milliseconds stats_period;
  device::Mutex stats_mutex;
  std::condition_variable stats_cv;
  bool stats_stopping RFBENCH_GUARDED_BY(stats_mutex) = false;
  std::jthread stats;

  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;

  Impl(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured, device::WatchdogTiming watchdog,
       PluginHosting const &hosting, std::chrono::milliseconds stats_period, std::filesystem::path const &profile_dir);
  ~Impl();

  // device_manager.cpp
  [[nodiscard]] std::vector<std::string> plugins() const;
  void add_user(DeviceEntry &entry, std::weak_ptr<Client> const &who) const RFBENCH_REQUIRES(mutex);
  [[nodiscard]] ClientId connect();
  [[nodiscard]] std::shared_ptr<SendQueue> queue(ClientId const &client);
  void request(ClientId const &client, nlohmann::json const &message);
  // `device` is empty for a method that names none.
  struct MethodCall {
    ClientId const &client;
    std::weak_ptr<Client> const &who;
    nlohmann::json const &id;
    std::string const &method;
    std::string const &device;
    nlohmann::json const &params;
    RequestLog const &log;
  };
  struct Method {
    std::string_view name;
    bool names_device; // the params carry the device, checked before the handler runs
    void (*handle)(Impl &, MethodCall const &);
  };
  // hello first
  [[nodiscard]] static std::span<Method const> methods();
  void dispatch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &method,
                nlohmann::json const &params, RequestLog const &log);
  void do_hello(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json const &params,
                RequestLog const &log);
  void disconnect(ClientId const &client);

  // request_log.cpp
  [[nodiscard]] static std::shared_ptr<SendQueue> queue_of(std::weak_ptr<Client> const &who);
  static void reply(std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json result, RequestLog const &log);
  static void reply_event(std::weak_ptr<Client> const &who, nlohmann::json message);
  static void reply_error(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &code, std::string message,
                          std::string target, RequestLog const &log);
  [[nodiscard]] static QueuedAnswer queue_answer(std::shared_ptr<SendQueue> const &queue, ClientId const &client, nlohmann::json const &id,
                                                 nlohmann::json result, RequestLog const &log);
  [[nodiscard]] static QueuedAnswer queue_error(std::shared_ptr<SendQueue> const &queue, ClientId const &client, nlohmann::json const &id,
                                                std::string const &code, std::string message, std::string target, RequestLog const &log);
  [[nodiscard]] static QueuedAnswer refuse(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &code, std::string message,
                                           RequestLog const &log, std::string target = "");
  [[nodiscard]] static QueuedAnswer refuse(std::weak_ptr<Client> const &who, nlohmann::json const &id, Refusal const &refusal, RequestLog const &log);
  [[nodiscard]] static QueuedAnswer answer(std::weak_ptr<Client> const &who, nlohmann::json const &id, Answer result, RequestLog const &log);

  // Nothing, or to use the device, which a calibration forbids.
  enum class Need : std::uint8_t { device, use };
  [[nodiscard]] std::expected<std::shared_ptr<DeviceEntry>, Refusal> find_entry(std::string const &device_id, Need need = Need::device) const
      RFBENCH_REQUIRES(mutex);
  static void write_answer(QueuedAnswer const &queued);
  void push_to_watchers(DeviceEntry const &entry, nlohmann::json const &message) RFBENCH_REQUIRES(mutex);
  void stats_loop();
  void stop_stats();

  // discovery.cpp
  void do_discover(std::weak_ptr<Client> const &who, nlohmann::json const &id, bool local, RequestLog const &log);
  void discover_round(std::weak_ptr<Client> const &who, nlohmann::json const &id, bool local, RequestLog const &log);
  [[nodiscard]] static auto listing_key(std::string const &address, std::string const &label);
  void finish_discover(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::shared_ptr<std::vector<device::Found>> const &found,
                       RequestLog const &log);
  [[nodiscard]] device::Found const *discovered_of(std::string const &address) RFBENCH_REQUIRES(mutex);
  [[nodiscard]] device::DiscoveryContext discovery_context(std::vector<std::string> configured_addresses);
  void probe_serial(std::string const &address, std::shared_ptr<device::PluginLibrary> const &library);
  void do_list(std::weak_ptr<Client> const &who, nlohmann::json const &id, RequestLog const &log);

  // open_close.cpp
  void send_opening(std::shared_ptr<DeviceEntry> const &entry, nlohmann::json params, std::string note);
  void send_log(std::shared_ptr<DeviceEntry> const &entry, std::string level, std::string message,
                std::optional<std::weak_ptr<Client>> const &opening);
  [[nodiscard]] std::shared_ptr<device::Mutex> open_mutex(std::string const &plugin);
  [[nodiscard]] std::string next_device_id(std::string const &plugin, std::string const &serial, std::string const &address) RFBENCH_REQUIRES(mutex);
  [[nodiscard]] QueuedAnswer answer_open(std::weak_ptr<Client> const &who, nlohmann::json const &id, DeviceEntry &entry, RequestLog const &log) const
      RFBENCH_REQUIRES(mutex);
  std::shared_ptr<DeviceEntry> start_open(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &address,
                                          std::shared_ptr<device::PluginLibrary> const &library, std::string const &plugin, RequestLog const &log)
      RFBENCH_REQUIRES(mutex);
  void do_open(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &address, RequestLog const &log);
  void run_open(std::shared_ptr<DeviceEntry> const &entry);
  void finish_close(std::shared_ptr<DeviceEntry> const &entry);
  void fail_open(std::shared_ptr<DeviceEntry> const &entry, device::Error const &error);
  void do_close(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                nlohmann::json const &params, RequestLog const &log);
  void push_closed(DeviceEntry const &entry, std::optional<device::Error> const &reason) RFBENCH_REQUIRES(mutex);
  void on_closed(DeviceEntry &entry, std::optional<device::Error> reason);

  // watch.cpp
  [[nodiscard]] static std::map<device::Id, Delivery> default_modes(device::Schema const &schema);
  [[nodiscard]] static Parsed<std::map<device::Id, Delivery>> watch_modes(DeviceEntry const &entry, nlohmann::json const &params);
  void do_watch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                nlohmann::json const &params, RequestLog const &log);
  void do_unwatch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                  RequestLog const &log);
  [[nodiscard]] static nlohmann::json values_event(DeviceEntry const &entry, device::Values const &values, std::uint64_t sequence);
  static void merge_values(Cache &cache, device::Values const &values, std::uint64_t sequence);
  [[nodiscard]] static nlohmann::json fraction_json(double fraction);
  [[nodiscard]] nlohmann::json until_json(std::optional<steady_time> until) const;
  void on_schema(DeviceEntry &entry, device::Schema schema, device::Values values, std::uint64_t sequence);
  void on_values(DeviceEntry &entry, device::Values values, std::uint64_t sequence);
  void on_acquire_started(DeviceEntry &entry);
  void on_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &raw);
  // A whole sweep for a running monitor.
  struct Judging {
    std::shared_ptr<DeviceMonitor> monitor;
    std::shared_ptr<device::Frame const> frame;
    std::shared_ptr<device::Schema const> schema;
  };
  [[nodiscard]] std::optional<Judging> deliver_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &raw);
  // One frame on its way to the watchers, encoded once for those without layer-2 settings.
  struct Outgoing {
    std::shared_ptr<device::Frame const> frame;
    device::Schema const &schema; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): lives for one call
    std::optional<nlohmann::json> extra = std::nullopt;
    EncodedFrame shared = nullptr;
  };
  void send_frame(DeviceEntry &entry, ClientId const &watcher, Outgoing &outgoing) RFBENCH_REQUIRES(mutex);
  void on_busy(DeviceEntry &entry, std::optional<steady_time> until, std::string note);
  void on_unresponsive(DeviceEntry &entry, std::optional<steady_time> since);
  void on_progress(DeviceEntry &entry, device::OperationId operation, double fraction, std::string note);

  // iq_streams.cpp
  void feed_computed(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &frame, std::vector<std::shared_ptr<IqJob>> &retired)
      RFBENCH_REQUIRES(mutex);
  void run_job(std::stop_token const &stop, DeviceEntry &entry, IqJob &job);
  void deliver_computed(DeviceEntry &entry, IqJob const &job, std::shared_ptr<device::Frame const> const &computed) RFBENCH_REQUIRES(mutex);

  // record.cpp
  void do_record_start(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                       nlohmann::json const &params, RequestLog const &log);
  void do_record_stop(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                      RequestLog const &log);
  void do_recordings_list(std::weak_ptr<Client> const &who, nlohmann::json const &id, RequestLog const &log);
  void do_recordings_delete(std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json const &params, RequestLog const &log);
  void on_recording(DeviceEntry &entry, RecordStatus const &status);
  void push_state(DeviceEntry const &entry, SendQueue &queue) const RFBENCH_REQUIRES(mutex);
  [[nodiscard]] static nlohmann::json recording_event(DeviceEntry const &entry, RecordStatus const &status);
  [[nodiscard]] bool being_recorded(std::string const &name) const RFBENCH_REQUIRES(mutex);
  void drop_recorder(DeviceEntry &entry);

  // monitor.cpp
  Answer monitor_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  Answer monitor_stop(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  Answer monitor_clear(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  Answer monitor_events(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  [[nodiscard]] static nlohmann::json monitor_event(DeviceEntry const &entry);
  void judge(DeviceEntry &entry, Judging const &sweep);
  void end_monitor(DeviceEntry &entry, bool lost);
  [[nodiscard]] bool being_monitored(std::string const &name) const RFBENCH_REQUIRES(mutex);
  void do_monitor_logs(std::weak_ptr<Client> const &who, nlohmann::json const &id, RequestLog const &log);
  void do_monitor_delete(std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json const &params, RequestLog const &log);

  // measure_requests.cpp, measure_memory.cpp
  struct MeasureRequest; // measure_requests_internal.hpp
  void do_measure(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &method,
                  std::string const &device_id, nlohmann::json const &params, RequestLog const &log);
  void show_again(DeviceEntry &entry, ClientId const &client, device::Stream const &stream) RFBENCH_REQUIRES(mutex);
  static void drop_measures(DeviceEntry &entry, ClientId const &client);
  [[nodiscard]] static EncodedFrame measured_frame(DeviceEntry &entry, ClientId const &client, std::shared_ptr<device::Frame const> const &frame,
                                                   measure::Memory &memory, nlohmann::json const &input_extra);
  // Writes the continuous parameter.
  static void stop_continuous_run(DeviceEntry &entry, std::string const &stream, std::string const &reason);

  // write_action.cpp
  void do_read(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id, nlohmann::json const &params,
               RequestLog const &log);
  void answer_read(DeviceEntry &entry, std::weak_ptr<Client> const &who, nlohmann::json const &id, device::Result<device::Values> result,
                   RequestLog const &log);
  void do_write(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id, nlohmann::json const &params,
                RequestLog const &log);
  void do_run(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
              nlohmann::json const &params, RequestLog const &log);
  void do_cancel(std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json const &params, RequestLog const &log);

  // calibration.cpp; the mutex is also held for label_calibration and calibrate_frame.
  void do_calibration(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &method,
                      std::string const &device_id, nlohmann::json const &params, RequestLog const &log);
  static Answer calibration_save(DeviceEntry const &entry);
  Answer calibration_clear(DeviceEntry &entry) RFBENCH_REQUIRES(mutex);
  Answer calibration_load(DeviceEntry &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  Answer calibration_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, Vna const &vna, std::string const &method,
                           nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  std::shared_ptr<Job> new_job(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, JobKind what,
                               std::shared_ptr<DeviceEntry> const &other = nullptr) RFBENCH_REQUIRES(mutex);
  void prune_jobs() RFBENCH_REQUIRES(mutex);
  Answer calibration_manual(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, Vna const &vna, std::string const &method,
                            nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  Answer manual_start(DeviceEntry &entry, Vna const &vna, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  Answer manual_measure(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, Vna const &vna, nlohmann::json const &params)
      RFBENCH_REQUIRES(mutex);
  Answer manual_solve(DeviceEntry &entry) RFBENCH_REQUIRES(mutex);
  // calibration_manual.cpp
  void publish_manual(DeviceEntry &entry, std::string const &ended = {}) RFBENCH_REQUIRES(mutex);
  static nlohmann::json manual_event(DeviceEntry const &entry, std::string const &ended = {});
  void check_manual(DeviceEntry &entry) RFBENCH_REQUIRES(mutex);
  void do_kits(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &method,
               nlohmann::json const &params, RequestLog const &log);
  static void label_calibration(DeviceEntry &entry, device::Values &values, bool announce = false);
  void publish_calibration(DeviceEntry &entry) RFBENCH_REQUIRES(mutex);
  [[nodiscard]] static std::shared_ptr<device::Frame const> calibrate_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &raw);
  // device_events.cpp: the job that runs collects the raw frame
  static void offer_to_job(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &raw);
  [[nodiscard]] static nlohmann::json schema_event(DeviceEntry const &entry);
  void stop_jobs();

  class JobCalls; // the calls a job's thread makes on a device and waits for

  // calibration_sequence.cpp: the threads of a calibration with a module and of a manual calibration's step
  class VnaSweeps;
  class EcalSequence;
  class ManualStepSequence;
  void start_ecal(std::shared_ptr<Job> const &run, std::shared_ptr<DeviceEntry> const &entry, std::shared_ptr<DeviceEntry> const &module,
                  Vna const &vna, Ecal const &ecal, ModuleRequest request) RFBENCH_REQUIRES(mutex);
  void start_manual_step(std::shared_ptr<Job> const &run, std::shared_ptr<DeviceEntry> const &entry, Vna const &vna, std::string step)
      RFBENCH_REQUIRES(mutex);

  // level_calibration.cpp, level_sequence.cpp
  void do_level(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &method,
                std::string const &device_id, nlohmann::json const &params, RequestLog const &log);
  Answer level_request(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, std::string const &method, nlohmann::json const &params)
      RFBENCH_REQUIRES(mutex);
  Answer level_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  [[nodiscard]] std::shared_ptr<device::Frame const> level_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &frame)
      RFBENCH_REQUIRES(mutex);
  [[nodiscard]] static nlohmann::json level_event(DeviceEntry const &entry);
  [[nodiscard]] static nlohmann::json level_of_recording(DeviceEntry const &entry, device::Stream const &stream);
  void activate_level(DeviceEntry &entry, std::shared_ptr<measure::LevelCalibration const> calibration) RFBENCH_REQUIRES(mutex);
  void autoload_level(DeviceEntry &entry) RFBENCH_REQUIRES(mutex);
  class LevelSequence;
  class ToneCalls; // a generator and a receiver that reads its tone
  class ResponseSequence;

  // A device's run of several writes and sweeps, which answers with its operation.
  using StartRun = Answer (Impl::*)(ClientId const &, std::shared_ptr<DeviceEntry> const &, nlohmann::json const &);
  template <StartRun Start> void do_run_of(MethodCall const &call);
  // Why no such run can start now.
  [[nodiscard]] static std::optional<Refusal> occupied(DeviceEntry const &entry);

  // sweep_calls_internal.hpp
  class SweepCalls;

  // autoset.cpp
  Answer autoset_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  Answer response_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  class AutosetSequence;

  // preset.cpp
  Answer preset_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  class PresetSequence;

  // run_requests.cpp, run_sequence.cpp
  Answer run_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  Answer run_continue(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  Answer run_stop(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  Answer run_clear(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  Answer run_estimate(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params) RFBENCH_REQUIRES(mutex);
  void time_sweep(DeviceEntry &entry, device::Frame const &frame) const RFBENCH_REQUIRES(mutex);
  void launch_run(std::shared_ptr<DeviceEntry> const &entry) RFBENCH_REQUIRES(mutex);
  static void add_run_streams(device::Schema &schema);
  [[nodiscard]] static nlohmann::json run_event(DeviceEntry const &entry);
  void publish_run(DeviceEntry &entry, bool force) RFBENCH_REQUIRES(mutex);
  void send_result(DeviceEntry &entry, std::optional<ClientId> const &only = std::nullopt) RFBENCH_REQUIRES(mutex);
  class RunSequence;

  // stop() lets the threads end once the queue is empty.
  void post(std::function<void()> task);
  void worker_loop();
  void stop_workers();
};

} // namespace rfbench::server

#endif
