#ifndef RFBENCH_SERVER_CALIBRATION_HPP
#define RFBENCH_SERVER_CALIBRATION_HPP

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/calibration.hpp"
#include "rfbench/measure/kit.hpp"

namespace rfbench::server {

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
