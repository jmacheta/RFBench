#ifndef RFBENCH_SERVER_CALIBRATION_HPP
#define RFBENCH_SERVER_CALIBRATION_HPP

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/mutex.hpp"
#include "rfbench/measure/calibration.hpp"
#include "rfbench/measure/kit.hpp"

namespace rfbench::server {

// The manager's mutex may be held while `mutex` is taken, never the other way.
struct CalibrationRun {
  std::string client;               // who started it
  std::string vna;                  // the device id whose frames it collects
  std::string operation;            // oN
  std::string kind = "calibration"; // as the messages name it
  bool corrected = false;           // the run takes the frames as the clients get them, not the raw ones

  device::Mutex mutex;
  std::condition_variable changed; // a call of the run finished, a frame came, or one of the flags below was set
  bool cancelled RFBENCH_GUARDED_BY(mutex) = false;
  std::string lost RFBENCH_GUARDED_BY(mutex);                              // the device that closed itself, empty while both are there
  std::shared_ptr<device::Frame const> frame RFBENCH_GUARDED_BY(mutex);    // the last raw one that has not been looked at
  std::chrono::steady_clock::time_point arrived RFBENCH_GUARDED_BY(mutex); // when `frame`, or a part of a sweep, came
  std::atomic<bool> finished{false};                                       // its thread has left the manager alone
  // Only of a level calibration: the stream whose blocks are queued in `frames` instead of `frame`.
  std::string stream;
  std::deque<std::shared_ptr<device::Frame const>> frames RFBENCH_GUARDED_BY(mutex);
  bool prompting RFBENCH_GUARDED_BY(mutex) = false;
  std::optional<double> answered_level_dbm RFBENCH_GUARDED_BY(mutex); // what the operator set, when it is not the level asked for

  // The oldest is dropped when the run falls behind.
  void queue(std::shared_ptr<device::Frame const> const &frame_in) {
    constexpr std::size_t held_frames = 256;
    device::Lock const lock{mutex};
    frames.push_back(frame_in);
    if(frames.size() > held_frames) {
      frames.pop_front();
    }
    changed.notify_all();
  }

  void cancel() {
    device::Lock const lock{mutex};
    cancelled = true;
    changed.notify_all();
  }

  void lose(std::string const &device) {
    device::Lock const lock{mutex};
    lost = device;
    changed.notify_all();
  }
};

// A reflection on a port, or the through or line between two.
struct ManualStep {
  std::string id; // "open:1", "through:1-2"
  measure::StandardKind kind = measure::StandardKind::open;
  unsigned first = 1;
  unsigned second = 0; // of a through or line, else 0
};

struct ManualCalibration {
  std::vector<unsigned> ports;        // the VNA's, ascending
  std::vector<std::string> kit_names; // per port; empty: the ideal kit
  std::vector<measure::Kit> kits;     // per port; a through is its first port's
  bool unknown_through = false;       // found by the solution, whatever the kits say
  std::optional<double> line_delay_s; // of a through, reflect, line calibration, beyond the through
  std::vector<ManualStep> steps;
  device::Values held; // the settings the sweeps were taken with
  std::vector<double> frequencies;
  // Per step the raw sweeps: S_pp of a reflection; S11, S21, S12, S22 of a through or line, 1 its first port.
  std::map<std::string, std::vector<std::vector<measure::Complex>>> measured;
};

struct ActiveCalibration {
  measure::Calibration correction;
  double level_dbm = 0; // of the calibration sweeps
  bool trl = false;
  std::string file; // what calibration.save writes
};

// For a frame whose x is not a frequency: a power sweep's stimulus frequency, zero span's start. Nothing when the provenance
// lacks it.
[[nodiscard]] std::optional<double> fixed_frequency(device::Frame const &raw, device::Schema const &schema);

} // namespace rfbench::server

#endif
