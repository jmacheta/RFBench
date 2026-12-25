#ifndef RFBENCH_SERVER_CALIBRATION_HPP
#define RFBENCH_SERVER_CALIBRATION_HPP

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/calibration.hpp"
#include "rfbench/measure/kit.hpp"

// VNA calibration: the state the manager keeps per device. The requests and the correction of the frames are in
// calibration.cpp, the thread of one operation in calibration_sequence.cpp, the manual session in calibration_manual.cpp.

namespace rfbench::server {

// One running calibration or port detection. The manager's mutex may be held while `mutex` is taken, never the other way.
struct CalibrationRun {
  std::string client;               // who started it
  std::string vna;                  // the device id whose frames it collects
  std::string operation;            // oN
  std::string kind = "calibration"; // what runs, as the messages name it
  bool corrected = false;           // the run takes the frames as the clients get them, corrected, not the raw ones

  std::mutex mutex;
  std::condition_variable changed; // a call of the run finished, a frame came, or one of the flags below was set
  bool cancelled = false;
  std::string lost;                              // the device that closed itself, empty while both are there
  std::shared_ptr<device::Frame const> frame;    // the VNA's last raw frame that has not been looked at
  std::chrono::steady_clock::time_point arrived; // when `frame` came
  std::atomic<bool> finished{false};             // its thread has left the manager alone
  // Of a level calibration: the stream whose blocks are queued in `frames` instead of `frame`, and the operator's answers
  // to the prompts.
  std::string stream;
  std::deque<std::shared_ptr<device::Frame const>> frames;
  bool prompting = false;
  std::optional<double> answered_level_dbm; // what the operator set, when it is not the level asked for

  // Queues a frame for a run that reads `frames`, the oldest dropped when it falls behind.
  void queue(std::shared_ptr<device::Frame const> const &frame_in) {
    constexpr std::size_t held_frames = 256;
    std::scoped_lock const lock{mutex};
    frames.push_back(frame_in);
    if(frames.size() > held_frames) {
      frames.pop_front();
    }
    changed.notify_all();
  }

  void cancel() {
    std::scoped_lock const lock{mutex};
    cancelled = true;
    changed.notify_all();
  }

  void lose(std::string const &device) {
    std::scoped_lock const lock{mutex};
    lost = device;
    changed.notify_all();
  }
};

// One standard of a manual calibration: a reflection on a port, or the through between two.
struct ManualStep {
  std::string id; // "open:1", "through:1-2"
  measure::StandardKind kind = measure::StandardKind::open;
  unsigned first = 1;
  unsigned second = 0; // of a through, else 0
};

// A calibration with a mechanical kit, driven by the user. It holds the kit and the settings it was started with.
struct ManualCalibration {
  std::vector<unsigned> ports;        // the VNA's, ascending
  std::vector<std::string> kit_names; // per port; empty: the ideal kit
  std::vector<measure::Kit> kits;     // per port; a through is its first port's
  std::vector<ManualStep> steps;
  device::Values held; // the settings the sweeps were taken with
  std::vector<double> frequencies;
  // Per measured step the raw sweeps: S_pp of a reflection; S11, S21, S12, S22 of a through, 1 its first port.
  std::map<std::string, std::vector<std::vector<measure::Complex>>> measured;
};

// The calibration a VNA's frames are corrected with.
struct ActiveCalibration {
  measure::Calibration correction;
  double level_dbm = 0; // the stimulus level of the calibration sweeps
  std::string file;     // what calibration.save writes
};

// The frequency of every point of a frame whose x is not one: a power sweep's stimulus frequency, zero span's start
// frequency. Nothing when the provenance lacks it.
[[nodiscard]] std::optional<double> fixed_frequency(device::Frame const &raw, device::Schema const &schema);

} // namespace rfbench::server

#endif
