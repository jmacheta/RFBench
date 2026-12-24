#ifndef RFBENCH_MEASURE_TIME_DOMAIN_HPP
#define RFBENCH_MEASURE_TIME_DOMAIN_HPP

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"

// The time domain transform and gate: their settings and results.

namespace rfbench::measure {

// The time gate of a stream's time domain: a window in the time domain on the transformed response; `type` `bandpass`
// keeps the interval, `notch` removes it.
struct TimeGateSpec {
  bool on = false;               // false: the gate does not apply
  double start = 0;              // the gate's low edge, s
  double stop = 0;               // the gate's high edge, s
  std::string shape = "rect";    // `rect`, `normal` (a Kaiser-edged window, β = 6) or `wide`
  std::string type = "bandpass"; // `bandpass` (keeps the interval) or `notch` (removes it)

  /**
   * Whether two gates are the same rule.
   *
   * @param other the other gate
   *
   * @return true when every field is equal
   */
  bool operator==(TimeGateSpec const &other) const = default;
};

// The time grid's point count limit: the settings check and the server's parser both refuse a count above it.
constexpr std::uint32_t max_time_domain_points = 10001;

// The time domain of a stream: the low-pass or band-pass transform of the S-parameter channels, with its window, time
// grid, velocity factor, distance-to-fault threshold and gate.
struct TimeDomainSpec {
  std::string mode = "off";                        // `off`, `lowpass_impulse`, `lowpass_step` or `bandpass`
  std::string window = "rect";                     // `rect`, `hamming`, `hann` or `kaiser`
  double kaiser_beta = 6;                          // the Kaiser window's β, used by `kaiser`
  std::optional<double> start = std::nullopt;      // the time grid's low edge, s; nullopt: 0
  std::optional<double> stop = std::nullopt;       // the time grid's high edge, s; nullopt: the alias-free range's edge
  std::uint32_t points = 1001;                     // the time grid's point count, 2–10001
  double velocity_factor = 1;                      // 0 < vf ≤ 1, for the distance
  double dtf_threshold = -30;                      // the distance-to-fault threshold, dB re full reflection
  std::optional<TimeGateSpec> gate = std::nullopt; // the time gate; nullopt: none

  /**
   * Whether two time domains are the same rule.
   *
   * @param other the other time domain
   *
   * @return true when every field is equal
   */
  bool operator==(TimeDomainSpec const &other) const = default;
};

// One distance-to-fault of a reflection channel's band-pass transform.
struct TimeDomainFault {
  double distance = 0; // the fault's distance, m
  double level_db = 0; // the fault's impulse magnitude, dB re full reflection

  /**
   * Whether two faults are the same.
   *
   * @param other the other fault
   *
   * @return true when distance and level are equal
   */
  bool operator==(TimeDomainFault const &other) const = default;
};

// The time domain's result of one frame: the time grid, the distance grid per channel kind, one response array per
// complex channel id and the distance-to-fault list per reflection channel.
struct TimeDomainResult {
  std::string mode;                                               // the mode that produced it
  std::string reason = {};                                        // why the transform refused, "" when it computed
  std::vector<std::string> warnings = {};                         // the reasons it carried, e.g. a NaN point treated as 0
  std::vector<double> time = {};                                  // the time grid, s, one per output point
  std::map<std::string, std::vector<double>> distance = {};       // the distance grid in m, keyed `reflection` and `transmission`
  std::map<device::Id, std::vector<double>> values = {};          // one response array per complex channel id
  std::map<device::Id, std::vector<TimeDomainFault>> faults = {}; // the distance-to-fault list per reflection channel
  std::optional<TimeGateSpec> gate = std::nullopt;                // the gate when it is on

  /**
   * Whether two results are the same.
   *
   * @param other the other result
   *
   * @return true when every field is equal
   */
  bool operator==(TimeDomainResult const &other) const = default;
};

} // namespace rfbench::measure

#endif
