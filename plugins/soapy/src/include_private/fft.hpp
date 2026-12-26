#ifndef RFBENCH_PLUGIN_SOAPY_FFT_HPP
#define RFBENCH_PLUGIN_SOAPY_FFT_HPP

#include <complex>
#include <cstddef>
#include <span>
#include <vector>

namespace rfbench::plugins::soapy {

enum class Window { rectangle, hann, blackman_harris };

[[nodiscard]] std::vector<float> window_table(Window window, std::size_t count);

void apply_window(std::span<std::complex<float>> samples, std::span<float const> table);

/** In place; the size must be a power of two, at least 2. The output is in natural order. */
void radix2_fft(std::span<std::complex<float>> samples);

/** In place: DC moves to count/2. The size must be even. */
void fft_shift(std::span<std::complex<float>> samples);

/** 20*log10(|X| / coherent_gain), floored at -300 dB; coherent_gain is the sum of the window's coefficients. */
[[nodiscard]] std::vector<float> magnitude_dbfs(std::span<std::complex<float> const> spectrum, double coherent_gain);

} // namespace rfbench::plugins::soapy

#endif
