#include "waveform.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

#include "fft.hpp"

namespace rfbench::plugins::soapy {

namespace {

constexpr unsigned table_bits = 14;
constexpr double phase_turn = 4294967296.0; // one turn of the 32-bit phase

std::complex<float> phasor(std::uint32_t phase) {
  static std::array<std::complex<float>, 1U << table_bits> const table = [] {
    std::array<std::complex<float>, 1U << table_bits> out{};
    for(std::size_t index = 0; index < out.size(); ++index) {
      double const angle = 2 * std::numbers::pi * static_cast<double>(index) / static_cast<double>(out.size());
      out[index] = {static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle))};
    }
    return out;
  }();
  return table[phase >> (32U - table_bits)];
}

std::uint32_t phase_step(double offset_hz, double sample_rate) {
  return static_cast<std::uint32_t>(static_cast<std::int64_t>(std::llround(offset_hz / sample_rate * phase_turn)));
}

} // namespace

double Modulation::reach_hz() const {
  double const offset = std::abs(offset_hz);
  switch(waveform) {
  case Waveform::cw:
    return offset;
  case Waveform::am:
    return offset + rate_hz;
  case Waveform::fm:
    return offset + deviation_hz + rate_hz; // Carson's rule
  case Waveform::two_tone:
    return offset + (spacing_hz / 2);
  }
  return offset;
}

void WaveformSource::set(Modulation const &wanted, double sample_rate) {
  modulation = wanted;
  carrier_step = phase_step(wanted.offset_hz, sample_rate);
  deviation_step = wanted.deviation_hz / sample_rate * phase_turn;
  modulator_step = phase_step(wanted.waveform == Waveform::two_tone ? wanted.spacing_hz / 2 : wanted.rate_hz, sample_rate);
}

void WaveformSource::repeat(std::vector<std::complex<float>> samples) {
  period = std::move(samples);
  position = 0;
}

std::vector<std::complex<float>> comb_samples(Comb const &comb, double amplitude) {
  std::vector<std::complex<float>> samples(comb.size);
  std::size_t const tones = comb.last - comb.first + 1;
  for(std::size_t tone = 0; tone < tones; ++tone) {
    double const phase = std::numbers::pi * static_cast<double>(tone) * static_cast<double>(tone) / static_cast<double>(tones);
    // The spectrum is conjugated, so the forward transform and a second conjugation make the inverse one.
    samples[(comb.size - comb.last + tone + (comb.size / 2)) % comb.size] = {static_cast<float>(std::cos(phase)),
                                                                             static_cast<float>(-std::sin(phase))};
  }
  radix2_fft(samples);
  float peak = 0;
  for(std::complex<float> const &sample : samples) {
    peak = std::max(peak, std::abs(sample));
  }
  RFBENCH_ASSERT(peak > 0);
  float const scale = static_cast<float>(amplitude) / peak;
  for(std::complex<float> &sample : samples) {
    sample = std::conj(sample) * scale;
  }
  return samples;
}

void WaveformSource::fill(std::span<std::complex<float>> block) {
  if(!period.empty()) {
    for(std::complex<float> &sample : block) {
      sample = period[position];
      position = (position + 1) % period.size();
    }
    return;
  }
  auto const amplitude = static_cast<float>(modulation.amplitude);
  auto const depth = static_cast<float>(modulation.depth);
  for(std::complex<float> &sample : block) {
    switch(modulation.waveform) {
    case Waveform::cw:
      sample = amplitude * phasor(carrier);
      break;
    case Waveform::am: // the amplitude is the envelope's peak
      sample = amplitude * (1 + (depth * phasor(modulator).real())) / (1 + depth) * phasor(carrier);
      break;
    case Waveform::fm: // the frequency swings, so that a high index makes no phase steps
      sample = amplitude * phasor(carrier);
      carrier += static_cast<std::uint32_t>(static_cast<std::int64_t>(deviation_step * static_cast<double>(phasor(modulator).real())));
      break;
    case Waveform::two_tone: // e(c+m) + e(c-m), the amplitude being the peak of the sum
      sample = amplitude * phasor(modulator).real() * phasor(carrier);
      break;
    }
    carrier += carrier_step;
    modulator += modulator_step;
  }
}

} // namespace rfbench::plugins::soapy
