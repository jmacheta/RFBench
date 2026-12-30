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

/** |X / coherent_gain|^2; coherent_gain is the sum of the window's coefficients. */
[[nodiscard]] std::vector<float> power_spectrum(std::span<std::complex<float> const> spectrum, double coherent_gain) RFBENCH_PRE(coherent_gain > 0);

/** The power at one frequency, in cycles per sample, which need not be that of a bin. The window's sum is not 0. */
[[nodiscard]] float tone_power(std::span<std::complex<float> const> samples, std::span<float const> window, double cycles_per_sample)
    RFBENCH_PRE(!samples.empty() && samples.size() == window.size());

} // namespace rfbench::plugins::soapy

#endif
