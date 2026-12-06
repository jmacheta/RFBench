#include "rfbench/iq_spectrum.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <string>
#include <utility>

#include <pocketfft_hdronly.h>

namespace rfbench {

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using driver::fail;
using driver::Result;

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr std::uint32_t min_points = 64;
constexpr std::uint32_t max_points = 65536;
constexpr double hann_rbw_bins = 1.44;          // the Hann window's width at -3 dB, in bins of its length
constexpr double hann_enbw_bins = 1.5;          // its equivalent noise bandwidth
constexpr double hann_main_lobe_bins = 2.0;     // a spur leaks into the bins up to this far from it
constexpr std::size_t min_window = 16;          // the window lengths, which set the RBWs
constexpr std::size_t max_window = 1U << 20U;   // 0.1 s at 10 MS/s
constexpr std::size_t max_padded = 1U << 18U;   // the FFT size up to which a window is zero-padded to one bin per point
constexpr double default_usable_fraction = 0.8; // of the sample rate, when the device does not tell
constexpr double default_settle_time_s = 1e-3;  // dropped after a retune or a start, when the device does not tell
constexpr double trace_rate_hz = 30.0;          // a single-segment trace covers 1/30 s of samples at least
constexpr std::size_t max_frames = 256;         // FFTs averaged per segment
constexpr std::size_t max_batch = 1U << 22U;    // FFT bins of a segment's frames together, 32 MB
constexpr Clock::duration idle_restart = 200ms; // a stream nobody read for longer holds old samples: the next trace restarts it
constexpr Clock::duration drain_after = 50ms;   // a stream paused longer than this, but still running, holds unread samples: they are drained
constexpr std::size_t read_size = 1U << 16U;
constexpr double min_power = 1e-30; // -300 dBFS, so that a level is always finite
constexpr std::uint32_t detectors = (1U << RFBENCH_DETECTOR_PEAK) | (1U << RFBENCH_DETECTOR_NEGATIVE_PEAK) | (1U << RFBENCH_DETECTOR_SAMPLE) |
                                    (1U << RFBENCH_DETECTOR_RMS) | (1U << RFBENCH_DETECTOR_AVERAGE) | (1U << RFBENCH_DETECTOR_NORMAL) |
                                    (1U << RFBENCH_DETECTOR_AUTO_PEAK);
constexpr std::uint64_t settable = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_DETECTOR;

/**
 * Turns an error of the IQ capability into a failure of a spectrum call.
 *
 * @param error the error
 * @param field the spectrum field it concerns, 0 when none
 *
 * @return the failure
 */
[[nodiscard]] std::unexpected<driver::Failure> fail_with(Error const &error, std::uint64_t field = 0) {
  return fail(error.status, error.message, error.field != 0 ? field : 0);
}

/**
 * Converts a power to dB.
 *
 * @param power the linear power
 *
 * @return the level, at least -300 dB
 */
[[nodiscard]] float to_db(double power) { return static_cast<float>(10.0 * std::log10(std::max(power, min_power))); }

/**
 * Tells the current time as UTC nanoseconds, comparable with a block's.
 *
 * @return nanoseconds since the Unix epoch
 */
[[nodiscard]] std::int64_t now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

/**
 * Fills the points that have no level (NaN) by linear interpolation between their neighbors, or with the nearest level at the ends.
 *
 * @param levels the levels; all become -300 dB when none is known
 */
void interpolate(std::span<float> levels) {
  std::size_t previous = levels.size(); // the last point with a level, none yet
  for(std::size_t index = 0; index <= levels.size(); ++index) {
    if(index < levels.size() && std::isnan(levels[index])) {
      continue;
    }
    std::size_t const first = previous == levels.size() ? 0 : previous + 1;
    for(std::size_t gap = first; gap < index; ++gap) {
      float const before = previous == levels.size() ? (index < levels.size() ? levels[index] : to_db(0.0)) : levels[previous];
      float const after = index < levels.size() ? levels[index] : before;
      float const fraction = previous == levels.size() ? 0.0F : static_cast<float>(gap - previous) / static_cast<float>(index - previous);
      levels[gap] = before + (fraction * (after - before));
    }
    previous = index;
  }
}

} // namespace

std::vector<float> spectrum_power(std::span<std::complex<float> const> samples, std::size_t window_length, std::size_t fft_size, double full_scale) {
  std::size_t const count = samples.size() / window_length;
  std::vector<float> window(window_length);
  for(std::size_t index = 0; index < window_length; ++index) {
    window[index] =
        static_cast<float>(0.5 - (0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(index) / static_cast<double>(window_length))));
  }
  std::vector<std::complex<float>> spectra(count * fft_size);
  for(std::size_t frame = 0; frame < count; ++frame) {
    for(std::size_t index = 0; index < window_length; ++index) {
      spectra[(frame * fft_size) + index] = samples[(frame * window_length) + index] * window[index];
    }
  }
  constexpr auto element = static_cast<std::ptrdiff_t>(sizeof(std::complex<float>));
  pocketfft::stride_t const stride{static_cast<std::ptrdiff_t>(fft_size) * element, element};
  pocketfft::c2c<float>({count, fft_size}, stride, stride, {1}, pocketfft::FORWARD, spectra.data(), spectra.data(), 1.0F);
  // the window's sum is window_length / 2: a tone at a bin then has the power of full scale squared
  double const scale = 1.0 / (static_cast<double>(count) * std::pow(full_scale * static_cast<double>(window_length) / 2.0, 2.0));
  std::vector<float> powers(fft_size);
  for(std::size_t bin = 0; bin < fft_size; ++bin) {
    double power = 0.0;
    for(std::size_t frame = 0; frame < count; ++frame) {
      power += std::norm(std::complex<double>{spectra[(frame * fft_size) + bin]});
    }
    powers[(bin + (fft_size / 2)) % fft_size] = static_cast<float>(power * scale);
  }
  return powers;
}

std::vector<Segment> plan_segments(double low_hz, double high_hz, double usable_hz, double dc_hz, RfbenchRange frequency_hz) {
  double const width_hz = high_hz - low_hz;
  if(width_hz <= (usable_hz / 2) - dc_hz) {
    // the range lies beside DC, which stays outside it
    double const center_hz = low_hz - dc_hz >= frequency_hz.min || std::isnan(frequency_hz.min) ? low_hz - dc_hz : high_hz + dc_hz;
    return {{.center_hz = center_hz, .low_hz = low_hz, .high_hz = high_hz}};
  }
  // a segment covers at most one side of DC, so its exclusion falls on the edge of the tile above, where the next pair covers it
  auto const count = std::max<std::size_t>(1U, static_cast<std::size_t>(std::ceil(width_hz / ((usable_hz / 2) + dc_hz))));
  double const tile_hz = width_hz / static_cast<double>(count);
  std::vector<Segment> segments;
  for(std::size_t index = 0; index < count; index += 2) {
    double const first_hz = low_hz + (static_cast<double>(index) * tile_hz);
    bool const last = index + 1 == count;
    double const middle_hz = last ? (first_hz + high_hz) / 2 : first_hz + tile_hz;
    segments.push_back({.center_hz = middle_hz - dc_hz, .low_hz = first_hz, .high_hz = middle_hz + (2 * dc_hz)});
    segments.push_back({.center_hz = middle_hz + dc_hz, .low_hz = middle_hz - (2 * dc_hz), .high_hz = last ? high_hz : first_hz + (2 * tile_hz)});
  }
  return segments;
}

PointDetector::PointDetector(double start_hz, double stop_hz, std::uint32_t points)
    : start_hz{start_hz}, step_hz{(stop_hz - start_hz) / (points - 1)}, points(points, Point{}) {}

void PointDetector::add(std::span<float const> powers, double rate_hz, double center_hz, Segment const &segment, double dc_hz) {
  double const bin_hz = rate_hz / static_cast<double>(powers.size());
  double const first_hz = center_hz - (bin_hz * static_cast<double>(powers.size() / 2));
  for(std::size_t bin = 0; bin < powers.size(); ++bin) {
    double const frequency_hz = first_hz + (bin_hz * static_cast<double>(bin));
    if(frequency_hz < segment.low_hz || frequency_hz >= segment.high_hz || std::abs(frequency_hz - center_hz) < dc_hz) {
      continue;
    }
    double const index = std::round((frequency_hz - start_hz) / step_hz);
    if(index < 0 || index >= static_cast<double>(points.size())) {
      continue;
    }
    Point &point = points[static_cast<std::size_t>(index)];
    float const power = powers[bin];
    double const distance_hz = std::abs(frequency_hz - (start_hz + (index * step_hz)));
    if(point.count == 0) {
      point = {.max = power, .min = power, .first = power, .last = power, .sample = power, .sample_distance_hz = distance_hz, .sum = 0.0, .count = 0};
    }
    point.max = std::max(point.max, power);
    point.min = std::min(point.min, power);
    point.last = power;
    if(distance_hz < point.sample_distance_hz) {
      point.sample = power;
      point.sample_distance_hz = distance_hz;
    }
    point.sum += power;
    ++point.count;
  }
}

void PointDetector::finish(RfbenchDetector detector, std::span<float> levels, std::span<float> negative_levels) const {
  bool const negative = detector == RFBENCH_DETECTOR_AUTO_PEAK && !negative_levels.empty();
  for(std::size_t index = 0; index < points.size(); ++index) {
    Point const &point = points[index];
    if(point.count == 0) {
      levels[index] = static_cast<float>(nan);
      if(negative) {
        negative_levels[index] = static_cast<float>(nan);
      }
      continue;
    }
    double power = point.max;
    switch(detector) {
    case RFBENCH_DETECTOR_NEGATIVE_PEAK:
      power = point.min;
      break;
    case RFBENCH_DETECTOR_SAMPLE:
      power = point.sample;
      break;
    case RFBENCH_DETECTOR_RMS:
    case RFBENCH_DETECTOR_AVERAGE:
      power = point.sum / point.count;
      break;
    case RFBENCH_DETECTOR_NORMAL:
      // noise rises and falls within a point
      power = point.max > point.first && point.max > point.last && index % 2 == 1 ? point.min : point.max;
      break;
    default:
      break;
    }
    levels[index] = to_db(power);
    if(negative) {
      negative_levels[index] = to_db(point.min);
    }
  }
  interpolate(levels);
  if(negative) {
    interpolate(negative_levels);
  }
}

IqSpectrum::IqSpectrum(Iq iq) : iq{iq}, buffer(read_size) {}

IqSpectrum::~IqSpectrum() {
  if(streaming) {
    iq.stop();
  }
}

Result IqSpectrum::know_settings() {
  if(iq_applied.has_value()) {
    return {};
  }
  auto const read = iq.settings();
  if(!read.has_value()) {
    return fail_with(read.error());
  }
  bool const first = plan.window_length == 0;
  iq_applied = *read;
  if(first) {
    auto const device = iq.limits();
    if(!device.has_value()) {
      iq_applied.reset();
      return fail_with(device.error());
    }
    double const fraction = std::isnan(device->usable_bandwidth_fraction) ? default_usable_fraction : device->usable_bandwidth_fraction;
    center_hz = read->center_hz;
    span_hz = fraction * read->sample_rate_hz;
    if(auto const fitted = fit_span(span_hz, points, rbw_hz); !fitted.has_value()) {
      iq_applied.reset();
      return std::unexpected{fitted.error()};
    }
  }
  auto planned = make_plan(center_hz, span_hz, points, rbw_hz);
  if(!planned.has_value()) {
    iq_applied.reset();
    return std::unexpected{planned.error()};
  }
  plan = *std::move(planned);
  return {};
}

std::expected<bool, driver::Failure> IqSpectrum::fit_span(double width_hz, std::uint32_t point_count, double rbw) {
  auto const device = iq.limits();
  if(!device.has_value()) {
    return fail_with(device.error());
  }
  if((device->fields & RFBENCH_IQ_SAMPLE_RATE) == 0 || !(iq_applied->sample_rate_hz > 0.0)) {
    return false; // the sample rate stays as the device has it
  }
  double const fraction = std::isnan(device->usable_bandwidth_fraction) ? default_usable_fraction : device->usable_bandwidth_fraction;
  auto const dc_hz = [&](double rate_hz) {
    double const step_hz = width_hz / static_cast<double>(point_count - 1);
    auto const length = static_cast<std::size_t>(
        std::clamp(std::round(hann_rbw_bins * rate_hz / (std::isnan(rbw) ? step_hz : rbw)), double{min_window}, double{max_window}));
    return (hann_main_lobe_bins * rate_hz / static_cast<double>(length)) + (std::isnan(device->dc_exclusion_hz) ? 0.0 : device->dc_exclusion_hz);
  };
  bool raised = false;
  // the least rate whose half usable band holds the span beside DC; a second round covers a device that applied a lower rate
  for(int round = 0; round < 2 && width_hz > ((fraction * iq_applied->sample_rate_hz) / 2) - dc_hz(iq_applied->sample_rate_hz); ++round) {
    double const wanted_hz = std::ceil(2.0 * (width_hz + dc_hz(iq_applied->sample_rate_hz)) / fraction);
    if(!(wanted_hz <= device->sample_rate_hz.max)) {
      break; // no rate puts DC outside the span; the segments will
    }
    RfbenchIqSettings request = make_iq_settings();
    request.fields = RFBENCH_IQ_SAMPLE_RATE;
    request.sample_rate_hz = wanted_hz;
    auto const configured = iq.configure(request);
    if(!configured.has_value()) {
      iq_applied.reset(); // a failed configure may have changed settings
      tuned_hz = nan;
      return fail_with(configured.error());
    }
    iq_applied = *configured;
    raised = true;
  }
  if(raised) {
    ++generation; // a change of the rate changes the stream
    tuned_hz = nan;
    last_read = Clock::now();
  }
  return raised;
}

Result IqSpectrum::refresh() {
  if(!iq_applied.has_value()) {
    return know_settings();
  }
  auto const read = iq.settings();
  if(!read.has_value()) {
    return fail_with(read.error());
  }
  bool const changed = read->settings_generation != iq_applied->settings_generation;
  iq_applied = *read;
  if(changed) {
    ++generation; // a device setting changed the stream
    tuned_hz = nan;
    if(auto planned = make_plan(center_hz, span_hz, points, rbw_hz); planned.has_value()) {
      plan = *std::move(planned); // the sample rate may have changed
    }
    restart_trace();
    last_read = Clock::now();
  }
  return {};
}

std::expected<IqSpectrum::Plan, driver::Failure> IqSpectrum::make_plan(double center, double span, std::uint32_t count, double rbw) const {
  auto const device = iq.limits();
  if(!device.has_value()) {
    return fail_with(device.error());
  }
  double const rate_hz = iq_applied->sample_rate_hz;
  double const step_hz = span / (count - 1);
  double const window = hann_rbw_bins * rate_hz / (std::isnan(rbw) ? step_hz : rbw);
  if(!std::isnan(rbw) && !(min_window <= window && window <= max_window)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the RBW lies outside the limits", RFBENCH_SPECTRUM_RBW);
  }
  auto const length = static_cast<std::size_t>(std::clamp(std::round(window), double{min_window}, double{max_window}));
  double const padded = std::min(std::ceil(rate_hz / step_hz), double{max_padded});
  auto const fraction = std::isnan(device->usable_bandwidth_fraction) ? default_usable_fraction : device->usable_bandwidth_fraction;
  double const settle_s = std::isnan(device->settle_time_s) ? default_settle_time_s : device->settle_time_s;
  double const dc_hz =
      (hann_main_lobe_bins * rate_hz / static_cast<double>(length)) + (std::isnan(device->dc_exclusion_hz) ? 0.0 : device->dc_exclusion_hz);
  double const usable_hz = fraction * rate_hz;
  RfbenchRange const tunable{.min = device->frequency_hz.min - (usable_hz / 2), .max = device->frequency_hz.max + (usable_hz / 2)};
  if(center - (span / 2) < tunable.min || center + (span / 2) > tunable.max) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the frequency range lies outside the device's tuning range", RFBENCH_SPECTRUM_FREQUENCY);
  }
  std::size_t const fft_size = pocketfft::detail::util::good_size_cmplx(std::max(length, static_cast<std::size_t>(padded)));
  std::size_t const frames = static_cast<std::size_t>(rate_hz / trace_rate_hz / static_cast<double>(length));
  Plan next{.window_length = length,
            .fft_size = fft_size,
            .frames = std::clamp<std::size_t>(frames, 1, std::min(max_frames, std::max<std::size_t>(1, max_batch / fft_size))),
            .settle_samples = static_cast<std::uint64_t>(std::ceil(settle_s * rate_hz)),
            .dc_hz = dc_hz,
            .segments = plan_segments(center - (span / 2), center + (span / 2), usable_hz, dc_hz, device->frequency_hz)};
  // the first and the last point also take the bins up to half a point beyond the span
  next.segments.front().low_hz -= step_hz / 2;
  next.segments.back().high_hz += step_hz / 2;
  for(Segment &segment : next.segments) {
    segment.center_hz = std::clamp(segment.center_hz, device->frequency_hz.min, device->frequency_hz.max); // a segment at an end of the range
  }
  return next;
}

void IqSpectrum::report(RfbenchSpectrumSettings &applied) const {
  applied.fields = settable;
  applied.center_hz = center_hz;
  applied.span_hz = span_hz;
  applied.points = points;
  applied.rbw_hz = hann_rbw_bins * iq_applied->sample_rate_hz / static_cast<double>(plan.window_length);
  applied.rbw_auto = std::isnan(rbw_hz);
  applied.detector = detector;
  applied.settings_generation = generation;
}

void IqSpectrum::restart_trace() {
  frames.clear();
  samples_read = 0;
  flags = 0;
  segment = 0;
  settle_left = plan.settle_samples;
  detected.reset();
  ready.reset();
  trace_after_ns.reset();
}

Result IqSpectrum::limits(RfbenchSpectrumLimits &limits) const {
  auto const device = iq.limits();
  if(!device.has_value()) {
    return fail_with(device.error());
  }
  auto const read = iq.settings();
  if(!read.has_value()) {
    return fail_with(read.error());
  }
  limits.fields = settable;
  limits.frequency_hz = device->frequency_hz;
  limits.span_hz = {.min = 1.0, .max = device->frequency_hz.max - device->frequency_hz.min};
  limits.points = {.min = min_points, .max = max_points};
  limits.rbw_hz = {.min = hann_rbw_bins * read->sample_rate_hz / max_window, .max = hann_rbw_bins * read->sample_rate_hz / min_window};
  limits.detectors = detectors;
  limits.unit = RFBENCH_UNIT_DBFS;
  limits.rbw_enbw_ratio = hann_enbw_bins / hann_rbw_bins;
  return {};
}

Result IqSpectrum::configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied) {
  if(Result known = refresh(); !known.has_value()) {
    return known;
  }
  report(applied);
  if(std::uint64_t const unknown = requested.fields & ~settable; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the spectrum from IQ sets the frequency range, the points, the RBW and the detector only",
                unknown & -unknown);
  }
  auto has = [&](RfbenchSpectrumField field) { return (requested.fields & field) != 0; };
  std::uint32_t next_points = points;
  if(has(RFBENCH_SPECTRUM_POINTS)) {
    if(requested.points < min_points || requested.points > max_points) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the points must be 64 to 65536", RFBENCH_SPECTRUM_POINTS);
    }
    next_points = requested.points;
  }
  double next_center_hz = center_hz;
  double next_span_hz = span_hz;
  if(has(RFBENCH_SPECTRUM_FREQUENCY)) {
    if(!std::isnan(requested.span_hz) && !(requested.span_hz > 0)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the spectrum from IQ needs a span above 0", RFBENCH_SPECTRUM_FREQUENCY);
    }
    next_center_hz = std::isnan(requested.center_hz) ? center_hz : requested.center_hz;
    next_span_hz = std::isnan(requested.span_hz) ? span_hz : requested.span_hz;
  }
  double next_rbw_hz = rbw_hz;
  if(has(RFBENCH_SPECTRUM_RBW)) {
    if(!requested.rbw_auto && !(requested.rbw_hz > 0)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the RBW must be above 0", RFBENCH_SPECTRUM_RBW);
    }
    next_rbw_hz = requested.rbw_auto ? nan : requested.rbw_hz;
  }
  RfbenchDetector next_detector = detector;
  if(has(RFBENCH_SPECTRUM_DETECTOR)) {
    if(requested.detector >= 32 || (detectors & (1U << requested.detector)) == 0) {
      return fail(RFBENCH_ERROR_UNSUPPORTED, "the spectrum from IQ has no such detector", RFBENCH_SPECTRUM_DETECTOR);
    }
    next_detector = requested.detector;
  }
  auto planned = make_plan(next_center_hz, next_span_hz, next_points, next_rbw_hz);
  if(!planned.has_value()) {
    return std::unexpected{planned.error()};
  }
  // NaN equals NaN here, as the automatic RBW stays automatic
  bool const same_rbw = std::isnan(next_rbw_hz) ? std::isnan(rbw_hz) : next_rbw_hz == rbw_hz;
  bool const changed = next_center_hz != center_hz || next_span_hz != span_hz || next_points != points || !same_rbw;
  bool raised = false;
  if(changed) {
    // a rate that holds the span beside DC in one segment beats segments that leave a band to their own DC exclusion
    auto const fitted = fit_span(next_span_hz, next_points, next_rbw_hz);
    if(!fitted.has_value()) {
      return std::unexpected{fitted.error()};
    }
    raised = *fitted;
    if(raised) {
      planned = make_plan(next_center_hz, next_span_hz, next_points, next_rbw_hz);
      if(!planned.has_value()) {
        return std::unexpected{planned.error()};
      }
    }
  }
  if(changed || raised || next_detector != detector) {
    center_hz = next_center_hz;
    span_hz = next_span_hz;
    points = next_points;
    rbw_hz = next_rbw_hz;
    detector = next_detector;
    plan = *std::move(planned);
    ++generation;
    restart_trace();
  }
  report(applied);
  return {};
}

Result IqSpectrum::deliver(Finished const &finished, RfbenchTrace &trace, RfbenchSpectrumSettings &applied) {
  trace.points = points;
  if(trace.capacity < points) {
    return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, "the trace has " + std::to_string(points) + " points");
  }
  std::ranges::copy(finished.levels, trace.levels);
  if(trace.negative_levels != nullptr && !finished.negative_levels.empty()) {
    std::ranges::copy(finished.negative_levels, trace.negative_levels);
  }
  trace.flags = finished.flags;
  trace.start_hz = center_hz - (span_hz / 2);
  trace.stop_hz = center_hz + (span_hz / 2);
  trace.start_ns = finished.start_ns; // the times of the samples; drivers that cannot tell give the host time of the read
  trace.end_ns = finished.end_ns;
  trace.unit = RFBENCH_UNIT_DBFS;
  trace.calibration = RFBENCH_CALIBRATION_RELATIVE;
  trace.time_source = RFBENCH_TIME_HOST;
  trace.settings_generation = generation;
  report(applied);
  ready.reset();
  trace_after_ns.reset(); // the delivered trace decides its own freshness; the next one drains again after a pause
  return {};
}

Result IqSpectrum::acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied) {
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  if(Result known = know_settings(); !known.has_value()) {
    return known;
  }
  report(applied);
  if(ready.has_value()) {
    return deliver(*ready, trace, applied);
  }
  auto const deadline = Clock::now() + std::chrono::nanoseconds{timeout_ns};
  double const rate_hz = iq_applied->sample_rate_hz;
  bool const starting = segment == 0 && !detected.has_value();
  if(!streaming || Clock::now() - last_read > idle_restart) {
    if(streaming) {
      iq.stop();
    }
    streaming = false;
    restart_trace();
    if(auto const started = iq.start(); !started.has_value()) {
      return fail_with(started.error());
    }
    streaming = true;
    last_read = Clock::now();
  } else if(starting && Clock::now() - last_read > drain_after) {
    // a trace that starts after a pause on a running stream uses only samples taken after this call: what the stream holds goes unread
    trace_after_ns = now_ns();
    for(;;) {
      auto const drained = iq.read(0ns, std::span{buffer});
      if(!drained.has_value()) {
        if(drained.error().status != RFBENCH_ERROR_TIMEOUT) {
          restart_trace();
          return fail_with(drained.error());
        }
        break; // nothing is buffered any more, or none of it reaches the time the driver knows
      }
      auto const end_ns = drained->time_ns + static_cast<std::int64_t>(static_cast<double>(drained->count) / rate_hz * 1e9);
      if(end_ns >= *trace_after_ns) {
        break; // this block already holds samples taken after the call; they begin the trace
      }
    }
  }
  bool const single = plan.segments.size() == 1;
  std::size_t const wanted = plan.frames * plan.window_length;
  // a single segment paces the traces of a running stream
  auto const segment_samples = single ? std::max<std::uint64_t>(wanted, static_cast<std::uint64_t>(rate_hz / trace_rate_hz)) : wanted;
  while(segment < plan.segments.size()) {
    if(!detected.has_value()) {
      detected.emplace(center_hz - (span_hz / 2), center_hz + (span_hz / 2), points);
    }
    Segment const &current = plan.segments[segment];
    if(tuned_hz != current.center_hz) {
      RfbenchIqSettings request = make_iq_settings();
      request.fields = RFBENCH_IQ_FREQUENCY;
      request.center_hz = current.center_hz;
      auto const configured = iq.configure(request);
      if(!configured.has_value()) {
        iq_applied.reset(); // a failed configure may have changed settings
        tuned_hz = nan;
        restart_trace();
        return fail_with(configured.error());
      }
      iq_applied = *configured;
      tuned_hz = current.center_hz;
      frames.clear();
      samples_read = 0;
      settle_left = plan.settle_samples;
      last_read = Clock::now();
    }
    while(frames.size() < wanted || samples_read < segment_samples) {
      auto const left = std::max(deadline - Clock::now(), Clock::duration::zero());
      // no more than the segment needs, so that the rest begins the next trace
      std::uint64_t const needed =
          std::max<std::uint64_t>(settle_left + wanted - frames.size(), segment_samples - std::min(samples_read, segment_samples));
      std::size_t const requested = std::min<std::size_t>(buffer.size(), needed);
      auto const block = iq.read(left, std::span{buffer}.first(requested));
      if(!block.has_value()) {
        if(block.error().status != RFBENCH_ERROR_TIMEOUT) {
          restart_trace();
        }
        return fail_with(block.error());
      }
      last_read = Clock::now();
      if(block->settings_generation != iq_applied->settings_generation) {
        continue; // dropped; a change by a device setting is read back by the next configure
      }
      auto const block_end_ns = block->time_ns + static_cast<std::int64_t>(static_cast<double>(block->count) / rate_hz * 1e9);
      if(trace_after_ns.has_value() && block_end_ns < *trace_after_ns) {
        continue; // the block ends before the call: the stream still delivers what it buffered or what its latency holds
      }
      // of a block that crosses the call, the samples taken before it are dropped as well
      std::uint64_t stale = 0;
      if(trace_after_ns.has_value() && block->time_ns < *trace_after_ns) {
        stale = (*trace_after_ns - block->time_ns) * static_cast<std::uint64_t>(rate_hz) / 1000000000ULL + 1ULL;
      }
      stale = std::min<std::uint64_t>(stale, block->count);
      auto const skipped = static_cast<std::size_t>(std::min<std::uint64_t>(std::max<std::uint64_t>(settle_left, stale), block->count));
      settle_left = settle_left > static_cast<std::uint64_t>(skipped) ? settle_left - static_cast<std::uint64_t>(skipped) : 0ULL;
      std::size_t const used = std::min<std::size_t>(block->count - skipped, wanted - frames.size());
      if(used > 0) {
        // a gap before the first sample of a segment lies outside the trace
        flags |= frames.empty() ? block->flags & ~std::uint32_t{RFBENCH_RESULT_GAP} : block->flags;
        auto const offset_ns = [&](std::size_t samples) { return static_cast<std::int64_t>(static_cast<double>(samples) / rate_hz * 1e9); };
        if(frames.empty()) {
          if(segment == 0) {
            start_ns = block->time_ns + offset_ns(skipped);
          }
          full_scale = std::isfinite(block->full_scale) && block->full_scale > 0 ? block->full_scale : 1.0;
        }
        end_ns = block->time_ns + offset_ns(skipped + used);
        auto const first = buffer.begin() + static_cast<std::ptrdiff_t>(skipped);
        frames.insert(frames.end(), first, first + static_cast<std::ptrdiff_t>(used));
      }
      samples_read += block->count - skipped;
    }
    detected->add(spectrum_power(frames, plan.window_length, plan.fft_size, full_scale), rate_hz, iq_applied->center_hz, current, plan.dc_hz);
    frames.clear();
    samples_read = 0;
    ++segment;
  }
  Finished finished{.levels = std::vector<float>(points),
                    .negative_levels = std::vector<float>(detector == RFBENCH_DETECTOR_AUTO_PEAK ? points : 0),
                    .flags = flags,
                    .start_ns = start_ns,
                    .end_ns = end_ns};
  detected->finish(detector, finished.levels, finished.negative_levels);
  ready = std::move(finished);
  detected.reset();
  segment = 0;
  flags = 0;
  return deliver(*ready, trace, applied);
}

} // namespace rfbench
