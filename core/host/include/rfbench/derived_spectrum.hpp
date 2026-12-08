#ifndef RFBENCH_DERIVED_SPECTRUM_HPP
#define RFBENCH_DERIVED_SPECTRUM_HPP

#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <vector>

#include "rfbench/driver.hpp"
#include "rfbench/instrument.hpp"
#include "rfbench/iq_spectrum.hpp"

namespace rfbench {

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

  /**
   * Stops the IQ stream an acquire started; stopping a stream that does not run does nothing. The engine calls it when a mode
   * switch leaves this spectrum unpolled, so an inactive class keeps no stream running.
   */
  void stop_spectrum();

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
    std::uint32_t start_source; // the time source of the block that gave the start
    std::uint32_t end_source;   // the time source of the block that gave the end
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
   * Rounds the read buffer up to a whole number of the device's read blocks, so the driver can fill it without a copy.
   *
   * @param grain the samples per channel of the device's block, 0 when any size is as good
   */
  void align_buffer(std::uint64_t grain);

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
  std::uint32_t start_source = RFBENCH_TIME_HOST; // the source the blocks of this trace reported
  std::uint32_t end_source = RFBENCH_TIME_HOST;
  double full_scale = 1.0;
  std::optional<PointDetector> detected; // the trace in progress
  std::optional<Finished> ready;
  std::optional<std::int64_t> trace_after_ns; // a starting trace drops the full blocks taken before this time; empty when it reads live samples
};

} // namespace rfbench

#endif
