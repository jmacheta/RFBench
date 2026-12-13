#ifndef RFBENCH_PLUGIN_SOAPY_FFT_HPP
#define RFBENCH_PLUGIN_SOAPY_FFT_HPP

#include <complex>
#include <cstddef>
#include <span>
#include <vector>

// The trace stream's FFT (doc/plugins/soapy.md §3): a small radix-2 FFT for power-of-two sizes, the window and the dBFS
// conversion. No library dependency (the sizes are powers of two, so radix-2 is enough).

namespace rfbench::plugins::soapy {

enum class Window { rectangle, hann, blackman_harris };

/**
 * The window's coefficients for one FFT size, the table a stream applies to every block (doc/plugins/soapy.md §3).
 *
 * @param window the window
 * @param count the number of samples (the FFT size)
 *
 * @return count coefficients
 */
[[nodiscard]] std::vector<float> window_table(Window window, std::size_t count);

/**
 * Multiplies every sample by its window coefficient, in place.
 *
 * @param samples the block, one sample per coefficient
 * @param table the window's coefficients of window_table
 */
void apply_window(std::span<std::complex<float>> samples, std::span<float const> table);

/**
 * An in-place radix-2 Cooley-Tukey FFT; the output is in natural (unshifted) order, X[k] at index k.
 *
 * @param samples the block; its size must be a power of two and at least 2
 */
void radix2_fft(std::span<std::complex<float>> samples);

/**
 * Rearranges a natural-order FFT output in place so index i is the frequency -count/2 .. +count/2-1 bins (DC at count/2).
 *
 * @param samples the FFT output; its size must be even
 */
void fft_shift(std::span<std::complex<float>> samples);

/**
 * The magnitude of one FFT output in dBFS: 20*log10(|X| / coherent_gain), floored at -300 dB.
 *
 * @param spectrum the fft-shifted complex FFT output
 * @param coherent_gain the window's coherent gain, the sum of its coefficients
 *
 * @return spectrum.size() dBFS values
 */
[[nodiscard]] std::vector<float> magnitude_dbfs(std::span<std::complex<float> const> spectrum, double coherent_gain);

} // namespace rfbench::plugins::soapy

#endif