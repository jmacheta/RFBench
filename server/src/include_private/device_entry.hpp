#ifndef RFBENCH_SERVER_DEVICE_ENTRY_HPP
#define RFBENCH_SERVER_DEVICE_ENTRY_HPP

// What the server holds of a client, a request and an open device, and what is done with one of them alone.

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "../calibration.hpp"
#include "../recorder.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/device/plugin.hpp"
#include "rfbench/device/runner.hpp"
#include "rfbench/measure/level.hpp"
#include "rfbench/measure/measure.hpp"
#include "rfbench/measure/run.hpp"
#include "rfbench/server/device_manager.hpp"

namespace rfbench::server {

using steady_time = std::chrono::steady_clock::time_point;

struct IqJob;
struct DeviceMonitor;                                               // monitor_internal.hpp
struct Job;                                                         // job_internal.hpp
struct MeasurementRun;                                              // run_internal.hpp
template <typename T> using Parsed = std::expected<T, std::string>; // or why it was refused

struct Client {
  ClientId id;
  std::shared_ptr<SendQueue> queue;
  bool greeted = false;
};

struct RequestLog {
  std::string method;
  std::string id;
  steady_time begin;
};

// Where the answer of a request goes; an open that is still running keeps it.
struct Caller {
  nlohmann::json id;
  std::weak_ptr<Client> who;
  RequestLog log;
};

// A request whose method is known. `device` is empty for a method that names none.
struct MethodCall {
  ClientId const &client;
  Caller const &caller;
  std::string const &device;
  nlohmann::json const &params;
};

// The lines are logged, and `retired` is destroyed, once the manager mutex is released.
struct QueuedAnswer {
  std::string line;                           // empty when nothing was answered
  device::Level level = device::Level::debug; // warning for a refusal
  std::string note{};                         // logged before the line
  device::Level note_level = device::Level::info;
  std::shared_ptr<void> retired{}; // its destructor may join a thread
};

// Of the window that has not been logged yet.
struct FrameStats {
  steady_time window_begin{}; // with the first watcher
  std::uint64_t frames = 0;
  double interval_sum_ms = 0; // between two frames
  double interval_max_ms = 0;
  double acquire_sum_ms = 0; // from the start of an acquire to a frame
  std::optional<steady_time> last_frame;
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

// The protocol's code, the text and what it is about.
struct Refusal {
  std::string code;
  std::string message;
  std::string target{};

  [[nodiscard]] static Refusal of(device::Error const &error) {
    return Refusal{.code = std::string{device::enum_name(error.code)}, .message = error.message, .target = error.id};
  }
};

using Answer = std::expected<nlohmann::json, Refusal>;

inline std::unexpected<Refusal> refused(std::string code, std::string message) {
  return std::unexpected(Refusal{.code = std::move(code), .message = std::move(message)});
}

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

struct DeviceEntry {
  std::string id; // <plugin>_<serial> or <plugin>_<n>
  std::string address;
  std::string plugin;
  std::string label;
  std::string serial; // from the remembered discovery
  std::shared_ptr<device::RunnerEvents> events;
  // Null until the first schema event; declared after the events, so that closing the runner still finds them alive.
  std::shared_ptr<device::DeviceRunner> runner;
  std::set<ClientId> watchers;
  std::set<ClientId> users; // who opened or watched it and has not closed or disconnected: a close by one of several leaves it
  Cache cache;
  FrameStats stats;
  std::vector<Caller> opening;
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

// oN for the protocol, the runner's id for cancel. A reopened device of the same id is another entry.
struct Operation {
  std::string id;
  device::OperationId runner_op = 0;
  std::string device;
  std::weak_ptr<DeviceEntry> entry;
  ClientId client;
  std::shared_ptr<Job> job; // set for an operation the server runs itself
};

} // namespace rfbench::server

#endif
