#ifndef RFBENCH_MEASURE_IQ_DEMOD_HPP
#define RFBENCH_MEASURE_IQ_DEMOD_HPP

#include <array>
#include <complex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "rfbench/measure/iq_view.hpp"

namespace rfbench::measure {

// One demodulated capture.
struct Demodulated {
  std::vector<float> signal;   // AM in %, FM in Hz, PM in rad, one value per sample
  std::vector<float> spectrum; // peak amplitude of a sine in the signal's unit, in dB, bin n at n steps from 0 Hz
  double spectrum_step = 0;    // Hz
  // In the order of demod_result_ids; unset: the capture does not answer it.
  std::array<std::optional<double>, demod_result_ids.size()> numbers;
  std::string warning; // "" for none; several joined by "; "
};

/**
 * Demodulates one capture of complex samples at the channel filter's output.
 *
 * @param samples the sample before the capture's first one, then the capture's
 * @param rate their sample rate in Hz
 * @param spec the demodulation, not off, and its post-detection filters
 * @param bandwidth the channel filter's bandwidth in Hz, the rate without one
 * @param volts whether the samples are in V at 50 ohm, so the carrier power is in dBm
 *
 * @return the signal, its spectrum and its numbers
 */
[[nodiscard]] Demodulated demodulate(std::span<std::complex<float> const> samples, double rate, IqViewSpec const &spec, double bandwidth, bool volts);

} // namespace rfbench::measure

#endif
