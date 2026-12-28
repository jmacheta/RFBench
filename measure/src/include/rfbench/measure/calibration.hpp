#ifndef RFBENCH_MEASURE_CALIBRATION_HPP
#define RFBENCH_MEASURE_CALIBRATION_HPP

#include <complex>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/transport/contract.hpp"

// VNA error correction from electronic standards: the SOL and SOLT error terms of a set of raw sweeps, the correction of
// S-parameter frames with them, and the evaluation of the port detection. Pure functions, no I/O.

namespace rfbench::measure {

using Complex = std::complex<double>;

// The actual S-parameters of one standard over its own frequency grid.
struct Coefficient {
  std::vector<double> frequencies_hz; // strictly ascending
  std::vector<Complex> values;        // per frequency: Γ, or S11, S21, S12, S22 of a through
};

// The reflection standards of one calibrated VNA port: what they are and what the VNA read, one S_pp per sweep point.
struct PortStandards {
  unsigned vna_port = 1;  // 1-based
  unsigned ecal_port = 1; // 1-based
  Coefficient open;
  Coefficient shorted;
  Coefficient load;
  std::vector<Complex> raw_open;
  std::vector<Complex> raw_short;
  std::vector<Complex> raw_load;
};

// The through between two calibrated VNA ports.
struct ThroughStandard {
  unsigned first = 1;           // VNA port
  unsigned second = 2;          // VNA port
  Coefficient through;          // as the box stores it: its port 1 is the lower of the two module ports
  std::vector<Complex> raw_s11; // 1 = first, 2 = second
  std::vector<Complex> raw_s21;
  std::vector<Complex> raw_s12;
  std::vector<Complex> raw_s22;
};

// Everything the error terms are computed from.
struct CalibrationInput {
  std::vector<double> frequencies_hz;    // the calibration sweep, strictly ascending
  std::vector<PortStandards> ports;      // ascending vna_port; one port gives SOL, more give SOLT
  std::vector<ThroughStandard> throughs; // one per pair of ports
};

/**
 * Measures the throughs instead of knowing them: each is taken as reciprocal, and every VNA port as having the same match
 * driving and receiving.
 *
 * @param input the raw sweeps and the standards; the table of each through is only its approximate phase, for the sign of
 *              its S21, and is replaced with what was found
 *
 * @return nothing, or why a through was not found: an inconsistent input, a port without a solution, no sweep point inside
 *         the standards' range, or a phase that turns too far from one point to the next to be followed
 */
[[nodiscard]] std::expected<void, std::string> find_throughs(CalibrationInput &input);

// The sweeps of a through, reflect, line calibration of two ports.
struct TrlInput {
  std::vector<double> frequencies_hz; // strictly ascending
  Coefficient reflect;                // near enough to tell its sign: within 90°
  std::vector<Complex> raw_first;     // the same reflection on both ports
  std::vector<Complex> raw_second;
  ThroughStandard through; // of no length; its table is not used
  ThroughStandard line;    // its table is not used
  double line_delay_s = 0; // beyond the through, within 20°
};

/**
 * The error terms of two ports from a through, an unknown reflection and a line, as the sweeps of ideal standards. The
 * line's impedance becomes the reference impedance and the middle of the through the reference plane. Every VNA port is
 * taken as having the same match driving and receiving.
 *
 * @param input the raw sweeps
 *
 * @return the input of Calibration::solve() over the widest span where the line is 20° to 160° (or 200° to 340°, …)
 *         longer than the through; or why there is none: inconsistent sizes, no such point, or a point without a solution
 */
[[nodiscard]] std::expected<CalibrationInput, std::string> solve_trl(TrlInput const &input);

// What the correction did to a frame.
enum class Corrected : std::uint8_t {
  all,               // every point of every calibrated parameter
  partly,            // points outside the calibrated span or without a solution stay raw
  missing_parameter, // the frame lacks a parameter of the calibrated ports; unchanged
  no_frequency,      // the frame's x is not a frequency and none was given; unchanged
};

// The error terms of the calibrated ports and, cached, their values on the last frame's grid.
class Calibration {
public:
  /**
   * The error terms at every calibration sweep point inside the range of all standards.
   *
   * @param input the raw sweeps and the standards
   *
   * @return the calibration, or why there is none: an inconsistent input, no sweep point inside the standards' range, or
   *         a singular system with the port and frequency
   */
  [[nodiscard]] static std::expected<Calibration, std::string> solve(CalibrationInput const &input);

  /**
   * The calibrated VNA ports.
   *
   * @return the 1-based port numbers, ascending
   */
  [[nodiscard]] std::vector<unsigned> const &ports() const { return vna_ports; }

  /**
   * The first calibrated frequency.
   *
   * @return the frequency in Hz
   */
  [[nodiscard]] double start_hz() const RFBENCH_PRE(!frequencies.empty()) { return frequencies.front(); }

  /**
   * The last calibrated frequency.
   *
   * @return the frequency in Hz
   */
  [[nodiscard]] double stop_hz() const RFBENCH_PRE(!frequencies.empty()) { return frequencies.back(); }

  /**
   * One corrected point.
   *
   * @param frequency_hz the point's frequency
   * @param raw          the raw matrix of the calibrated ports, row-major by the order of ports(): raw[j * n + i] is S_ji
   *
   * @return the corrected matrix in the same order; nothing outside the calibrated span, for a wrong size or when the
   *         point has no solution
   */
  [[nodiscard]] std::optional<std::vector<Complex>> correct_at(double frequency_hz, std::span<Complex const> raw) const;

  /**
   * Corrects an S-parameter frame in place: the channels "s11", "s21", … of the calibrated ports, every other channel is
   * left alone. The frame's `uncalibrated` flag is cleared only when the result is Corrected::all and
   * the frame has no other complex channel, which would be raw.
   *
   * @param frame    the raw frame
   * @param fixed_hz the frequency of every point when the frame's x is not a frequency (power sweep, zero span)
   *
   * @return what was corrected
   */
  Corrected apply(device::Frame &frame, std::optional<double> fixed_hz = std::nullopt);

private:
  Calibration() = default;
  [[nodiscard]] std::size_t stride() const { return (2 * vna_ports.size() * vna_ports.size()) + vna_ports.size(); }
  bool terms_at(double frequency_hz, std::span<Complex> out) const RFBENCH_PRE(out.size() == stride());

  std::vector<unsigned> vna_ports;
  std::vector<double> frequencies;
  std::vector<Complex> terms; // stride() per frequency: n × n load/source match, n × n tracking, n directivities

  // The terms interpolated on the grid of the last frame; a point outside the span has valid = 0.
  device::Axis cached_axis;
  std::optional<double> cached_fixed_hz;
  std::vector<Complex> cached_terms;
  std::vector<std::uint8_t> cached_valid;
};

// The port detection's answer for one VNA port.
struct DetectedPort {
  std::optional<unsigned> ecal_port; // 1-based; nothing: the port is not connected to the box
  std::vector<double> deviations;    // |S_pp with box port k shorted − S_pp with all open|, k = 1..N
};

/**
 * Which calibration module port each VNA port is on: the port whose short moved S_pp the most, if by more than 0.25.
 *
 * @param measurements N + 1 measurements, the first with all box ports open, then with port k shorted; each holds the
 *                     raw S_pp per VNA port, nothing for a port that was not excited
 *
 * @return one answer per VNA port
 */
[[nodiscard]] std::vector<DetectedPort> detect_ports(std::span<std::vector<std::optional<Complex>> const> measurements);

/**
 * Checks an assignment of box ports to VNA ports, detected or chosen by hand.
 *
 * @param ecal_ports per VNA port the box port, nothing for an unused one
 *
 * @return why it cannot be calibrated, nothing when it can
 */
[[nodiscard]] std::optional<std::string> check_assignment(std::span<std::optional<unsigned> const> ecal_ports);

} // namespace rfbench::measure

#endif
