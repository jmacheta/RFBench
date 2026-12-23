#ifndef RFBENCH_SERVER_CALIBRATION_HPP
#define RFBENCH_SERVER_CALIBRATION_HPP

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/calibration.hpp"

// VNA calibration with an electronic calibration module: the state the manager keeps per device. The sequence that
// drives both devices and the correction of the frames are in calibration.cpp.

namespace rfbench::server {

// One running calibration or port detection. The manager's mutex may be held while `mutex` is taken, never the other way.
struct CalibrationRun {
  std::string client;    // who started it
  std::string vna;       // the device id whose frames it collects
  std::string operation; // oN

  std::mutex mutex;
  std::condition_variable changed; // a call of the run finished, a frame came, or one of the flags below was set
  bool cancelled = false;
  std::string lost;                              // the device that closed itself, empty while both are there
  std::shared_ptr<device::Frame const> frame;    // the VNA's last raw frame that has not been looked at
  std::chrono::steady_clock::time_point arrived; // when `frame` came
  std::atomic<bool> finished{false};             // its thread has left the manager alone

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
