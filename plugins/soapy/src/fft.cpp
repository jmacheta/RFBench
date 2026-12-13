#include "fft.hpp"

#include <algorithm>
#include <cmath>

#include "soapy_internal.hpp" // the project's private header: the using-declarations of the views and fft.hpp itself

namespace rfbench::plugins::soapy {
namespace {

constexpr double two_pi = 6.283185307179586; // 2*pi; M_PI is not standard
constexpr double db_floor = -300.0;          // a zero or near-zero magnitude reads no lower than this

// The Blackman-Harris coefficients of the periodic four-term window.
constexpr double blackman_harris_a0 = 0.35875;
constexpr double blackman_harris_a1 = 0.48829;
constexpr double blackman_harris_a2 = 0.14128;
constexpr double blackman_harris_a3 = 0.01168;

// One window coefficient at sample `index` of `count` (periodic, the form an FFT uses).
double window_at(Window window, std::size_t index, std::size_t count) {
  double const phase = two_pi * static_cast<double>(index) / static_cast<double>(count);
  switch (window) {
  case Window::rectangle:
    return 1.0;
  case Window::hann:
    return 0.5 * (1.0 - std::cos(phase));
  case Window::blackman_harris:
    return blackman_harris_a0 - (blackman_harris_a1 * std::cos(phase)) + (blackman_harris_a2 * std::cos(2 * phase)) -
           (blackman_harris_a3 * std::cos(3 * phase));
  }
  return 1.0;
}

} // namespace

std::vector<float> window_table(Window window, std::size_t count) {
  std::vector<float> table(count);
  for (std::size_t const index : iota(std::size_t{0}, count)) {
    table[index] = static_cast<float>(window_at(window, index, count));
  }
  return table;
}

void apply_window(std::span<std::complex<float>> samples, std::span<float const> table) {
  std::size_t const count = std::min(samples.size(), table.size());
  for (std::size_t const index : iota(std::size_t{0}, count)) {
    samples[index] *= table[index];
  }
}

void radix2_fft(std::span<std::complex<float>> samples) {
  std::size_t const count = samples.size();
  if (count < 2 || (count & (count - 1)) != 0) {
    return; // not a power of two: nothing to do (the plugin only calls it with powers of two)
  }
  // Bit-reversal permutation.
  for (std::size_t index = 1, mirror = 0; index < count; ++index) {
    std::size_t bit = count >> 1U;
    for (; (mirror & bit) != 0; bit >>= 1U) {
      mirror ^= bit;
    }
    mirror ^= bit;
    if (index < mirror) {
      std::swap(samples[index], samples[mirror]);
    }
  }
  // The butterflies.
  for (std::size_t length = 2; length <= count; length <<= 1U) {
    double const angle = -two_pi / static_cast<double>(length);
    std::complex<float> const root(static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle)));
    for (std::size_t block = 0; block < count; block += length) { // a strided loop has no iota form
      std::complex<float> twiddle(1.0F, 0.0F);
      for (std::size_t const offset : iota(std::size_t{0}, length / 2)) {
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
  std::size_t const count = samples.size();
  if (count < 2 || (count & 1U) != 0) {
    return;
  }
  // A left rotation by count/2 puts bin (index + count/2) mod count at index, which is what the fft-shifted axis wants.
  std::ranges::rotate(samples.begin(), samples.begin() + static_cast<long>(count / 2), samples.end());
}

std::vector<float> magnitude_dbfs(std::span<std::complex<float> const> spectrum, double coherent_gain) {
  std::vector<float> out(spectrum.size());
  for (std::size_t const index : iota(std::size_t{0}, spectrum.size())) {
    double const magnitude = std::abs(spectrum[index]);
    double const level_db = std::max(db_floor, 20.0 * std::log10(std::max(magnitude, 1e-15) / coherent_gain));
    out[index] = static_cast<float>(level_db);
  }
  return out;
}

} // namespace rfbench::plugins::soapy