#ifndef RFBENCH_PLUGIN_SOAPY_WAVEFORM_HPP
#define RFBENCH_PLUGIN_SOAPY_WAVEFORM_HPP

#include <complex>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "rfbench/transport/contract.hpp"

// The samples the generator transmits: no device here.

namespace rfbench::plugins::soapy {

enum class Waveform { cw, am, fm, two_tone };

// The offset is from the TX LO, the depth 0..1, the amplitude a peak with full scale 1.0.
struct Modulation {
  Waveform waveform = Waveform::cw;
  double offset_hz = 100e3;
  double rate_hz = 1e3;
  double depth = 0.5;
  double deviation_hz = 5e3;
  double spacing_hz = 10e3;
  double amplitude = 0.5;

  // From the TX LO.
  [[nodiscard]] double reach_hz() const;
};

// 32-bit phase accumulators over one sine table: the phase never drifts and a new block continues the last.
class WaveformSource {
public:
  // The phases stay, so a change does not jump.
  void set(Modulation const &wanted, double sample_rate) RFBENCH_PRE(sample_rate > 0);
  // An empty one returns to the modulation.
  void repeat(std::vector<std::complex<float>> samples);
  void fill(std::span<std::complex<float>> block) RFBENCH_PRE(period.empty() || position < period.size());

private:
  Modulation modulation;
  std::uint32_t carrier = 0;
  std::uint32_t modulator = 0;
  std::uint32_t carrier_step = 0;
  std::uint32_t modulator_step = 0;
  double deviation_step = 0;
  std::vector<std::complex<float>> period; // empty: the modulation
  std::size_t position = 0;
};

// One tone for every bin first…last of the receiver's `size`-point FFT, counted like the shifted spectrum (size / 2 is its LO).
// The TX LO stands first + last - size bins above the receiver's, so the tones are mirrored around it: what leaks from the
// transmitter's baseband lands outside the bins read.
struct Comb {
  std::size_t first = 0;
  std::size_t last = 0;
  std::size_t size = 0;

  bool operator==(Comb const &) const = default;

  [[nodiscard]] double lo_offset_hz(double sample_rate) const {
    return size == 0 ? 0 : (static_cast<double>(first + last) - static_cast<double>(size)) * sample_rate / static_cast<double>(size);
  }
};

// Equal levels and quadratic (Newman) phases: a chirp whose crest factor stays low.
[[nodiscard]] std::vector<std::complex<float>> comb_samples(Comb const &comb, double amplitude)
    RFBENCH_PRE(amplitude >= 0 && amplitude <= 1 && comb.first <= comb.last && comb.last < comb.size);

} // namespace rfbench::plugins::soapy

#endif
