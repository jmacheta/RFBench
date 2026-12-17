// The VNA time domain of doc/measurement.md#time-domain: the low-pass and band-pass transform of the S-parameter
// channels over pocketfft, the windows, the time gate and the distance-to-fault list.

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "pocketfft_hdronly.h"

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

using std::views::enumerate;
using std::views::iota;

// The speed of light in vacuum, m/s (the exact SI value), for the distance.
constexpr double speed_of_light = 299792458.0;
constexpr double two_pi = 2.0 * std::numbers::pi;

// The byte stride of a contiguous std::complex<double>: pocketfft's strides are in bytes, so 1 would read misaligned.
constexpr std::ptrdiff_t complex_stride = static_cast<std::ptrdiff_t>(sizeof(std::complex<double>));

// The Kaiser beta of the `normal` and `wide` gate shapes' edges (doc/measurement.md#time-domain).
constexpr double gate_kaiser_beta = 6.0;

// The Hamming window's coefficients, the standard 0.54 and 0.46 of w = 0.54 − 0.46·cos(2π·u).
constexpr double hamming_alpha = 0.54;
constexpr double hamming_beta = 0.46;

// The Bessel series' term cap and its convergence threshold.
constexpr int bessel_max_terms = 200;
constexpr double bessel_convergence = 1e-18;

// The factor 2 of the distance: the pulse travels to the fault and back, so the one-way distance is t·vf·c / 2.
constexpr double round_trip_factor = 2.0;

// The linear extrapolation of the DC point from the first two samples: 2·s(0) − s(1).
constexpr double dc_extrapolation_factor = 2.0;

// The mirrored harmonics sit at both ends of the spectrum, so the norm counts them twice.
constexpr double mirror_factor = 2.0;

// The low-pass's tolerance on the grid's start equaling the frequency step: within 1 % of it.
constexpr double lowpass_start_tolerance = 0.01;

// The distance-to-fault skirt: a local maximum within this many resolution cells (1/span) of a stronger peak is its
// window sidelobe unless it stands above the stronger one's level plus the window's peak sidelobe level. The distance
// is measured across the grid's wrap, so the negative-time sidelobes of the t≈0 response — wrapped to the cells
// before 1/Δf — stay masked by that peak (doc/measurement.md#time-domain).
constexpr double dtf_skirt_cells = 10.0;

// The distance-to-fault wrap guard: the wrapped t≈0 response sits in the last cells before 1/Δf, not faults.
constexpr double dtf_wrap_guard = 3.0;

// The skirt rule's tolerance: the grid samples a sidelobe at the window's PSL level a hair above it, so a candidate
// at that level is masked within this tolerance rather than leaking through the boundary.
constexpr double dtf_sidelobe_tolerance_db = 0.5;

// The windows' peak sidelobe levels, dB re their peak: the skirt rule's threshold. The Kaiser's falls linearly with
// its beta, matching the rectangular window at beta 0 and −44 dB at beta 6.
constexpr double sidelobe_rect_db = -13.3;
constexpr double sidelobe_hamming_db = -42.7;
constexpr double sidelobe_hann_db = -31.5;
constexpr double sidelobe_kaiser_per_beta_db = -5.1;

/**
 * The modified Bessel function of the first kind, order 0, by its series.
 *
 * @param arg the argument
 *
 * @return I0(arg)
 */
double bessel_i0(double arg) {
  double const quarter = (arg / 2.0) * (arg / 2.0);
  double term = 1.0;
  double sum = 1.0;
  for (int m = 1; m < bessel_max_terms; ++m) {
    term *= quarter / (static_cast<double>(m) * static_cast<double>(m));
    sum += term;
    if (term <= sum * bessel_convergence) {
      break;
    }
  }
  return sum;
}

/**
 * The window value at a normalised band position.
 *
 * @param name `rect`, `hamming`, `hann` or `kaiser`
 * @param band_pos the band position in [0, 1]
 * @param kaiser_beta the Kaiser window's beta
 *
 * @return the window's weight at band_pos
 */
double window_value(std::string_view name, double band_pos, double kaiser_beta) { // NOLINT(bugprone-easily-swappable-parameters): the band position and the Kaiser beta are the window's own two quantities
  if (name == "hann") {
    return 0.5 * (1.0 - std::cos(two_pi * band_pos));
  }
  if (name == "hamming") {
    return hamming_alpha - (hamming_beta * std::cos(two_pi * band_pos));
  }
  if (name == "kaiser") {
    double const radius = (2.0 * band_pos) - 1.0;
    double const arg = kaiser_beta * std::sqrt(std::max(0.0, 1.0 - (radius * radius)));
    return bessel_i0(arg) / bessel_i0(kaiser_beta);
  }
  return 1.0; // rect
}

/**
 * The low-pass window: the right half of the symmetric window over 0…f_max, weight 1 at DC and falling to the band
 * edge (doc/measurement.md#time-domain).
 *
 * @param name `rect`, `hamming`, `hann` or `kaiser`
 * @param count the grid's harmonic count
 * @param kaiser_beta the Kaiser window's beta
 *
 * @return count + 1 weights: index 0 the DC point, index k the harmonic k·Δf
 */
std::vector<double> lowpass_window(std::string_view name, std::size_t count, double kaiser_beta) {
  std::vector<double> weights(count + 1);
  for (auto index : iota(std::size_t{0}, count + 1)) {
    double const band_pos = count > 0 ? 0.5 + (0.5 * (static_cast<double>(index) / static_cast<double>(count))) : 0.5;
    weights[index] = window_value(name, band_pos, kaiser_beta);
  }
  return weights;
}

/**
 * The DC point of the low-pass spectrum, extrapolated from the first two samples: the magnitude linearly, the phase
 * linearly and snapped to the nearest multiple of π because the DC point is real (doc/measurement.md#time-domain).
 *
 * @param samples the channel's points, NaN already 0
 *
 * @return the DC point, real
 */
std::complex<double> dc_extrapolation(std::vector<std::complex<double>> const &samples) {
  if (samples.empty()) {
    return {0.0, 0.0};
  }
  if (samples.size() < 2) {
    return samples.front();
  }
  // The phases' wraps do not matter: a wrap shifts the extrapolated phase by 2π, and the snap to a multiple of π,
  // hence the sign, stays.
  double const phase = (dc_extrapolation_factor * std::arg(samples[0])) - std::arg(samples[1]);
  int const half_turns = static_cast<int>(std::lround(phase / std::numbers::pi));
  double const magnitude = std::max(0.0, (dc_extrapolation_factor * std::abs(samples[0])) - std::abs(samples[1]));
  return {magnitude * ((half_turns % 2 == 0) ? 1.0 : -1.0), 0.0};
}

/**
 * The window's peak sidelobe level, dB re its peak: the distance-to-fault skirt rule's threshold.
 *
 * @param name the window's name
 * @param kaiser_beta the Kaiser window's beta
 *
 * @return the level in dB, negative
 */
double window_sidelobe_db(std::string_view name, double kaiser_beta) {
  if (name == "hamming") {
    return sidelobe_hamming_db;
  }
  if (name == "hann") {
    return sidelobe_hann_db;
  }
  if (name == "kaiser") {
    return sidelobe_rect_db + (sidelobe_kaiser_per_beta_db * kaiser_beta);
  }
  return sidelobe_rect_db; // rect
}

/**
 * The smallest power of two at least n.
 *
 * @param bound the lower bound
 *
 * @return the power of two
 */
std::uint64_t next_pow2(std::uint64_t bound) {
  std::uint64_t result = 1;
  while (result < bound) {
    result <<= 1U;
  }
  return result;
}

/**
 * The gate window's weight at a time, for the `rect`, `normal` and `wide` shapes (doc/measurement.md#time-domain).
 * `normal` and `wide` are 1 over the whole interval and taper with a Kaiser half-window (β = 6) beyond each edge,
 * of half the interval's and the interval's width.
 *
 * @param shape `rect`, `normal` or `wide`
 * @param time the time in s
 * @param start the gate's low edge, s
 * @param stop the gate's high edge, s
 *
 * @return the window's weight at time, 0 outside the gate and its edges
 */
double gate_window(std::string_view shape, double time, double start, double stop) {
  if (shape == "rect") {
    return (time >= start && time <= stop) ? 1.0 : 0.0;
  }
  if (time >= start && time <= stop) {
    return 1.0;
  }
  double const width = shape == "wide" ? (stop - start) : 0.5 * (stop - start);
  double const distance = time < start ? start - time : time - stop;
  if (distance >= width) {
    return 0.0;
  }
  // The Kaiser half-window edge: the right half of the symmetric window, rescaled to reach 0 at the edge's outer end.
  double const edge_frac = distance / width;
  double const arg = gate_kaiser_beta * std::sqrt(std::max(0.0, 1.0 - (edge_frac * edge_frac)));
  return (bessel_i0(arg) - 1.0) / (bessel_i0(gate_kaiser_beta) - 1.0);
}

/**
 * Quadratic interpolation of a grid's values at a time, clamped to the grid's ends.
 *
 * @param grid_t the grid's times, ascending
 * @param grid_v the grid's values
 * @param time the time to interpolate at
 *
 * @return the interpolated value, the end value outside the grid
 */
double interpolate(std::vector<double> const &grid_t, std::vector<double> const &grid_v, double time) {
  std::size_t const count = grid_v.size();
  if (count == 0) {
    return 0.0;
  }
  if (count == 1 || time <= grid_t.front()) {
    return grid_v.front();
  }
  if (time >= grid_t.back()) {
    return grid_v.back();
  }
  auto const found = std::ranges::lower_bound(grid_t, time);
  std::size_t const index = static_cast<std::size_t>(found - grid_t.begin());
  // The three grid points around the time, the last two where the grid ends, so a short grid stays linear.
  std::size_t const last = std::min<std::size_t>(index + 1, count - 1);
  std::size_t const first = last >= 2 ? last - 2 : 0;
  double sum = 0.0;
  for (std::size_t a = first; a <= last; ++a) {
    double term = grid_v[a];
    for (std::size_t b = first; b <= last; ++b) {
      if (b != a) {
        term *= (time - grid_t[b]) / (grid_t[a] - grid_t[b]);
      }
    }
    sum += term;
  }
  return sum;
}

/**
 * The impulse magnitude's local maxima on the transform's grid: every point above both its neighbours across the
 * grid's wrap, in range or not, above the threshold or not. The search's candidates are the in-range ones above the
 * threshold; the skirt rule masks against all of them, because the t≈0 lobe's peak masks its wrapped skirt even
 * when the search starts past it (doc/measurement.md#time-domain).
 *
 * @param mag the impulse magnitude on the transform's grid
 *
 * @return the local maxima's indices, ascending
 */
std::vector<std::size_t> local_peaks(std::vector<double> const &mag) {
  std::vector<std::size_t> peaks;
  std::size_t const count = mag.size();
  for (std::size_t index = 0; index < count; ++index) {
    if (mag[index] > mag[(index + count - 1) % count] && mag[index] > mag[(index + 1) % count]) {
      peaks.push_back(index);
    }
  }
  return peaks;
}

/**
 * The distance-to-fault list of a band-pass reflection channel's impulse magnitude (doc/measurement.md#time-domain):
 * the in-range local maxima at or above the threshold inside [t_lo, t_hi] that no stronger local maximum of the grid
 * masks as its window sidelobe, each refined by the parabola through it and its two neighbours, highest first, up to
 * ten.
 *
 * @param mag the impulse magnitude on the transform's grid, linear
 * @param grid_t the transform's grid's times, s
 * @param t_lo the search's low edge, s
 * @param t_hi the search's high edge, s
 * @param velocity_factor the velocity factor
 * @param threshold_lin the threshold in linear magnitude, 10^(dtf_threshold / 20)
 * @param resolution the transform's resolution 1/span, s
 * @param sidelobe_db the window's peak sidelobe level, dB re its peak
 *
 * @return the faults, the distance in m (t·vf·c / 2) and the level in dB re full reflection
 */
std::vector<TimeDomainFault> dtf_faults(std::vector<double> const &mag, std::vector<double> const &grid_t, double t_lo,
                                        double t_hi, double velocity_factor, double threshold_lin, double resolution, // NOLINT(bugprone-easily-swappable-parameters): the trailing doubles are the search's two edges, the cable factor, the threshold, the resolution and the sidelobe level, each its own quantity; the check reports the pairs on this line
                                        double sidelobe_db) {
  std::size_t const count = mag.size();
  std::vector<std::size_t> const peaks = local_peaks(mag);
  // The candidates: the in-range local maxima above the threshold; the grid's first point joins with the grid's
  // wrap as its left neighbour, so a reflection whose delay falls below one bin is a candidate too.
  std::vector<std::size_t> candidates;
  for (std::size_t const index : peaks) {
    if (grid_t[index] < t_lo || grid_t[index] > t_hi || mag[index] < threshold_lin) {
      continue;
    }
    candidates.push_back(index);
  }
  // The skirt rule: a candidate within dtf_skirt_cells resolution cells of a stronger local maximum — in range or
  // not, above the threshold or not — is that one's window sidelobe unless it stands above the stronger one's level
  // plus the window's peak sidelobe level, within the grid's sampling tolerance.
  double const bin = count > 1 ? grid_t[1] - grid_t[0] : 0.0;
  // The grid's period, the alias-free range 1/Δf: the skirt rule's distance is measured across its wrap, so the
  // negative-time sidelobes of the t≈0 response — wrapped to the cells before 1/Δf — stay masked by that peak.
  double const period = bin * static_cast<double>(count);
  std::vector<std::size_t> kept;
  for (std::size_t const candidate : candidates) {
    double const level_db = 20.0 * std::log10(mag[candidate]);
    bool masked = false;
    for (std::size_t const other : peaks) {
      if (other == candidate || mag[other] <= mag[candidate]) {
        continue; // itself, or not stronger
      }
      double const gap = std::abs(grid_t[other] - grid_t[candidate]);
      if (std::min(gap, period - gap) > dtf_skirt_cells * resolution) {
        continue; // too far apart to be its sidelobe, straight or across the grid's wrap
      }
      if (level_db <= (20.0 * std::log10(mag[other])) + sidelobe_db + dtf_sidelobe_tolerance_db) {
        masked = true;
        break;
      }
    }
    if (!masked) {
      kept.push_back(candidate);
    }
  }
  std::vector<TimeDomainFault> faults;
  for (std::size_t const index : kept) {
    // The parabola through the point and its two neighbours: a fault between two bins sits at its vertex, not at the
    // higher sample, so both the distance and the level read the vertex. The grid's first point wraps to its last.
    double const y_left = mag[(index + count - 1) % count];
    double const y_peak = mag[index];
    double const y_right = mag[index + 1];
    double const curvature = y_left - (2.0 * y_peak) + y_right;
    double const offset = curvature != 0.0 ? 0.5 * (y_left - y_right) / curvature : 0.0;
    double const level = y_peak - (0.25 * (y_left - y_right) * offset);
    if (level <= 0.0) {
      continue;
    }
    double const fault_time = std::max(0.0, grid_t[index] + (offset * bin)); // the first point cannot refine below 0
    faults.push_back(TimeDomainFault{.distance = fault_time * velocity_factor * speed_of_light / round_trip_factor,
                                     .level_db = 20.0 * std::log10(level)});
  }
  std::ranges::stable_sort(faults,
                           [](TimeDomainFault const &lhs, TimeDomainFault const &rhs) { return lhs.level_db > rhs.level_db; });
  faults.resize(std::min<std::size_t>(faults.size(), 10)); // the list holds at most ten, highest first
  return faults;
}

// The frequency grid's quantities the transform reads off the frame (doc/measurement.md#time-domain).
struct GridInfo {
  double delta_f = 0.0;    // the grid's frequency step, Hz
  double alias_free = 0.0; // the alias-free range 1/Δf, the inverse FFT's period, s
  double span = 0.0;       // the measured span, Hz
};

/**
 * The time domain's grid checks (doc/measurement.md#time-domain): the low-pass's harmonic grid, the time grid's
 * range — it may start below 0, down to −1/(2Δf) — and the gate's interval.
 *
 * @param axis the frame's x axis, the frequency grid
 * @param spec the time domain settings
 * @param grid out: the grid's step, alias-free range and span
 *
 * @return the refusal reason, or nullopt
 */
std::optional<std::string> check_grid(device::Axis const &axis, TimeDomainSpec const &spec, GridInfo &grid) {
  bool const lowpass = spec.mode == "lowpass_impulse" || spec.mode == "lowpass_step";
  std::size_t const axis_count = axis_points(axis);
  std::vector<double> const freqs = x_values(axis, axis_count);
  double const f_start = freqs.empty() ? 0.0 : freqs.front();
  grid.delta_f = axis_count >= 2 ? (freqs.back() - freqs.front()) / static_cast<double>(axis_count - 1) : 0.0;
  grid.span = freqs.size() >= 2 ? freqs.back() - f_start : 0.0;
  if (lowpass && (grid.delta_f <= 0.0 || std::abs(f_start - grid.delta_f) > lowpass_start_tolerance * grid.delta_f)) {
    return "low-pass needs start equal to the frequency step";
  }
  grid.alias_free = grid.delta_f > 0.0 ? 1.0 / grid.delta_f : 0.0;
  double const t_start = spec.start.value_or(0.0);
  double const t_stop = spec.stop.value_or(grid.alias_free);
  if (t_start < -0.5 * grid.alias_free || t_stop < -0.5 * grid.alias_free || t_start > grid.alias_free ||
      t_stop > grid.alias_free) {
    return "time outside the alias-free range";
  }
  if (t_start > t_stop) {
    return "the time stop is below its start";
  }
  if (spec.gate.has_value() && spec.gate->on) {
    TimeGateSpec const &gate = spec.gate.value();
    if (gate.stop <= gate.start) {
      return "the gate's stop is not above its start";
    }
    if (gate.start < -0.5 * grid.alias_free || gate.stop > grid.alias_free) {
      return "the gate is outside the time range";
    }
  }
  return std::nullopt;
}

// The spectra a transform feeds: the windowed one for the display response, the unwindowed one for the gate.
struct Spectra {
  std::vector<std::complex<double>> windowed; // the windowed spectrum on the transform's grid
  std::vector<std::complex<double>> raw;      // the unwindowed spectrum, the gate's input
  std::size_t grid_len = 0;                   // the transform grid's length
  double norm = 1.0;                          // the divisor that makes an aligned impulse of |S| = 1 peak at 1
};

/**
 * The band-pass spectra: the window over the measured band, zero-padded to the next power of two at least
 * max(4·N, points), so the quadratic interpolation reads a peak that falls between two bins within 0.25 %.
 *
 * @param samples the channel's points, NaN already 0
 * @param name the window's name
 * @param kaiser_beta the Kaiser window's beta
 * @param points the output grid's point count
 *
 * @return the windowed and the unwindowed spectrum, the grid's length and the impulse's divisor
 */
Spectra bandpass_spectra(std::vector<std::complex<double>> const &samples, std::string_view name, double kaiser_beta,
                         std::size_t points) {
  Spectra out;
  std::size_t const count = samples.size();
  out.grid_len = static_cast<std::size_t>(next_pow2(std::max<std::uint64_t>(4 * count, points)));
  out.windowed.assign(out.grid_len, std::complex<double>{0.0, 0.0});
  out.raw.assign(out.grid_len, std::complex<double>{0.0, 0.0});
  double sum = 0.0;
  for (auto index : iota(std::size_t{0}, count)) {
    double const weight =
        window_value(name, count > 1 ? static_cast<double>(index) / static_cast<double>(count - 1) : 0.0, kaiser_beta);
    out.windowed[index] = weight * samples[index];
    out.raw[index] = samples[index];
    sum += weight;
  }
  out.norm = sum / static_cast<double>(out.grid_len);
  return out;
}

/**
 * The low-pass spectra: the DC point extrapolated from the first two samples, the harmonics 1…N over the right half
 * of the window, and their conjugate mirrors at the grid's end, zero-padded to the next power of two at least
 * max(8·N, points) so a reflection between two bins reads within 2 %.
 *
 * @param samples the channel's points, NaN already 0
 * @param name the window's name
 * @param kaiser_beta the Kaiser window's beta
 * @param points the output grid's point count
 *
 * @return the windowed and the unwindowed spectrum, the grid's length and the impulse's divisor
 */
Spectra lowpass_spectra(std::vector<std::complex<double>> const &samples, std::string_view name, double kaiser_beta,
                        std::size_t points) {
  Spectra out;
  std::size_t const count = samples.size();
  std::vector<std::complex<double>> extended(count + 1);
  extended[0] = dc_extrapolation(samples);
  for (auto index : iota(std::size_t{1}, count + 1)) {
    extended[index] = samples[index - 1];
  }
  std::vector<double> const weights = lowpass_window(name, count, kaiser_beta);
  out.grid_len = static_cast<std::size_t>(next_pow2(std::max<std::uint64_t>(8 * count, points)));
  out.windowed.assign(out.grid_len, std::complex<double>{0.0, 0.0});
  out.raw.assign(out.grid_len, std::complex<double>{0.0, 0.0});
  double weight_sum = 0.0;
  for (auto index : iota(std::size_t{0}, count + 1)) {
    out.windowed[index] = weights[index] * extended[index];
    out.raw[index] = extended[index];
    weight_sum += weights[index];
  }
  for (auto index : iota(std::size_t{1}, count + 1)) {
    out.windowed[out.grid_len - index] = std::conj(out.windowed[index]);
    out.raw[out.grid_len - index] = std::conj(out.raw[index]);
  }
  out.norm = (weights[0] + mirror_factor * (weight_sum - weights[0])) / static_cast<double>(out.grid_len);
  return out;
}

/**
 * The low-pass step response: the cumulative sum of the un-normalised impulse response, whose sum is the DC point,
 * so the step settles at the reflection for every window (doc/measurement.md#time-domain).
 *
 * @param time_response the transform's un-normalised time response
 * @param grid_len the grid's length
 * @param out the step response, one per grid point
 */
void step_of(std::vector<std::complex<double>> const &time_response, std::size_t grid_len, std::vector<double> &out) {
  double acc = 0.0;
  for (auto index : iota(std::size_t{0}, grid_len)) {
    acc += time_response[index].real();
    out[index] = acc;
  }
}

/**
 * The gated S of one channel: the unwindowed spectrum transformed to time, gated, and transformed back to frequency.
 * The gate acts on the unwindowed response, so no window distorts the S it replaces, and the gate's own shape sets
 * the edge effects (doc/measurement.md#time-domain).
 *
 * @param raw the unwindowed spectrum on the transform's grid
 * @param grid_len the grid's length
 * @param delta_f the grid's frequency step, Hz
 * @param gate the gate's settings
 * @param bandpass whether the mode is the band-pass
 * @param count the channel's point count
 *
 * @return the gated S, one per channel point
 */
std::vector<std::complex<float>> gate_back(std::vector<std::complex<double>> const &raw, std::size_t grid_len,
                                           double delta_f, TimeGateSpec const &gate, bool bandpass, std::size_t count) {
  bool const notch = gate.type == "notch";
  double const alias_free = 1.0 / delta_f;
  // The gate acts on the unwindowed time response, so the raw spectrum is transformed to time first — a second
  // inverse FFT, the window's own transform staying the display response's.
  std::vector<std::complex<double>> raw_time(grid_len);
  pocketfft::c2c({grid_len}, {complex_stride}, {complex_stride}, {0}, false, raw.data(), raw_time.data(),
                 1.0 / static_cast<double>(grid_len));
  std::vector<std::complex<double>> gated_time(grid_len);
  for (auto index : iota(std::size_t{0}, grid_len)) {
    double const time = static_cast<double>(index) / (static_cast<double>(grid_len) * delta_f);
    double weight = gate_window(gate.shape, time, gate.start, gate.stop);
    // A gate that starts below 0 also keeps the bins past the middle of the grid, at their negative times: the
    // weight is the max of both windows, because a tapered gate gives such a bin a small non-zero positive-time
    // weight, and that weight alone would lose the negative-time representative inside the gate.
    if (gate.start < 0.0 && index >= grid_len / 2) {
      weight = std::max(weight, gate_window(gate.shape, time - alias_free, gate.start, gate.stop));
    }
    gated_time[index] = raw_time[index] * (notch ? (1.0 - weight) : weight);
  }
  std::vector<std::complex<double>> back(grid_len);
  pocketfft::c2c({grid_len}, {complex_stride}, {complex_stride}, {0}, true, gated_time.data(), back.data(), 1.0);
  std::vector<std::complex<float>> gated_s(count);
  for (auto index : iota(std::size_t{0}, count)) {
    // The low-pass channel holds the harmonics 1…count; its extrapolated DC point is not part of it.
    auto const value = bandpass ? back[index] : back[index + 1];
    gated_s[index] = {static_cast<float>(value.real()), static_cast<float>(value.imag())};
  }
  return gated_s;
}

// One complex channel's transform: the display response on the output grid, the distance-to-fault list of a
// band-pass reflection channel, the gated S and the flag that the channel held NaN points.
struct ChannelTransform {
  std::vector<double> response;
  std::vector<TimeDomainFault> faults;
  std::optional<std::vector<std::complex<float>>> gated_s;
  bool has_nan = false;
};

/**
 * One complex channel's transform (doc/measurement.md#time-domain): the spectra, the inverse FFT to the time
 * response, the display response on the output grid — the magnitude for the band-pass, the real response for the
 * low-pass impulse, its cumulative sum for the step — the distance-to-fault list of a band-pass reflection channel,
 * and, with the gate on, the gated S back in frequency.
 *
 * @param points_f the channel's complex points, NaN still in them
 * @param channel_id the channel's id
 * @param spec the time domain settings
 * @param points the output grid's point count
 * @param time_grid the output grid, s
 * @param grid the frequency grid's step, alias-free range and span
 *
 * @return the channel's transform
 */
ChannelTransform transform_channel(std::vector<std::complex<float>> const &points_f, std::string const &channel_id,
                                   TimeDomainSpec const &spec, std::size_t points, std::vector<double> const &time_grid,
                                   GridInfo const &grid) {
  ChannelTransform out;
  bool const bandpass = spec.mode == "bandpass";
  std::size_t const count = points_f.size();
  std::vector<std::complex<double>> samples(count);
  for (auto [index, value] : enumerate(points_f)) {
    if (!std::isfinite(value.real()) || !std::isfinite(value.imag())) {
      out.has_nan = true; // a NaN point is 0 after the window, never carried on
    } else {
      samples[static_cast<std::size_t>(index)] = {static_cast<double>(value.real()), static_cast<double>(value.imag())};
    }
  }
  Spectra const spectra =
      bandpass ? bandpass_spectra(samples, spec.window, spec.kaiser_beta, points)
               : lowpass_spectra(samples, spec.window, spec.kaiser_beta, points);
  std::vector<std::complex<double>> time_response(spectra.grid_len);
  pocketfft::c2c({spectra.grid_len}, {complex_stride}, {complex_stride}, {0}, false, spectra.windowed.data(),
                 time_response.data(), 1.0 / static_cast<double>(spectra.grid_len));

  // The display response on the transform's grid, then the same on the output grid.
  std::vector<double> fft_time(spectra.grid_len);
  std::vector<double> fft_response(spectra.grid_len);
  for (auto index : iota(std::size_t{0}, spectra.grid_len)) {
    fft_time[index] = static_cast<double>(index) / (static_cast<double>(spectra.grid_len) * grid.delta_f);
    fft_response[index] = bandpass ? std::abs(time_response[index]) / spectra.norm : time_response[index].real() / spectra.norm;
  }
  if (spec.mode == "lowpass_step") {
    step_of(time_response, spectra.grid_len, fft_response);
  }
  out.response.resize(points);
  for (auto index : iota(std::size_t{0}, points)) {
    // A negative time reads the grid's other end: the response is periodic with the alias-free range.
    double const time = time_grid[index] < 0.0 ? time_grid[index] + grid.alias_free : time_grid[index];
    out.response[index] = interpolate(fft_time, fft_response, time);
  }
  if (bandpass && is_reflection_id(channel_id)) {
    // The search stops dtf_wrap_guard resolution cells before 1/Δf: the wrapped t≈0 response sits there.
    double const resolution = grid.span > 0.0 ? 1.0 / grid.span : 0.0;
    double const t_start = spec.start.value_or(0.0);
    double const t_stop = spec.stop.value_or(grid.alias_free);
    out.faults = dtf_faults(fft_response, fft_time, std::max(t_start, 0.0),
                            std::min(t_stop, grid.alias_free - (dtf_wrap_guard * resolution)), spec.velocity_factor,
                            std::pow(10.0, spec.dtf_threshold / 20.0), resolution,
                            window_sidelobe_db(spec.window, spec.kaiser_beta));
  }
  if (spec.gate.has_value() && spec.gate->on) {
    out.gated_s = gate_back(spectra.raw, spectra.grid_len, grid.delta_f, spec.gate.value(), bandpass, count);
  }
  return out;
}

} // namespace

TimeDomainResult time_domain_of(device::Frame const &frame, TimeDomainSpec const &spec,
                                std::vector<std::optional<std::vector<std::complex<float>>>> &gated) {
  TimeDomainResult out;
  out.mode = spec.mode;

  GridInfo grid;
  if (auto const why = check_grid(frame.x, spec, grid); why.has_value()) {
    out.reason = why.value();
    return out;
  }
  // Echoed only once the grid validated and the transform runs: the badge and the provenance say the gate is on
  // because it is applied (doc/measurement.md#time-domain).
  if (spec.gate.has_value() && spec.gate->on) {
    out.gate = spec.gate;
  }

  // The output time grid and the distance grid per channel kind.
  std::size_t const points = spec.points;
  double const t_start = spec.start.value_or(0.0);
  double const t_stop = spec.stop.value_or(grid.alias_free);
  std::vector<double> time_grid(points);
  double const step = points > 1 ? (t_stop - t_start) / static_cast<double>(points - 1) : 0.0;
  for (auto index : iota(std::size_t{0}, points)) {
    time_grid[index] = t_start + (step * static_cast<double>(index));
  }
  out.time = time_grid;
  double const velocity_factor = spec.velocity_factor;
  std::vector<double> reflection(points);
  std::vector<double> transmission(points);
  for (auto index : iota(std::size_t{0}, points)) {
    reflection[index] = time_grid[index] * velocity_factor * speed_of_light / round_trip_factor;
    transmission[index] = time_grid[index] * velocity_factor * speed_of_light;
  }
  out.distance["reflection"] = std::move(reflection);
  out.distance["transmission"] = std::move(transmission);

  // The transform of every complex channel; the first channel of an id carries its values and faults.
  gated.clear();
  for (auto const &channel : frame.channels) {
    auto const *points_f = std::get_if<std::vector<std::complex<float>>>(&channel.data);
    if (points_f == nullptr) {
      continue; // a real channel carries no time domain
    }
    ChannelTransform result = transform_channel(*points_f, channel.id, spec, points, time_grid, grid);
    if (result.has_nan) {
      out.warnings.push_back("the channel " + channel.id + " holds NaN points, treated as 0");
    }
    if (!out.values.contains(channel.id)) {
      out.values[channel.id] = std::move(result.response);
      if (!result.faults.empty()) {
        out.faults[channel.id] = std::move(result.faults);
      }
    }
    gated.emplace_back(std::move(result.gated_s));
  }

  return out;
}

} // namespace rfbench::measure