#ifndef RFBENCH_SERVER_MONITOR_INTERNAL_HPP
#define RFBENCH_SERVER_MONITOR_INTERNAL_HPP

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "rfbench/measure/monitor.hpp"
#include "server_internal.hpp"

namespace rfbench::server {

// The events of a monitor, one JSON object per line.
constexpr std::string_view monitor_extension = ".jsonl";

[[nodiscard]] std::filesystem::path monitor_directory();

/** The monitor of a device: judges its sweeps, outside the manager mutex, and stores the finished events. */
struct DeviceMonitor {
  // Set at the start, constant after.
  std::string stream;
  std::string name; // of the file
  std::vector<measure::LimitSpec> limits;
  std::optional<double> threshold;
  double hysteresis_db = 0;
  double hold_s = 0;
  measure::MonitorTime started{};
  std::atomic<bool> running{true};

  DeviceMonitor(measure::Settings layer, double hysteresis, double hold)
      : hysteresis_db(hysteresis), hold_s(hold), corrections(std::move(layer)), events(hysteresis, hold) {}

  /** One whole sweep; true when the watchers are due a status. */
  [[nodiscard]] bool judge(std::shared_ptr<device::Frame const> const &frame, device::Schema const &schema);
  /** Ends the open events; a note says why in an entry of its own. */
  void stop(std::string const &note = {});
  [[nodiscard]] nlohmann::json status();
  [[nodiscard]] nlohmann::json all_events();

private:
  void store(std::vector<measure::MonitorEvent> const &finished) RFBENCH_REQUIRES(mutex);
  [[nodiscard]] nlohmann::json event_json(measure::MonitorEvent const &one) const RFBENCH_REQUIRES(mutex);

  device::Mutex mutex;
  measure::Processor corrections RFBENCH_GUARDED_BY(mutex); // the transducer chain and level offset of the client that started it
  measure::Monitor events RFBENCH_GUARDED_BY(mutex);
  std::string unit RFBENCH_GUARDED_BY(mutex);
  std::string problem RFBENCH_GUARDED_BY(mutex);
  std::uint64_t sweeps RFBENCH_GUARDED_BY(mutex) = 0;
  // Of the last status due: when, and the newest entry it held.
  std::chrono::steady_clock::time_point sent RFBENCH_GUARDED_BY(mutex){};
  std::uint64_t sent_id RFBENCH_GUARDED_BY(mutex) = 0;
};

} // namespace rfbench::server

#endif
