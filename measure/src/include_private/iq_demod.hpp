#ifndef RFBENCH_MEASURE_IQ_DEMOD_HPP
#define RFBENCH_MEASURE_IQ_DEMOD_HPP

#include <array>
#include <complex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "rfbench/measure/iq_view.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::measure {

struct Demodulated {
  std::vector<float> signal;   // AM in %, FM in Hz, PM in rad
  std::vector<float> spectrum; // peak amplitude of a sine in the signal's unit, in dB, bin n at n steps from 0 Hz
  double spectrum_step = 0;    // Hz
  // In the order of demod_result_ids; unset: the capture does not answer it.
  std::array<std::optional<double>, demod_result_ids.size()> numbers;
  std::string warning; // "" for none; several joined by "; "
};

/** `samples` starts with the one before the capture; `volts`: they are in V at 50 ohm, so the carrier power is in dBm. */
[[nodiscard]] Demodulated demodulate(std::span<std::complex<float> const> samples, double rate, IqViewSpec const &spec, double bandwidth, bool volts)
    RFBENCH_PRE(samples.size() >= 2 && rate > 0 && spec.demod != Demod::off);

} // namespace rfbench::measure

#endif
