#ifndef RFBENCH_IQ_SPECTRUM_HPP
#define RFBENCH_IQ_SPECTRUM_HPP

#include <complex>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "rfbench/plugin.h"

// The spectrum from IQ as pure functions: Hann-windowed FFTs whose length follows the RBW, the plan of the segments a wide span is swept
// in, and the detector that folds the bins of the segments into the points of a trace. Levels are in dBFS. The engine's spectrum.v1 that
// reads a device and uses these is `IqSpectrum` in derived_spectrum.hpp.

namespace rfbench {

/**
 * Computes the average power per bin of consecutive frames of IQ samples: each frame Hann-windowed and zero-padded to the FFT size, from
 * the lowest frequency up, with the center (DC) at index fft_size / 2. A complex tone of magnitude full_scale at a bin's frequency reads 1
 * there.
 *
 * @param samples whole frames of window_length samples each, at least one
 * @param window_length the samples per frame
 * @param fft_size the FFT size, at least window_length
 * @param full_scale the sample magnitude of 0 dBFS
 *
 * @return the powers, fft_size of them
 */
[[nodiscard]] std::vector<float> spectrum_power(std::span<std::complex<float> const> samples, std::size_t window_length, std::size_t fft_size,
                                                double full_scale);

// The part of a sweep taken at one center frequency: its bins from low_hz up to below high_hz go into the trace.
struct Segment {
  double center_hz;
  double low_hz;
  double high_hz;
};

/**
 * Splits a frequency range into segments so that no frequency of the range falls into the DC exclusion of the segment showing it. A range
 * that fits beside DC in one half of the usable band gets one segment tuned below it (or above it, near the lower end of the tuning
 * range). A wider one is tiled in pairs: the two segments of a pair cover the band around their shared edge for each other, and the pair
 * around the range's middle takes the band around that middle for itself.
 *
 * @param low_hz the lowest frequency
 * @param high_hz the highest frequency
 * @param usable_hz the flat bandwidth around a center
 * @param dc_hz the distance from a center within which bins are dropped
 * @param frequency_hz the tuning range
 *
 * @return the segments, at least one
 */
[[nodiscard]] std::vector<Segment> plan_segments(double low_hz, double high_hz, double usable_hz, double dc_hz, RfbenchRange frequency_hz);

// The points of a trace being built: equally spaced from start_hz to stop_hz, each collecting the bins within half a point of it.
class PointDetector {
public:
  /**
   * Starts a trace with no bins.
   *
   * @param start_hz the first point's frequency
   * @param stop_hz the last point's frequency
   * @param points the number of points, at least 2
   */
  PointDetector(double start_hz, double stop_hz, std::uint32_t points);

  /**
   * Adds the bins of a segment that lie within its range, except those closer than dc_hz to its center.
   *
   * @param powers the bin powers as spectrum_power computes them
   * @param rate_hz the sample rate
   * @param center_hz the center frequency the bins were taken at
   * @param segment the segment
   * @param dc_hz the distance from the center within which bins are dropped
   */
  void add(std::span<float const> powers, double rate_hz, double center_hz, Segment const &segment, double dc_hz);

  /**
   * Computes the levels in dB of the powers; a point without bins gets the level interpolated from its neighbors. QUASI_PEAK and
   * CISPR_AVERAGE are not computed.
   *
   * @param detector PEAK, NEGATIVE_PEAK, SAMPLE (the bin nearest the point), RMS and AVERAGE (both the mean power), NORMAL (the peak, or
   * where the bins rise and fall the peak at even points and the negative peak at odd ones), AUTO_PEAK (the peaks, and the negative peaks
   * into negative_levels)
   * @param levels filled with the levels, one per point
   * @param negative_levels with AUTO_PEAK and when not empty, filled with the negative peaks
   */
  void finish(RfbenchDetector detector, std::span<float> levels, std::span<float> negative_levels) const;

private:
  // The bins within one point, in ascending frequency.
  struct Point {
    float max;
    float min;
    float first;
    float last;
    float sample;
    double sample_distance_hz;
    double sum;
    std::uint32_t count;
  };

  double start_hz;
  double step_hz;
  std::vector<Point> points;
};

/**
 * Rounds a length up to the FFT size of it that the library computes fastest, at least length.
 *
 * @param length the FFT length wanted
 *
 * @return the size
 */
[[nodiscard]] std::size_t good_fft_size(std::size_t length);

} // namespace rfbench

#endif
