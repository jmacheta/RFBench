// The offset-line model of a calibration kit's standards: a lossy line of the offset's delay and impedance in front of a
// capacitance (open), an inductance (short) or a resistance (load); a through is the line alone.

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <vector>

#include "rfbench/measure/kit.hpp"

namespace rfbench::measure {
namespace {

constexpr double reference_ohm = 50;
constexpr double loss_frequency_hz = 1e9; // where the offset loss is stated

} // namespace

Coefficient standard_coefficient(KitStandard const &standard, StandardKind kind, std::vector<double> const &frequencies) {
  if(standard.measured.has_value()) {
    return *standard.measured;
  }
  Coefficient out{.frequencies_hz = frequencies, .values = {}};
  for(double const frequency : frequencies) {
    double const omega = 2 * std::numbers::pi * std::max(frequency, 1.0); // 1 Hz stands for 0, where the line has no impedance
    // The skin effect of the offset line: its loss grows with √f and adds as much phase and series reactance.
    double const skin = std::sqrt(frequency / loss_frequency_hz);
    double const alpha = standard.loss_ohm_s * standard.delay_s * skin / (2 * standard.z0_ohm);
    Complex const line = standard.z0_ohm + (Complex{1, -1} * (standard.loss_ohm_s * skin / (2 * omega)));
    Complex const once = std::exp(-Complex{alpha, (omega * standard.delay_s) + alpha});
    Complex const mismatch = (line - reference_ohm) / (line + reference_ohm);
    if(kind == StandardKind::through) {
      Complex const divisor = 1.0 - (mismatch * mismatch * once * once);
      Complex const reflected = mismatch * (1.0 - (once * once)) / divisor;
      Complex const transmitted = (1.0 - (mismatch * mismatch)) * once / divisor;
      out.values.insert(out.values.end(), {reflected, transmitted, transmitted, reflected});
      continue;
    }
    auto const &terms = standard.polynomial;
    double const value = terms[0] + (frequency * (terms[1] + (frequency * (terms[2] + (frequency * terms[3])))));
    // The termination's reflection seen from the line; an open without capacitance stays finite this way.
    Complex termination;
    if(kind == StandardKind::open) {
      Complex const admitted = Complex{0, omega * value} * line;
      termination = (1.0 - admitted) / (1.0 + admitted);
    } else {
      Complex const impedance = kind == StandardKind::load ? Complex{standard.resistance_ohm, omega * terms[0]} : Complex{0, omega * value};
      termination = (impedance - line) / (impedance + line);
    }
    Complex const input = termination * once * once;
    out.values.push_back((mismatch + input) / (1.0 + (mismatch * input)));
  }
  return out;
}

} // namespace rfbench::measure
