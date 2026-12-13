// The device under test of the simulated network analyzer (doc/plugins/sim.md): a band-pass filter whose S-parameters
// come from one ABCD matrix, so magnitude, phase, Smith chart and VSWR describe the same physical network.

#include "sim_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>

namespace rfbench::plugins::sim {

namespace {

using Complex = std::complex<double>;

// A two-port as its ABCD matrix.
struct Abcd {
  Complex a{1};
  Complex b{0};
  Complex c{0};
  Complex d{1};
};

Abcd operator*(Abcd const &left, Abcd const &right) {
  return Abcd{.a = (left.a * right.a) + (left.b * right.c),
              .b = (left.a * right.b) + (left.b * right.d),
              .c = (left.c * right.a) + (left.d * right.c),
              .d = (left.c * right.b) + (left.d * right.d)};
}

constexpr double z0_ohm = 50.0;
constexpr double center_hz = 2.45e9;
constexpr double fractional_bandwidth = 0.12;
constexpr double resonator_q = 300.0;
constexpr double port_line_s = 60e-12; // the electrical length of the connecting line on each port
// The 5th-order Chebyshev low-pass prototype with 0.1 dB ripple, g1..g5 (the load g6 is 1).
constexpr std::array prototype = {1.1468, 1.3712, 1.9750, 1.3712, 1.1468};

/**
 * A lossless 50 Ω line of the given delay.
 *
 * @param omega the angular frequency in rad/s
 *
 * @return its ABCD matrix
 */
Abcd port_line(double omega) {
  double const theta = omega * port_line_s;
  Complex const imag{0, 1};
  return Abcd{.a = std::cos(theta), .b = imag * z0_ohm * std::sin(theta), .c = imag * std::sin(theta) / z0_ohm, .d = std::cos(theta)};
}

} // namespace

std::array<std::complex<double>, 4> band_pass_s_parameters(double frequency_hz) {
  double const omega = two_pi * std::max(frequency_hz, 1.0); // the series resonators block DC; 1 Hz keeps it finite
  double const detune = (frequency_hz / center_hz) - (center_hz / std::max(frequency_hz, 1.0));
  Complex const imag{0, 1};
  Abcd network = port_line(omega);
  for (auto [index, element] : enumerate(prototype)) {
    // The band-pass transform: a prototype shunt C becomes a parallel resonator, a series L a series resonator.
    if (index % 2 == 0) {
      Complex const admittance = (element / (fractional_bandwidth * z0_ohm)) * ((imag * detune) + (1.0 / resonator_q));
      network = network * Abcd{.a = 1, .b = 0, .c = admittance, .d = 1};
    } else {
      Complex const impedance = (element * z0_ohm / fractional_bandwidth) * ((imag * detune) + (1.0 / resonator_q));
      network = network * Abcd{.a = 1, .b = impedance, .c = 0, .d = 1};
    }
  }
  network = network * port_line(omega);
  Complex const denominator = network.a + (network.b / z0_ohm) + (network.c * z0_ohm) + network.d;
  Complex const s11 = (network.a + (network.b / z0_ohm) - (network.c * z0_ohm) - network.d) / denominator;
  Complex const s21 = 2.0 / denominator; // reciprocal: AD - BC = 1, so S12 = S21
  Complex const s22 = (-network.a + (network.b / z0_ohm) - (network.c * z0_ohm) + network.d) / denominator;
  return {s11, s21, s21, s22};
}

} // namespace rfbench::plugins::sim
