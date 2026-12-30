#include "fft.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "soapy_internal.hpp"

namespace rfbench::plugins::soapy {
namespace {

constexpr double two_pi = 6.283185307179586; // 2*pi; M_PI is not standard

constexpr double blackman_harris_a0 = 0.35875;
constexpr double blackman_harris_a1 = 0.48829;
constexpr double blackman_harris_a2 = 0.14128;
constexpr double blackman_harris_a3 = 0.01168;

constexpr std::array flat_top{0.21557895, -0.41663158, 0.277263158, -0.083578947, 0.006947368};

// Periodic, not symmetric.
double window_at(Window window, std::size_t index, std::size_t count) {
  double const phase = two_pi * static_cast<double>(index) / static_cast<double>(count);
  switch(window) {
  case Window::rectangle:
    return 1.0;
  case Window::hann:
    return 0.5 * (1.0 - std::cos(phase));
  case Window::blackman_harris:
    return blackman_harris_a0 - (blackman_harris_a1 * std::cos(phase)) + (blackman_harris_a2 * std::cos(2 * phase)) -
           (blackman_harris_a3 * std::cos(3 * phase));
  case Window::flat_top: {
    double sum = 0;
    for(std::size_t const term : iota(std::size_t{0}, flat_top.size())) {
      sum += flat_top.at(term) * std::cos(static_cast<double>(term) * phase);
    }
    return sum;
  }
  }
  return 1.0;
}

} // namespace

std::vector<float> window_table(Window window, std::size_t count) {
  std::vector<float> table(count);
  for(std::size_t const index : iota(std::size_t{0}, count)) {
    table[index] = static_cast<float>(window_at(window, index, count));
  }
  return table;
}

void apply_window(std::span<std::complex<float>> samples, std::span<float const> table) {
  for(std::size_t const index : iota(std::size_t{0}, samples.size())) {
    samples[index] *= table[index];
  }
}

void radix2_fft(std::span<std::complex<float>> samples) {
  std::size_t const count = samples.size();
  for(std::size_t index = 1, mirror = 0; index < count; ++index) {
    std::size_t bit = count >> 1U;
    for(; (mirror & bit) != 0; bit >>= 1U) {
      mirror ^= bit;
    }
    mirror ^= bit;
    if(index < mirror) {
      std::swap(samples[index], samples[mirror]);
    }
  }
  for(std::size_t length = 2; length <= count; length <<= 1U) {
    double const angle = -two_pi / static_cast<double>(length);
    std::complex<float> const root(static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle)));
    for(std::size_t block = 0; block < count; block += length) { // a strided loop has no iota form
      std::complex<float> twiddle(1.0F, 0.0F);
      for(std::size_t const offset : iota(std::size_t{0}, length / 2)) {
        std::complex<float> const upper = samples[block + offset];
        std::complex<float> const lower = samples[block + offset + (length / 2)] * twiddle;
        samples[block + offset] = upper + lower;
        samples[block + offset + (length / 2)] = upper - lower;
        twiddle *= root;
      }
    }
  }
}

void fft_shift(std::span<std::complex<float>> samples) {
  std::ranges::rotate(samples.begin(), samples.begin() + static_cast<std::ptrdiff_t>(samples.size() / 2), samples.end());
}

std::vector<float> power_spectrum(std::span<std::complex<float> const> spectrum, double coherent_gain) {
  auto const scale = static_cast<float>(1 / coherent_gain);
  std::vector<float> out(spectrum.size());
  std::ranges::transform(spectrum, out.begin(), [scale](std::complex<float> const &bin) { return std::norm(bin * scale); });
  return out;
}

float tone_power(std::span<std::complex<float> const> samples, std::span<float const> window, double cycles_per_sample) {
  constexpr std::size_t renewed_every = 256; // the rounding of the products stays small
  std::complex<double> const turn = std::polar(1.0, -2 * std::numbers::pi * cycles_per_sample);
  std::complex<double> phasor{1, 0};
  std::complex<double> sum{0, 0};
  double gain = 0;
  for(std::size_t const index : iota(std::size_t{0}, samples.size())) {
    if(index % renewed_every == 0) {
      phasor = std::polar(1.0, -2 * std::numbers::pi * std::fmod(cycles_per_sample * static_cast<double>(index), 1.0));
    }
    auto const weight = static_cast<double>(window[index]);
    sum += std::complex<double>{samples[index]} * weight * phasor;
    gain += weight;
    phasor *= turn;
  }
  return static_cast<float>(std::norm(sum) / (gain * gain));
}

} // namespace rfbench::plugins::soapy
