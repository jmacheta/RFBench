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
#include <mutex>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <expected>

#include <nlohmann/json.hpp>

#include "../calibration.hpp"
#include "../recorder.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/measure/level.hpp"
#include "rfbench/measure/measure.hpp"
#include "rfbench/server/device_manager.hpp"
#include "rfbench/server/logging.hpp"
#include "rfbench/transport/usb_serial.hpp"

// The server core's internal interface: the DeviceManager::Impl class, the structs and helpers more than one source
// file shares, and the constants; everything else stays file-local. The sources are split by concern:
// device_manager.cpp (the clients and the request dispatch), discovery.cpp, open_close.cpp, watch.cpp,
// write_action.cpp, calibration.cpp, calibration_file.cpp, calibration_sequence.cpp, calibration_manual.cpp, calibration_kits.cpp,
// measure_requests.cpp with measure_settings.cpp, measure_files.cpp, measure_header.cpp and measure_memory.cpp,
// iq_streams.cpp, record.cpp, request_log.cpp and send_queue.cpp.

namespace rfbench::server {

using device::user_data_directory;
using std::views::enumerate;
using std::views::iota;

// How long one discovery round may take.
constexpr auto discover_deadline = std::chrono::seconds(5);
// The threads that run discovery, Driver::open and DeviceRunner::close.
constexpr std::size_t worker_count = 4;

using steady_time = std::chrono::steady_clock::time_point;

// The name of a Level as the device.log event spells it.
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

// The events of the protocol; event() takes no other name.
inline constexpr std::array<std::string_view, 14> event_names{
    "calibration.level", "calibration.level.prompt", "calibration.manual", "device.busy",   "device.closed",       "device.log",
    "device.opening",    "device.recording",         "device.progress",    "device.schema", "device.unresponsive", "device.values",
    "operation.done",    "operation.progress"};

// An event name, checked against the list at compile time.
struct EventName {
  std::string_view name;
  // NOLINTNEXTLINE(google-explicit-constructor,hicpp-explicit-conversions): event("device.log", ...) reads as before
  consteval EventName(char const *event_name) : name{event_name} {
    if(std::ranges::find(event_names, name) == event_names.end()) {
      throw "not a protocol event";
    }
  }
};

// One event of the protocol: {"event": name, "params": ...}.
inline nlohmann::json event(EventName event_name, nlohmann::json params) {
  return nlohmann::json{{"event", std::string(event_name.name)}, {"params", std::move(params)}};
}

// What one request carries to its answer: the method, its id and when it arrived, so that the log of the answer names
// them and gives the time it took.
struct RequestLog {
  std::string method;
  std::string id;
  steady_time begin;
};

// One answer queued under the manager mutex, with the line its log gets once the mutex is released.
struct QueuedAnswer {
  std::string line;                           // empty when nothing was answered
  device::Level level = device::Level::debug; // warning for a refusal
};

// The frame statistics of one device for the window that has not been logged yet.
struct FrameStats {
  steady_time window_begin{}; // when the window started, with the first watcher
  std::uint64_t frames = 0;   // frames since then
  double interval_sum_ms = 0; // sum of the times between two frames
  double interval_max_ms = 0; // the longest of them
  double acquire_sum_ms = 0;  // sum of the times from the start of an acquire to a frame
  steady_time last_frame{};   // when the last frame came
  bool has_last_frame = false;
  steady_time acquire_begin{}; // when the running acquire began

  // Starts a new window at a moment; the acquire that is running keeps its start.
  void new_window(steady_time now) {
    auto const acquire = acquire_begin;
    *this = FrameStats{};
    window_begin = now;
    acquire_begin = acquire;
  }
};

struct IqJob;

// The `input_warning` header field of one frame's warning (watch.cpp).
[[nodiscard]] nlohmann::json input_warning_json(measure::InputWarning const &warning);

// Why a request is refused: the protocol's code and the text.
struct Refusal {
  std::string code;
  std::string message;
};

// The result of a request, or its refusal.
using Answer = std::expected<nlohmann::json, Refusal>;

inline std::unexpected<Refusal> refused(std::string code, std::string message) {
  return std::unexpected(Refusal{.code = std::move(code), .message = std::move(message)});
}

// The entries of a choice's comma-separated `tag_value`, without blanks around them.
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

struct Vna; // a network analyzer by its parameters' tags (calibration_internal.hpp)

class DeviceManager::Impl {
public:
  // One connected client and its queue.
  struct Client {
    ClientId id;
    std::shared_ptr<SendQueue> queue;
    bool greeted = false;
  };

  // What the manager remembers of one device: the last schema, the merged values and the last busy state.
  struct Cache {
    device::Schema schema;
    bool has_schema = false;
    device::Values values;
    std::uint64_t settings_sequence = 1;
    std::optional<steady_time> busy_until;
    std::string busy_note;
    std::optional<steady_time> unresponsive_since;
    device::Value plugin_calibration; // what the plugin itself last reported as `vna.calibration`
    // The schema the threads of the computed streams read IQ frames with, and the one layer 2 reads their results with.
    std::shared_ptr<device::Schema const> schema_of_iq;
    std::shared_ptr<device::Schema const> spectrum_schema;
  };

  // A request waiting for the result of a device.open.
  struct OpenWaiter {
    nlohmann::json id;
    std::weak_ptr<Client> client;
    RequestLog log;
  };

  struct DeviceEntry;

  // An action the manager started: oN for the protocol, the runner's id for cancel, its client and the device entry that
  // runs it (a reopened device of the same id is another entry).
  struct Operation {
    std::string id;
    device::OperationId runner_op = 0;
    std::string device;
    std::weak_ptr<DeviceEntry> entry;
    ClientId client;
    std::shared_ptr<CalibrationRun> calibration; // set for an operation the server runs itself
  };

  // The RunnerEvents of one device; it refers to its entry by reference.
  class DeviceEvents final : public device::RunnerEvents {
  public:
    DeviceEvents(Impl &manager, DeviceEntry &entry) : manager(manager), entry(entry) {}

    void schema(device::Schema schema, device::Values values, std::uint64_t settings_sequence) override {
      manager.on_schema(entry, std::move(schema), values, settings_sequence);
    }
    void values(device::Values values, std::uint64_t settings_sequence) override { manager.on_values(entry, values, settings_sequence); }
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

  // The Host of one open attempt: it logs to the device's watchers and, while the open runs, to the client that asked.
  class PluginHost final : public device::Host {
  public:
    PluginHost(Impl &manager, std::weak_ptr<DeviceEntry> entry, std::string plugin, std::weak_ptr<Client> client)
        : manager(manager), entry(std::move(entry)), plugin(std::move(plugin)), opening(std::move(client)) {}

    void log(device::Level level, std::string message) override {
      logging::plugin_log(plugin, level, message); // the logger writes outside the manager mutex
      if(level == device::Level::trace) {
        return; // device traffic stays in the server log; the clients get debug and above
      }
      manager.send_log(entry.lock(), level_name(level), std::move(message), opening);
    }

    [[nodiscard]] device::Level log_level() const override { return logging::level(); }

    [[nodiscard]] std::filesystem::path data_directory() const override {
      std::call_once(data_once, [this] { directory = user_data_directory(plugin); });
      return directory;
    }

    // The open is answered or failed: its logs go to the watchers of the device. Under the manager mutex, because
    // send_log reads opening under it and a plugin thread may still be logging.
    void open_finished() {
      std::scoped_lock const lock{manager.mutex};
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

  // One open device: its runner, its events, its watchers and its cache.
  struct DeviceEntry {
    std::string id; // <plugin>_<serial> or <plugin>_<n>
    std::string address;
    std::string plugin;
    std::string label;
    std::string serial; // from the remembered discovery, for the plugin and serial match of device.open
    std::shared_ptr<DeviceEvents> events;
    // Null until the first schema event; declared after the events, so that closing the runner still finds them alive.
    std::shared_ptr<device::DeviceRunner> runner;
    std::set<ClientId> watchers;
    std::set<ClientId> users; // who opened or watched it and has not closed or disconnected: a close by one of several leaves it
    Cache cache;
    FrameStats stats;
    std::vector<OpenWaiter> opening;
    std::shared_ptr<device::PluginLibrary> library;
    bool dead = false;                              // the device closed itself; no request joins it any more
    bool closing = false;                           // device.close took it; it keeps its id and address until the runner has closed
    std::optional<ClientId> closer;                 // whose device.close it was
    std::shared_ptr<CalibrationRun> calibrating;    // the calibration that uses the device; nobody else writes to it
    std::unique_ptr<ActiveCalibration> calibration; // the correction of a VNA's frames
    std::shared_ptr<ManualCalibration> manual;      // the manual calibration under way; it outlives its client
    // The active level calibration of a receiver, and per stream what it last said of the channels.
    std::shared_ptr<measure::LevelCalibration const> level;
    std::map<device::Id, std::vector<measure::LevelChannel>> level_status;
    // Opens that arrived while it was closing; they run once it has left the table.
    std::vector<std::function<void()>> after_close;
    // Layer 2: the processor of each client and trace stream that has settings.
    std::map<std::pair<ClientId, device::Id>, measure::Processor> measures;
    // The computations on the IQ streams (iq_streams.cpp); cleared without the mutex once the runner is closed.
    std::vector<std::shared_ptr<IqJob>> jobs;
    // Layer 2: the memory of each client and trace stream the fan-out has delivered a frame of.
    std::map<std::pair<ClientId, device::Id>, measure::Memory> memories;
    // The device's last frame per stream, the raw one, for the measure.load check's channel units.
    std::map<device::Id, std::shared_ptr<device::Frame const>> last_frames;
    // The IQ recording; `recording` while it runs. Destroyed, and so joined, without the mutex (record.cpp).
    bool recording = false;
    std::shared_ptr<Recorder> recorder;

    // A device answers requests only once its first schema event filled the cache, and none after it closed itself.
    [[nodiscard]] bool ready() const { return runner != nullptr && cache.has_schema && !dead && !closing; }
  };

  // The Progress of a Driver::open: it reports to the clients that asked, and returns close once the server shuts down.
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

  // The runners' clock; declared first so that it outlives every runner and its thread.
  device::SteadyClock clock;
  // The pairing the steady times of the plugins are converted with when they are encoded.
  steady_time steady_base;
  std::chrono::system_clock::time_point system_base;
  // The watchdog spans of every runner; the tests lower them.
  device::WatchdogTiming watchdog;

  std::vector<std::string> configured;
  std::map<std::string, std::shared_ptr<device::PluginLibrary>> loaded_plugins; // plugin name -> the loaded module
  std::vector<std::string> plugin_order;
  std::string const run = std::to_string(std::chrono::system_clock::now().time_since_epoch().count()); // in `hello`

  std::mutex mutex;
  std::map<ClientId, std::shared_ptr<Client>> clients;
  std::map<std::string, std::shared_ptr<DeviceEntry>> devices;  // device id -> entry
  std::map<std::string, std::weak_ptr<DeviceEntry>> by_address; // address -> entry, open or being opened
  std::map<std::string, device::Found> discovered;              // address -> what discovery said last, kept for the run
  std::set<std::string> probed;                                 // addresses the open asked its plugin's discovery about
  std::map<std::string, std::string> address_ids;               // address -> the id a device without serial got
  // Keyed by the operation's protocol id (oN), set before run(), so the done callback can always find and erase it.
  std::map<std::string, std::shared_ptr<Operation>> operations;
  std::uint64_t next_client = 1;
  std::map<std::string, std::uint64_t> device_counters; // plugin name -> the last id number a serial-less device got
  std::uint64_t next_operation = 1;
  std::atomic<bool> shutting_down{false}; // read without the mutex by the Progress of a running open

  // The threads of the calibrations; a finished one is dropped at the next calibration request.
  std::vector<std::pair<std::shared_ptr<CalibrationRun>, std::jthread>> calibrations;

  // The worker pool: discovery, Driver::open and DeviceRunner::close.
  std::vector<std::jthread> workers;
  std::deque<std::function<void()>> tasks;
  std::mutex pool_mutex;
  std::condition_variable pool_cv;
  bool pool_stopping = false;

  // One mutex per plugin around Driver::open; opens of one driver run one at a time.
  std::map<std::string, std::shared_ptr<std::mutex>> open_mutexes;

  // The frame statistics: one line per open device that has watchers, every stats_period.
  std::chrono::milliseconds stats_period;
  std::mutex stats_mutex;
  std::condition_variable stats_cv;
  bool stats_stopping = false;
  std::jthread stats;

  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;

  Impl(std::vector<std::filesystem::path> plugin_dirs, std::vector<std::string> configured, device::WatchdogTiming watchdog,
       PluginHosting const &hosting, std::chrono::milliseconds stats_period);
  ~Impl();

  // The clients and the request dispatch (device_manager.cpp).
  [[nodiscard]] std::vector<std::string> plugins() const;
  void add_user(DeviceEntry &entry, std::weak_ptr<Client> const &who) const; // under the manager mutex
  [[nodiscard]] ClientId connect();
  [[nodiscard]] std::shared_ptr<SendQueue> queue(ClientId const &client);
  void request(ClientId const &client, nlohmann::json const &message);
  // One request as a method's handler gets it; device is empty for a method that names none.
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
  // The methods of the protocol, hello first.
  [[nodiscard]] static std::span<Method const> methods();
  void dispatch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &method,
                nlohmann::json const &params, RequestLog const &log);
  void do_hello(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json const &params,
                RequestLog const &log);
  void disconnect(ClientId const &client);

  // The answering and the logging of requests, and the frame statistics thread (request_log.cpp).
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
  // Queues the result of a request, or its refusal.
  [[nodiscard]] static QueuedAnswer answer(std::weak_ptr<Client> const &who, nlohmann::json const &id, Answer result, RequestLog const &log);

  // What a request needs of its device beside its being there: nothing, or to use it, which a calibration forbids.
  enum class Need : std::uint8_t { device, use };
  // The open device of this id, or why not; the mutex must be held.
  [[nodiscard]] std::expected<std::shared_ptr<DeviceEntry>, Refusal> find_entry(std::string const &device_id, Need need = Need::device) const;
  static void write_answer(QueuedAnswer const &queued);
  void push_to_watchers(DeviceEntry const &entry, nlohmann::json const &message);
  void stats_loop();
  void stop_stats();

  // Discovery and the device list (discovery.cpp).
  void do_discover(std::weak_ptr<Client> const &who, nlohmann::json const &id, bool local, RequestLog const &log);
  void discover_round(std::weak_ptr<Client> const &who, nlohmann::json const &id, bool local, RequestLog const &log);
  [[nodiscard]] static auto listing_key(std::string const &address, std::string const &label);
  void finish_discover(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::shared_ptr<std::vector<device::Found>> const &found,
                       RequestLog const &log);
  [[nodiscard]] device::Found const *discovered_of(std::string const &address);
  [[nodiscard]] device::DiscoveryContext discovery_context(std::vector<std::string> configured_addresses);
  void probe_serial(std::string const &address, std::shared_ptr<device::PluginLibrary> const &library);
  void do_list(std::weak_ptr<Client> const &who, nlohmann::json const &id, RequestLog const &log);

  // Open and close (open_close.cpp).
  void send_opening(std::shared_ptr<DeviceEntry> const &entry, nlohmann::json params, std::string note);
  void send_log(std::shared_ptr<DeviceEntry> const &entry, std::string level, std::string message,
                std::optional<std::weak_ptr<Client>> const &opening);
  [[nodiscard]] std::shared_ptr<std::mutex> open_mutex(std::string const &plugin);
  [[nodiscard]] std::string next_device_id(std::string const &plugin, std::string const &serial, std::string const &address);
  [[nodiscard]] QueuedAnswer answer_open(std::weak_ptr<Client> const &who, nlohmann::json const &id, DeviceEntry &entry, RequestLog const &log) const;
  std::shared_ptr<DeviceEntry> start_open(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &address,
                                          std::shared_ptr<device::PluginLibrary> const &library, std::string const &plugin, RequestLog const &log);
  void do_open(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &address, RequestLog const &log);
  void run_open(std::shared_ptr<DeviceEntry> const &entry);
  void finish_close(std::shared_ptr<DeviceEntry> const &entry);
  void fail_open(std::shared_ptr<DeviceEntry> const &entry, device::Error const &error);
  void do_close(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                nlohmann::json const &params, RequestLog const &log);
  void push_closed(DeviceEntry const &entry, std::optional<device::Error> const &reason);
  void on_closed(DeviceEntry &entry, std::optional<device::Error> reason);

  // Watch and the frame fan-out, and the runner's data events (watch.cpp).
  [[nodiscard]] static std::map<device::Id, std::string> watch_modes(DeviceEntry const &entry, nlohmann::json const &params, std::string &why);
  void do_watch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                nlohmann::json const &params, RequestLog const &log);
  void do_unwatch(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                  RequestLog const &log);
  [[nodiscard]] static nlohmann::json values_event(DeviceEntry const &entry, device::Values const &values, std::uint64_t sequence);
  static void merge_values(Cache &cache, device::Values const &values, std::uint64_t sequence);
  [[nodiscard]] static nlohmann::json fraction_json(double fraction);
  [[nodiscard]] nlohmann::json until_json(std::optional<steady_time> until) const;
  void on_schema(DeviceEntry &entry, device::Schema schema, device::Values const &values, std::uint64_t sequence);
  void on_values(DeviceEntry &entry, device::Values const &values, std::uint64_t sequence);
  void on_acquire_started(DeviceEntry &entry);
  void on_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &raw);
  void on_busy(DeviceEntry &entry, std::optional<steady_time> until, std::string note);
  void on_unresponsive(DeviceEntry &entry, std::optional<steady_time> since);
  void on_progress(DeviceEntry &entry, device::OperationId operation, double fraction, std::string note);

  // The computed streams of IQ (iq_streams.cpp).
  void feed_computed(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &frame, std::vector<std::shared_ptr<IqJob>> &retired);
  void run_job(std::stop_token const &stop, DeviceEntry &entry, IqJob &job);
  void deliver_computed(DeviceEntry &entry, IqJob const &job, std::shared_ptr<device::Frame const> const &computed);

  // The IQ recordings (record.cpp). The mutex is held for recording_event and being_recorded.
  void do_record_start(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                       nlohmann::json const &params, RequestLog const &log);
  void do_record_stop(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                      RequestLog const &log);
  void do_recordings_list(std::weak_ptr<Client> const &who, nlohmann::json const &id, RequestLog const &log);
  void do_recordings_delete(std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json const &params, RequestLog const &log);
  void on_recording(DeviceEntry &entry, RecordStatus const &status);
  void push_state(DeviceEntry const &entry, SendQueue &queue) const;
  [[nodiscard]] static nlohmann::json recording_event(DeviceEntry const &entry, RecordStatus const &status);
  [[nodiscard]] bool being_recorded(std::string const &name) const;
  void drop_recorder(DeviceEntry &entry);

  // Layer 2: the measure.* requests and the processed frames (measure_requests.cpp, measure_memory.cpp).
  struct MeasureRequest; // measure_requests_internal.hpp
  void do_measure(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &method,
                  std::string const &device_id, nlohmann::json const &params, RequestLog const &log);
  static void drop_measures(DeviceEntry &entry, ClientId const &client);
  [[nodiscard]] static EncodedFrame measured_frame(DeviceEntry &entry, ClientId const &client, std::shared_ptr<device::Frame const> const &frame,
                                                   measure::Memory &memory, nlohmann::json const &input_extra);
  // The stop on fail of one stream: the write of the continuous parameter.
  static void stop_continuous_run(DeviceEntry &entry, std::string const &stream, std::string const &reason);

  // The reads, writes, actions and cancels that reach the device (write_action.cpp).
  void do_read(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id, nlohmann::json const &params,
               RequestLog const &log);
  void answer_read(DeviceEntry &entry, std::weak_ptr<Client> const &who, nlohmann::json const &id, device::Result<device::Values> result,
                   RequestLog const &log);
  void do_write(std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id, nlohmann::json const &params,
                RequestLog const &log);
  void do_run(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
              nlohmann::json const &params, RequestLog const &log);
  void do_cancel(std::weak_ptr<Client> const &who, nlohmann::json const &id, nlohmann::json const &params, RequestLog const &log);

  // Calibration with an electronic module and the correction of the frames (calibration.cpp). The mutex is held for
  // label_calibration, publish_calibration and calibrate_frame.
  void do_calibration(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &method,
                      std::string const &device_id, nlohmann::json const &params, RequestLog const &log);
  static Answer calibration_save(DeviceEntry const &entry);
  Answer calibration_clear(DeviceEntry &entry);
  Answer calibration_load(DeviceEntry &entry, nlohmann::json const &params);
  Answer calibration_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, Vna const &vna, std::string const &method,
                           nlohmann::json const &params);
  std::shared_ptr<CalibrationRun> new_run(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry);
  Answer calibration_manual(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, Vna const &vna, std::string const &method,
                            nlohmann::json const &params);
  Answer manual_start(DeviceEntry &entry, Vna const &vna, nlohmann::json const &params);
  Answer manual_measure(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, Vna const &vna, nlohmann::json const &params);
  Answer manual_solve(DeviceEntry &entry);
  // The mutex is held for these three: the event that tells the watchers, its payload, and the end of a session whose
  // held settings changed.
  void publish_manual(DeviceEntry &entry, std::string const &ended = {});
  static nlohmann::json manual_event(DeviceEntry const &entry, std::string const &ended = {});
  void check_manual(DeviceEntry &entry);
  void do_kits(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &method,
               nlohmann::json const &params, RequestLog const &log);
  static void label_calibration(DeviceEntry &entry, device::Values &values, bool announce = false);
  void publish_calibration(DeviceEntry &entry);
  [[nodiscard]] static std::shared_ptr<device::Frame const> calibrate_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &raw);
  void stop_calibrations();

  class Sequence; // the thread of one calibration or port detection
  class RunCalls; // the calls such a thread makes on a device and waits for

  // Level calibration: the requests and the correction of the dBFS frames (level_calibration.cpp), the thread that
  // measures one (level_sequence.cpp). The mutex is held for all but do_level.
  void do_level(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &method,
                std::string const &device_id, nlohmann::json const &params, RequestLog const &log);
  Answer level_request(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, std::string const &method, nlohmann::json const &params);
  Answer level_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params);
  [[nodiscard]] std::shared_ptr<device::Frame const> level_frame(DeviceEntry &entry, std::shared_ptr<device::Frame const> const &frame);
  [[nodiscard]] static nlohmann::json level_event(DeviceEntry const &entry);
  [[nodiscard]] static nlohmann::json level_of_recording(DeviceEntry const &entry, device::Stream const &stream);
  void activate_level(DeviceEntry &entry, std::shared_ptr<measure::LevelCalibration const> calibration);
  void autoload_level(DeviceEntry &entry);
  class LevelSequence;

  // The spurious search over several ranges (spur_sequence.cpp): spurious.run.
  void do_spurious(ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id, std::string const &device_id,
                   nlohmann::json const &params, RequestLog const &log);
  Answer spurious_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry, nlohmann::json const &params);
  class SpurSequence;

  // The worker pool: a task runs to completion; stop() lets the threads end once the queue is empty.
  void post(std::function<void()> task);
  void worker_loop();
  void stop_workers();
};

} // namespace rfbench::server

#endif
