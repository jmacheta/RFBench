#ifndef RFBENCH_MEASURE_MARKERS_HPP
#define RFBENCH_MEASURE_MARKERS_HPP

#include <complex>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/formats.hpp"
#include "rfbench/measure/traces.hpp"
#include "rfbench/transport/contract.hpp"

// Markers: their rules, what they read and their readouts.

namespace rfbench::measure {

// Where a marker is placed.
enum class MarkerKind : std::uint8_t { x, peak, min, next_peak, peak_left, peak_right, ndb, noise };

/** Placed from an earlier marker, which `of` names. */
constexpr bool is_relative(MarkerKind kind) {
  return kind == MarkerKind::next_peak || kind == MarkerKind::peak_left || kind == MarkerKind::peak_right || kind == MarkerKind::ndb;
}

// One marker rule; it refers only to markers before it in the list.
struct MarkerSpec {
  std::string id;
  device::Id channel;      // "" = the trace's channel
  std::uint8_t memory = 0; // 1–4: on that memory of the trace instead of the trace
  MarkerKind kind = MarkerKind::peak;
  std::uint8_t trace_no = 1; // the layer-2 trace the marker sits on
  double x = 0;              // kind x: the position in the frame's x unit
  std::string of;            // next_peak, ndb: an earlier marker
  double db = 3;             // ndb: how far below `of`, dB
  std::string reference;     // "" or an earlier marker: the readout adds dx and dy to it
  bool track = true;         // peak, next_peak: search every frame, or once and then stay at that x
  bool enabled = true;       // false: not evaluated, no readout, not drawn

  /**
   * Whether two markers are the same rule.
   *
   * @param other the other marker
   *
   * @return true when every field is equal
   */
  bool operator==(MarkerSpec const &other) const = default;
};

// One marker's result on one frame.
struct Readout {
  std::string id;
  device::Id channel;
  std::uint8_t memory = 0; // read on that memory of its trace
  std::string unit;        // the channel's unit
  bool found = false;
  double x = 0;
  std::optional<double> y;                   // the level in the channel's unit (real channels)
  std::optional<std::complex<double>> value; // the value of its point (complex channels)
  std::optional<PointFormats> formats;       // every format of the point (complex channels)
  std::optional<double> dx;
  std::optional<double> dy; // dB, or the plain difference for a unit without a power scale
  std::string dy_unit;      // "" without dy
  std::optional<double> left;
  std::optional<double> right;
  std::optional<double> noise; // a noise marker: the noise power density N, in noise_unit
  std::string noise_unit;      // "" without a density
  std::vector<std::string> warnings;
};

// What the noise density reads from a frame's provenance and the layer-2 mode.
struct Provenance {
  std::optional<double> rbw = std::nullopt;        // the parameter tagged spectrum.rbw, Hz
  std::optional<double> enbw_ratio = std::nullopt; // the parameter tagged spectrum.enbw_ratio; nullopt when absent
  std::string detector;                            // the spectrum.detector tag_value of the channel the marker reads
  std::string device_trace_mode;                   // the spectrum.trace_mode tag_value, "" when absent
};

// Where one marker evaluates on a frame: its channel's index and the mode of the trace it sits on.
struct MarkerPlace {
  std::optional<std::size_t> channel; // the frame's channel index; nullopt: no channel resolves, not found
  TraceMode mode = TraceMode::clear_write;
};

/**
 * The marker readouts of one frame.
 *
 * @param frame the (processed) frame
 * @param schema the device's schema, for the tags of the provenance
 * @param markers the marker rules, already checked
 * @param places where each marker evaluates, one per marker in order
 * @param excursion the peak excursion of next_peak, peak_left and peak_right, dB
 * @param aperture the group delay aperture, for the `delay` format of a complex readout
 *
 * @return one readout per marker, in order
 */
[[nodiscard]] std::vector<Readout> evaluate_markers(device::Frame const &frame, device::Schema const &schema, std::vector<MarkerSpec> const &markers,
                                                    std::vector<MarkerPlace> const &places, double excursion, DelayAperture const &aperture = {})
    RFBENCH_PRE(places.size() == markers.size() && excursion >= 0);

} // namespace rfbench::measure

#endif
