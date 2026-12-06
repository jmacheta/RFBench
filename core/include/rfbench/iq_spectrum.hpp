#ifndef RFBENCH_IQ_SPECTRUM_HPP
#define RFBENCH_IQ_SPECTRUM_HPP

#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include "rfbench/driver.hpp"
#include "rfbench/instrument.hpp"

// The spectrum.v1 that the engine derives from iq.v1, a virtual spectrum analyzer: Hann-windowed FFTs whose length follows the RBW, levels
// in dBFS. The engine raises the sample rate when that fits a span beside DC in one segment; a wider span is swept in segments, one retune
// each, planned so that no frequency of it lies in a segment's DC exclusion, and every trace point gets the bins within it through the
// detector. A trace that starts after a pause on a running stream first drains the samples the stream already holds, so that its times are
// the times of its samples.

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

// spectrum.v1 over the iq.v1 of an instrument that has no spectrum of its own, with the tables of driver.hpp. It reads the samples and
// retunes in acquire, on the thread that calls it, and keeps the stream running between traces. It raises the sample rate when a new span
// fits beside DC at a higher rate the device offers, and a trace that starts after a pause on the running stream drains what the stream
// holds before reading.
class IqSpectrum {
public:
  /**
   * Wraps an IQ capability; the device is called only from the functions below.
   *
   * @param iq the capability
   */
  explicit IqSpectrum(Iq iq);

  IqSpectrum(IqSpectrum const &) = delete;
  IqSpectrum &operator=(IqSpectrum const &) = delete;
  IqSpectrum(IqSpectrum &&) = delete;
  IqSpectrum &operator=(IqSpectrum &&) = delete;

  /** Stops the stream. */
  ~IqSpectrum();

  /**
   * Fills the limits: the IQ capability's frequency range, the spans within it, the points, the RBWs of the window lengths at the
   * current sample rate and the detectors.
   *
   * @param limits the limits to fill
   *
   * @return nothing, or why the device failed
   */
  [[nodiscard]] driver::Result limits(RfbenchSpectrumLimits &limits) const;

  /**
   * Applies the frequency range, the points, the RBW and the detector.
   *
   * @param requested the settings, with the bits of the groups to change in fields
   * @param applied filled with the settings as they are now
   *
   * @return nothing, or why a setting was refused
   */
  [[nodiscard]] driver::Result configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied);

  /**
   * Reads samples, retuning segment by segment, until a trace is complete, and delivers it.
   *
   * @param timeout_ns how long to read; the next call continues an incomplete trace
   * @param trace filled with the trace
   * @param applied filled with the settings it was taken with
   *
   * @return nothing, or why there is no trace
   */
  [[nodiscard]] driver::Result acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied);

private:
  // What the settings and the device's sample rate make of a sweep.
  struct Plan {
    std::size_t window_length;
    std::size_t fft_size;
    std::size_t frames; // FFTs averaged per segment
    std::uint64_t settle_samples;
    double dc_hz;
    std::vector<Segment> segments;
  };

  // A trace whose levels did not fit the caller's buffer.
  struct Finished {
    std::vector<float> levels;
    std::vector<float> negative_levels;
    std::uint32_t flags;
    std::int64_t start_ns;
    std::int64_t end_ns;
  };

  /**
   * Reads the IQ settings back when they are not known yet, and starts with a span of the usable band around the IQ center.
   *
   * @return nothing, or why the device failed
   */
  [[nodiscard]] driver::Result know_settings();

  /**
   * Reads the IQ settings back, and starts a new generation when they changed since they were last read: a device setting may have
   * changed them.
   *
   * @return nothing, or why the device failed
   */
  [[nodiscard]] driver::Result refresh();

  /**
   * Plans a sweep at the current sample rate.
   *
   * @param center_hz the center
   * @param span_hz the span
   * @param points the points
   * @param rbw_hz the RBW, NaN for the automatic one
   *
   * @return the plan, or why the settings cannot be swept
   */
  [[nodiscard]] std::expected<Plan, driver::Failure> make_plan(double center_hz, double span_hz, std::uint32_t points, double rbw_hz) const;

  /**
   * Raises the IQ sample rate until the span fits beside DC in one segment, as far as the device's limits reach; a rate beyond them is
   * not set, and the segments keep DC out of the span.
   *
   * @param width_hz the span
   * @param point_count the points
   * @param rbw the RBW, NaN for the automatic one
   *
   * @return whether the rate changed, or why the device failed
   */
  [[nodiscard]] std::expected<bool, driver::Failure> fit_span(double width_hz, std::uint32_t point_count, double rbw);

  /**
   * Fills applied settings from the known settings.
   *
   * @param applied the settings to fill
   */
  void report(RfbenchSpectrumSettings &applied) const;

  /** Forgets the trace in progress. */
  void restart_trace();

  /**
   * Delivers a finished trace when it fits.
   *
   * @param finished the trace
   * @param trace the caller's trace
   * @param applied the caller's settings
   *
   * @return nothing, or RFBENCH_ERROR_BUFFER_TOO_SMALL
   */
  [[nodiscard]] driver::Result deliver(Finished const &finished, RfbenchTrace &trace, RfbenchSpectrumSettings &applied);

  Iq iq;
  std::optional<RfbenchIqSettings> iq_applied;
  double center_hz = 0.0;
  double span_hz = 0.0;
  std::uint32_t points = 1024;
  double rbw_hz = std::numeric_limits<double>::quiet_NaN(); // NaN while automatic
  RfbenchDetector detector = RFBENCH_DETECTOR_PEAK;
  Plan plan{};
  std::uint64_t generation = 1; // grows with every change of the IQ settings by others and of the spectrum settings
  bool streaming = false;
  std::chrono::steady_clock::time_point last_read;
  std::vector<std::complex<float>> buffer;
  std::size_t segment = 0;                                    // the segment being read
  double tuned_hz = std::numeric_limits<double>::quiet_NaN(); // the center last requested from the device, NaN when another may have changed it
  std::uint64_t settle_left = 0;
  std::vector<std::complex<float>> frames; // the samples of the segment in progress
  std::uint64_t samples_read = 0;          // for the segment in progress, also those it does not use
  std::uint32_t flags = 0;
  std::int64_t start_ns = 0;
  std::int64_t end_ns = 0;
  double full_scale = 1.0;
  std::optional<PointDetector> detected; // the trace in progress
  std::optional<Finished> ready;
  std::optional<std::int64_t> trace_after_ns; // a starting trace drops the full blocks taken before this time; empty when it reads live samples
};

} // namespace rfbench

#endif
