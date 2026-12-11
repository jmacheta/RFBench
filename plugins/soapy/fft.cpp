#include "fft.hpp"

#include <algorithm>
#include <cmath>

namespace rfbench::plugins::soapy {
namespace {

constexpr double two_pi = 6.283185307179586; // 2*pi; M_PI is not standard
constexpr double db_floor = -300.0;          // a zero or near-zero magnitude reads no lower than this

// One window coefficient at sample n of count (periodic, the form an FFT uses).
double window_at(Window window, std::size_t n, std::size_t count) {
  double const phase = two_pi * static_cast<double>(n) / static_cast<double>(count);
  switch (window) {
  case Window::rectangle:
    return 1.0;
  case Window::hann:
    return 0.5 * (1.0 - std::cos(phase));
  case Window::blackman_harris:
    return 0.35875 - 0.48829 * std::cos(phase) + 0.14128 * std::cos(2.0 * phase) - 0.01168 * std::cos(3.0 * phase);
  }
  return 1.0;
}

} // namespace

std::vector<float> window_table(Window window, std::size_t count) {
  std::vector<float> table(count);
  for (std::size_t n = 0; n < count; ++n) {
    table[n] = static_cast<float>(window_at(window, n, count));
  }
  return table;
}

void apply_window(std::span<std::complex<float>> samples, std::span<float const> table) {
  std::size_t const count = std::min(samples.size(), table.size());
  for (std::size_t n = 0; n < count; ++n) {
    samples[n] *= table[n];
  }
}

void radix2_fft(std::span<std::complex<float>> samples) {
  std::size_t const n = samples.size();
  if (n < 2 || (n & (n - 1)) != 0) {
    return; // not a power of two: nothing to do (the plugin only calls it with powers of two)
  }
  // Bit-reversal permutation.
  for (std::size_t i = 1, j = 0; i < n; ++i) {
    std::size_t bit = n >> 1;
    for (; (j & bit) != 0; bit >>= 1) {
      j ^= bit;
    }
    j ^= bit;
    if (i < j) {
      std::swap(samples[i], samples[j]);
    }
  }
  // The butterflies.
  for (std::size_t len = 2; len <= n; len <<= 1) {
    double const angle = -two_pi / static_cast<double>(len);
    std::complex<float> const wl(static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle)));
    for (std::size_t i = 0; i < n; i += len) {
      std::complex<float> w(1.0F, 0.0F);
      for (std::size_t k = 0; k < len / 2; ++k) {
        std::complex<float> const u = samples[i + k];
        std::complex<float> const v = samples[i + k + len / 2] * w;
        samples[i + k] = u + v;
        samples[i + k + len / 2] = u - v;
        w *= wl;
      }
    }
  }
}

void fft_shift(std::span<std::complex<float>> samples) {
  std::size_t const n = samples.size();
  if (n < 2 || (n & 1) != 0) {
    return;
  }
  // A left rotation by n/2 puts bin (i + n/2) mod n at index i, which is what the fft-shifted axis wants.
  std::rotate(samples.begin(), samples.begin() + static_cast<long>(n / 2), samples.end());
}

std::vector<float> magnitude_dbfs(std::span<std::complex<float> const> spectrum, double coherent_gain) {
  std::vector<float> out(spectrum.size());
  for (std::size_t i = 0; i < spectrum.size(); ++i) {
    double const magnitude = std::abs(spectrum[i]);
    double const db = std::max(db_floor, 20.0 * std::log10(std::max(magnitude, 1e-15) / coherent_gain));
    out[i] = static_cast<float>(db);
  }
  return out;
}

} // namespace rfbench::plugins::soapy