#ifndef RFBENCH_PLUGIN_SOAPY_FFT_HPP
#define RFBENCH_PLUGIN_SOAPY_FFT_HPP

#include <bit>
#include <complex>
#include <cstddef>
#include <span>
#include <vector>

#include "rfbench/transport/contract.hpp"

namespace rfbench::plugins::soapy {

enum class Window { rectangle, hann, blackman_harris, flat_top };

[[nodiscard]] std::vector<float> window_table(Window window, std::size_t count) RFBENCH_PRE(count > 0);

void apply_window(std::span<std::complex<float>> samples, std::span<float const> table) RFBENCH_PRE(samples.size() == table.size());

/** In place; the output is in natural order. */
void radix2_fft(std::span<std::complex<float>> samples) RFBENCH_PRE(samples.size() >= 2 && std::has_single_bit(samples.size()));

/** In place: DC moves to count/2. */
void fft_shift(std::span<std::complex<float>> samples) RFBENCH_PRE(samples.size() % 2 == 0);

/** 20*log10(|X| / coherent_gain), floored at -300 dB; coherent_gain is the sum of the window's coefficients. */
[[nodiscard]] std::vector<float> magnitude_dbfs(std::span<std::complex<float> const> spectrum, double coherent_gain) RFBENCH_PRE(coherent_gain > 0);

} // namespace rfbench::plugins::soapy

#endif
