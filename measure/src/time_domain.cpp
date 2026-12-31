#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <expected>
#include <numbers>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "pocketfft_hdronly.h"

#include "rfbench/measure/measure.hpp"
#include "rfbench/transport/contract.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

using std::views::enumerate;
using std::views::iota;

// m/s, exact
constexpr double speed_of_light = 299792458.0;
constexpr double two_pi = 2.0 * std::numbers::pi;

// pocketfft's strides are in bytes: 1 would read misaligned.
constexpr std::ptrdiff_t complex_stride = static_cast<std::ptrdiff_t>(sizeof(std::complex<double>));

// Of the `normal` and `wide` shapes' edges.
constexpr double gate_kaiser_beta = 6.0;

// w = 0.54 − 0.46·cos(2π·u)
constexpr double hamming_alpha = 0.54;
constexpr double hamming_beta = 0.46;

// The pulse travels to the fault and back: t·vf·c / 2.
constexpr double round_trip_factor = 2.0;

// 2·s(0) − s(1)
constexpr double dc_extrapolation_factor = 2.0;

// The mirrored harmonics sit at both ends of the spectrum, so the norm counts them twice.
constexpr double mirror_factor = 2.0;

// Of the grid's start equaling the frequency step.
constexpr double lowpass_start_tolerance = 0.01;

// Of a point's place on an even grid, in steps.
constexpr double even_tolerance = 0.01;

// In resolution cells (1/span) from a stronger peak, across the grid's wrap: a maximum there is its window sidelobe
// unless it stands above that peak's level plus the window's sidelobe level.
constexpr double dtf_skirt_cells = 10.0;

// The wrapped t≈0 response sits in the last cells before 1/Δf.
constexpr double dtf_wrap_guard = 3.0;

// The grid samples a sidelobe a hair above the window's level.
constexpr double dtf_sidelobe_tolerance_db = 0.5;

// Peak sidelobe levels, dB re their peak.
constexpr double sidelobe_rect_db = -13.3;
constexpr double sidelobe_hamming_db = -42.7;
constexpr double sidelobe_hann_db = -31.5;
constexpr std::array<std::pair<double, double>, 9> sidelobe_kaiser_db{
    // by beta
    {{0, sidelobe_rect_db}, {1, -14.7}, {2, -18.5}, {3, -23.8}, {4, -30.0}, {6, -43.8}, {8, -58.6}, {10, -74.1}, {13, -97.9}}};

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the band position and the Kaiser beta are the window's own two quantities
double window_value(TimeWindow window, double band_pos, double kaiser_beta) {
  if(window == TimeWindow::hann) {
    return 0.5 * (1.0 - std::cos(two_pi * band_pos));
  }
  if(window == TimeWindow::hamming) {
    return hamming_alpha - (hamming_beta * std::cos(two_pi * band_pos));
  }
  if(window == TimeWindow::kaiser) {
    double const radius = (2.0 * band_pos) - 1.0;
    double const arg = kaiser_beta * std::sqrt(std::max(0.0, 1.0 - (radius * radius)));
    return std::cyl_bessel_i(0.0, arg) / std::cyl_bessel_i(0.0, kaiser_beta);
  }
  return 1.0; // rect
}

/** The right half of the symmetric window: index 0 is DC with weight 1, index k the harmonic k·Δf. */
std::vector<double> lowpass_window(TimeWindow window, std::size_t count, double kaiser_beta) {
  std::vector<double> weights(count + 1);
  for(auto index : iota(std::size_t{0}, count + 1)) {
    double const band_pos = count > 0 ? 0.5 + (0.5 * (static_cast<double>(index) / static_cast<double>(count))) : 0.5;
    weights[index] = window_value(window, band_pos, kaiser_beta);
  }
  return weights;
}

/** The phase is snapped to a multiple of π because the DC point is real; NaN points are already 0. */
std::complex<double> dc_extrapolation(std::vector<std::complex<double>> const &samples) {
  if(samples.empty()) {
    return {0.0, 0.0};
  }
  if(samples.size() < 2) {
    return samples.front();
  }
  // A wrap shifts the extrapolated phase by 2π, so the snapped sign stays.
  double const phase = (dc_extrapolation_factor * std::arg(samples[0])) - std::arg(samples[1]);
  int const half_turns = static_cast<int>(std::lround(phase / std::numbers::pi));
  double const magnitude = std::max(0.0, (dc_extrapolation_factor * std::abs(samples[0])) - std::abs(samples[1]));
  return {magnitude * ((half_turns % 2 == 0) ? 1.0 : -1.0), 0.0};
}

/** dB re its peak, negative */
double window_sidelobe_db(TimeWindow window, double kaiser_beta) {
  if(window == TimeWindow::hamming) {
    return sidelobe_hamming_db;
  }
  if(window == TimeWindow::hann) {
    return sidelobe_hann_db;
  }
  if(window == TimeWindow::kaiser) {
    auto const past = static_cast<std::size_t>(
        std::ranges::count_if(sidelobe_kaiser_db, [&](double beta) { return beta <= kaiser_beta; }, &std::pair<double, double>::first));
    if(past == 0 || past == sidelobe_kaiser_db.size()) {
      return past == 0 ? sidelobe_rect_db : sidelobe_kaiser_db.back().second;
    }
    auto const &[low_beta, low_db] = sidelobe_kaiser_db.at(past - 1);
    auto const &[high_beta, high_db] = sidelobe_kaiser_db.at(past);
    return std::lerp(low_db, high_db, (kaiser_beta - low_beta) / (high_beta - low_beta));
  }
  return sidelobe_rect_db; // rect
}

std::uint64_t next_pow2(std::uint64_t bound) {
  std::uint64_t result = 1;
  while(result < bound) {
    result <<= 1U;
  }
  return result;
}

/**
 * `normal` and `wide` are 1 over the interval and taper beyond each edge with a Kaiser half-window, half the interval wide
 * and as wide as it.
 */
double gate_window(GateShape shape, double time, double start, double stop) {
  if(shape == GateShape::rect) {
    return (time >= start && time <= stop) ? 1.0 : 0.0;
  }
  if(time >= start && time <= stop) {
    return 1.0;
  }
  double const width = shape == GateShape::wide ? (stop - start) : 0.5 * (stop - start);
  double const distance = time < start ? start - time : time - stop;
  if(distance >= width) {
    return 0.0;
  }
  // The right half of the symmetric window, rescaled to reach 0 at the edge's outer end.
  double const edge_frac = distance / width;
  double const arg = gate_kaiser_beta * std::sqrt(std::max(0.0, 1.0 - (edge_frac * edge_frac)));
  return (std::cyl_bessel_i(0.0, arg) - 1.0) / (std::cyl_bessel_i(0.0, gate_kaiser_beta) - 1.0);
}

/** Quadratic, clamped to the grid's ends; `grid_t` ascends. */
double interpolate(std::vector<double> const &grid_t, std::vector<double> const &grid_v, double time) RFBENCH_PRE(grid_t.size() == grid_v.size()) {
  std::size_t const count = grid_v.size();
  if(count == 0) {
    return 0.0;
  }
  if(count == 1 || time <= grid_t.front()) {
    return grid_v.front();
  }
  if(time >= grid_t.back()) {
    return grid_v.back();
  }
  auto const found = std::ranges::lower_bound(grid_t, time);
  std::size_t const index = static_cast<std::size_t>(found - grid_t.begin());
  // The three grid points around the time, the last two where the grid ends, so a short grid stays linear.
  std::size_t const last = std::min<std::size_t>(index + 1, count - 1);
  std::size_t const first = last >= 2 ? last - 2 : 0;
  double sum = 0.0;
  for(std::size_t a = first; a <= last; ++a) {
    double term = grid_v[a];
    for(std::size_t b = first; b <= last; ++b) {
      if(b != a) {
        term *= (time - grid_t[b]) / (grid_t[a] - grid_t[b]);
      }
    }
    sum += term;
  }
  return sum;
}

/** Across the grid's wrap, in range or not: the t≈0 lobe masks its wrapped skirt even when the search starts past it. */
std::vector<std::size_t> local_peaks(std::vector<double> const &mag) {
  std::vector<std::size_t> peaks;
  std::size_t const count = mag.size();
  for(std::size_t index = 0; index < count; ++index) {
    if(mag[index] > mag[(index + count - 1) % count] && mag[index] > mag[(index + 1) % count]) {
      peaks.push_back(index);
    }
  }
  return peaks;
}

/** The local maxima inside [t_lo, t_hi] at or above the threshold that no stronger one masks, highest first, up to ten. */
std::vector<TimeDomainFault> dtf_faults(
    std::vector<double> const &mag, std::vector<double> const &grid_t, double t_lo,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the trailing doubles are the search's two edges, the cable factor, the threshold, the resolution and the sidelobe level, each its own quantity; the check reports the pairs on this line
    double t_hi, double velocity_factor, double threshold_lin, double resolution, double sidelobe_db)
    RFBENCH_PRE(mag.size() == grid_t.size() && velocity_factor > 0 && resolution >= 0 && sidelobe_db <= 0) {
  std::size_t const count = mag.size();
  std::vector<std::size_t> const peaks = local_peaks(mag);
  // The first point's left neighbour is the last: a reflection with a delay below one bin is a candidate too.
  std::vector<std::size_t> candidates;
  for(std::size_t const index : peaks) {
    if(grid_t[index] < t_lo || grid_t[index] > t_hi || mag[index] < threshold_lin) {
      continue;
    }
    candidates.push_back(index);
  }
  // Masked by any stronger maximum within dtf_skirt_cells, in range or not.
  double const bin = count > 1 ? grid_t[1] - grid_t[0] : 0.0;
  // The alias-free range 1/Δf; distances are measured across its wrap.
  double const period = bin * static_cast<double>(count);
  std::vector<std::size_t> kept;
  for(std::size_t const candidate : candidates) {
    double const level_db = 20.0 * std::log10(mag[candidate]);
    bool masked = false;
    for(std::size_t const other : peaks) {
      if(other == candidate || mag[other] <= mag[candidate]) {
        continue; // itself, or not stronger
      }
      double const gap = std::abs(grid_t[other] - grid_t[candidate]);
      if(std::min(gap, period - gap) > dtf_skirt_cells * resolution) {
        continue; // straight or across the grid's wrap
      }
      if(level_db <= (20.0 * std::log10(mag[other])) + sidelobe_db + dtf_sidelobe_tolerance_db) {
        masked = true;
        break;
      }
    }
    if(!masked) {
      kept.push_back(candidate);
    }
  }
  std::vector<TimeDomainFault> faults;
  for(std::size_t const index : kept) {
    // A fault between two bins sits at the parabola's vertex, not at the higher sample.
    RFBENCH_ASSERT(index + 1 < count); // the search ends before the grid's last cells
    double const y_left = mag[(index + count - 1) % count];
    double const y_peak = mag[index];
    double const y_right = mag[index + 1];
    Vertex const top = vertex(y_left, y_peak, y_right).value_or(Vertex{.shift = 0, .height = y_peak});
    if(top.height <= 0.0) {
      continue;
    }
    double const fault_time = std::max(0.0, grid_t[index] + (top.shift * bin)); // the first point cannot refine below 0
    faults.push_back(
        TimeDomainFault{.distance = fault_time * velocity_factor * speed_of_light / round_trip_factor, .level_db = 20.0 * std::log10(top.height)});
  }
  std::ranges::stable_sort(faults, [](TimeDomainFault const &lhs, TimeDomainFault const &rhs) { return lhs.level_db > rhs.level_db; });
  faults.resize(std::min<std::size_t>(faults.size(), 10));
  return faults;
}

struct GridInfo {
  double delta_f = 0.0;    // Hz
  double alias_free = 0.0; // 1/Δf, the inverse FFT's period, s
  double span = 0.0;       // Hz
  double wrapped = 0.0;    // the share of the grid before 1/Δf that holds the negative times of a response at 0
  double start = 0.0;      // s, of the display
  double stop = 0.0;
};

/** The time grid may start at −1/(2Δf). Else why it is refused. */
std::expected<GridInfo, std::string> check_grid(device::Axis const &axis, TimeDomainSpec const &spec) {
  GridInfo grid;
  bool const lowpass = spec.mode == TimeMode::lowpass_impulse || spec.mode == TimeMode::lowpass_step;
  std::size_t const axis_count = axis_points(axis);
  std::vector<double> const freqs = x_values(axis, axis_count);
  if(axis.unit != "Hz" || axis_count < 2 || !(freqs.back() > freqs.front())) {
    return std::unexpected("needs a frequency sweep");
  }
  double const f_start = freqs.front();
  grid.span = freqs.back() - f_start;
  grid.delta_f = grid.span / static_cast<double>(axis_count - 1);
  for(auto const [index, freq] : enumerate(freqs)) {
    if(!(std::abs(freq - f_start - (static_cast<double>(index) * grid.delta_f)) <= even_tolerance * grid.delta_f)) {
      return std::unexpected("needs evenly spaced points");
    }
  }
  if(lowpass && std::abs(f_start - grid.delta_f) > lowpass_start_tolerance * grid.delta_f) {
    return std::unexpected("low-pass needs start equal to the frequency step");
  }
  double weight = 0;
  for(auto const index : iota(std::size_t{0}, axis_count)) {
    weight += window_value(spec.window, static_cast<double>(index) / static_cast<double>(axis_count - 1), spec.kaiser_beta);
  }
  if(!lowpass && !(weight > 0)) {
    return std::unexpected("too few points"); // a Hann window of two points is all zeros
  }
  grid.alias_free = 1.0 / grid.delta_f;
  grid.wrapped = std::min(0.5, dtf_wrap_guard * grid.delta_f / grid.span);
  grid.start = spec.start.value_or(0.0);
  // A step falls back to 0 where its negative times begin.
  grid.stop = spec.stop.value_or(spec.mode == TimeMode::lowpass_step ? grid.alias_free * (1.0 - grid.wrapped) : grid.alias_free);
  if(grid.start < -0.5 * grid.alias_free || grid.stop < -0.5 * grid.alias_free || grid.start > grid.alias_free || grid.stop > grid.alias_free) {
    return std::unexpected("time outside the alias-free range");
  }
  if(grid.start > grid.stop) {
    return std::unexpected("the time stop is below its start");
  }
  if(spec.gate.has_value() && spec.gate->on) {
    TimeGateSpec const &gate = spec.gate.value();
    if(gate.stop <= gate.start) {
      return std::unexpected("the gate's stop is not above its start");
    }
    if(gate.start < -0.5 * grid.alias_free || gate.stop > grid.alias_free) {
      return std::unexpected("the gate is outside the time range");
    }
  }
  return grid;
}

// The windowed one for the display, the unwindowed one for the gate.
struct Spectra {
  std::vector<std::complex<double>> windowed;
  std::vector<std::complex<double>> raw;
  std::size_t grid_len = 0;
  double norm = 1.0; // the divisor that makes an aligned impulse of |S| = 1 peak at 1
};

/** Zero-padded to a power of two at least max(4·N, points): a peak between two bins reads within 0.25 %. */
Spectra bandpass_spectra(std::vector<std::complex<double>> const &samples, TimeWindow window, double kaiser_beta, std::size_t points) {
  Spectra out;
  std::size_t const count = samples.size();
  out.grid_len = static_cast<std::size_t>(next_pow2(std::max<std::uint64_t>(4 * count, points)));
  out.windowed.assign(out.grid_len, std::complex<double>{0.0, 0.0});
  out.raw.assign(out.grid_len, std::complex<double>{0.0, 0.0});
  double sum = 0.0;
  for(auto index : iota(std::size_t{0}, count)) {
    double const weight = window_value(window, count > 1 ? static_cast<double>(index) / static_cast<double>(count - 1) : 0.0, kaiser_beta);
    out.windowed[index] = weight * samples[index];
    out.raw[index] = samples[index];
    sum += weight;
  }
  RFBENCH_ASSERT(std::has_single_bit(out.grid_len) && count <= out.grid_len);
  out.norm = sum / static_cast<double>(out.grid_len);
  return out;
}

/**
 * DC, the harmonics 1…N and their conjugate mirrors, zero-padded to a power of two at least max(8·N, points):
 * a reflection between two bins reads within 2 %.
 */
Spectra lowpass_spectra(std::vector<std::complex<double>> const &samples, TimeWindow window, double kaiser_beta, std::size_t points) {
  Spectra out;
  std::size_t const count = samples.size();
  std::vector<std::complex<double>> extended(count + 1);
  extended[0] = dc_extrapolation(samples);
  for(auto index : iota(std::size_t{1}, count + 1)) {
    extended[index] = samples[index - 1];
  }
  std::vector<double> const weights = lowpass_window(window, count, kaiser_beta);
  out.grid_len = static_cast<std::size_t>(next_pow2(std::max<std::uint64_t>(8 * count, points)));
  out.windowed.assign(out.grid_len, std::complex<double>{0.0, 0.0});
  out.raw.assign(out.grid_len, std::complex<double>{0.0, 0.0});
  double weight_sum = 0.0;
  for(auto index : iota(std::size_t{0}, count + 1)) {
    out.windowed[index] = weights[index] * extended[index];
    out.raw[index] = extended[index];
    weight_sum += weights[index];
  }
  for(auto index : iota(std::size_t{1}, count + 1)) {
    out.windowed[out.grid_len - index] = std::conj(out.windowed[index]);
    out.raw[out.grid_len - index] = std::conj(out.raw[index]);
  }
  RFBENCH_ASSERT(std::has_single_bit(out.grid_len) && 2 * count < out.grid_len);
  out.norm = (weights[0] + mirror_factor * (weight_sum - weights[0])) / static_cast<double>(out.grid_len);
  return out;
}

/**
 * The un-normalised impulse response sums to the DC point, so the step settles at the reflection for every window. The last
 * `wrapped` points are negative times: the sum begins with them.
 */
void step_of(std::vector<std::complex<double>> const &time_response, std::size_t wrapped, std::vector<double> &out)
    RFBENCH_PRE(time_response.size() == out.size() && wrapped < out.size()) {
  double acc = 0.0;
  std::size_t const first = out.size() - wrapped;
  for(std::size_t place = 0; place < out.size(); ++place) {
    std::size_t const index = (first + place) % out.size();
    acc += time_response[index].real();
    out[index] = acc;
  }
}

/** The gate acts on the unwindowed response, so no window distorts the S it replaces. */
std::vector<std::complex<float>> gate_back(std::vector<std::complex<double>> const &raw, std::size_t grid_len, double delta_f,
                                           TimeGateSpec const &gate, bool bandpass, std::size_t count)
    RFBENCH_PRE(raw.size() == grid_len && delta_f > 0 && gate.start < gate.stop && count < grid_len) {
  bool const notch = gate.notch;
  double const alias_free = 1.0 / delta_f;
  // A second inverse FFT: the first one's response is windowed.
  std::vector<std::complex<double>> raw_time(grid_len);
  pocketfft::c2c({grid_len}, {complex_stride}, {complex_stride}, {0}, false, raw.data(), raw_time.data(), 1.0 / static_cast<double>(grid_len));
  std::vector<std::complex<double>> gated_time(grid_len);
  for(auto index : iota(std::size_t{0}, grid_len)) {
    double const time = static_cast<double>(index) / (static_cast<double>(grid_len) * delta_f);
    double weight = gate_window(gate.shape, time, gate.start, gate.stop);
    // The bins past the grid's middle also stand at their negative times, which a gate or its taper may reach.
    if(index >= grid_len / 2) {
      weight = std::max(weight, gate_window(gate.shape, time - alias_free, gate.start, gate.stop));
    }
    gated_time[index] = raw_time[index] * (notch ? (1.0 - weight) : weight);
  }
  std::vector<std::complex<double>> back(grid_len);
  pocketfft::c2c({grid_len}, {complex_stride}, {complex_stride}, {0}, true, gated_time.data(), back.data(), 1.0);
  std::vector<std::complex<float>> gated_s(count);
  for(auto index : iota(std::size_t{0}, count)) {
    // The low-pass channel holds the harmonics 1…count; its extrapolated DC point is not part of it.
    auto const value = bandpass ? back[index] : back[index + 1];
    gated_s[index] = {static_cast<float>(value.real()), static_cast<float>(value.imag())};
  }
  return gated_s;
}

struct ChannelTransform {
  std::vector<double> response;
  std::vector<TimeDomainFault> faults;
  std::optional<std::vector<std::complex<float>>> gated_s;
  bool has_nan = false;
};

/** The display is the magnitude for a band-pass, the real response for a low-pass impulse, its cumulative sum for a step. */
ChannelTransform transform_channel(std::vector<std::complex<float>> const &points_f, std::string const &channel_id, TimeDomainSpec const &spec,
                                   std::vector<double> const &time_grid, GridInfo const &grid)
    RFBENCH_PRE(time_grid.size() == spec.points && grid.delta_f > 0) {
  std::size_t const points = spec.points;
  ChannelTransform out;
  bool const bandpass = spec.mode == TimeMode::bandpass;
  std::size_t const count = points_f.size();
  std::vector<std::complex<double>> samples(count);
  for(auto [index, value] : enumerate(points_f)) {
    if(!std::isfinite(value.real()) || !std::isfinite(value.imag())) {
      out.has_nan = true; // a NaN point is 0 after the window, never carried on
    } else {
      samples[static_cast<std::size_t>(index)] = {static_cast<double>(value.real()), static_cast<double>(value.imag())};
    }
  }
  Spectra const spectra =
      bandpass ? bandpass_spectra(samples, spec.window, spec.kaiser_beta, points) : lowpass_spectra(samples, spec.window, spec.kaiser_beta, points);
  std::vector<std::complex<double>> time_response(spectra.grid_len);
  pocketfft::c2c({spectra.grid_len}, {complex_stride}, {complex_stride}, {0}, false, spectra.windowed.data(), time_response.data(),
                 1.0 / static_cast<double>(spectra.grid_len));

  std::vector<double> fft_time(spectra.grid_len);
  std::vector<double> fft_response(spectra.grid_len);
  for(auto index : iota(std::size_t{0}, spectra.grid_len)) {
    fft_time[index] = static_cast<double>(index) / (static_cast<double>(spectra.grid_len) * grid.delta_f);
    fft_response[index] = bandpass ? std::abs(time_response[index]) / spectra.norm : time_response[index].real() / spectra.norm;
  }
  if(spec.mode == TimeMode::lowpass_step) {
    // Two points less, so that reading the default stop between points stays before the edge.
    auto const wrapped = static_cast<std::size_t>(grid.wrapped * static_cast<double>(spectra.grid_len));
    step_of(time_response, wrapped > 2 ? wrapped - 2 : 0, fft_response);
  }
  out.response.resize(points);
  // An impulse response is periodic: past the last bin comes the first. A step is not.
  bool const periodic = spec.mode != TimeMode::lowpass_step;
  if(periodic) {
    fft_time.push_back(grid.alias_free);
    fft_response.push_back(fft_response.front());
  }
  for(auto index : iota(std::size_t{0}, points)) {
    // A negative time reads the grid's other end: the response is periodic with the alias-free range.
    double const time = time_grid[index] < 0.0 ? time_grid[index] + grid.alias_free : time_grid[index];
    out.response[index] = interpolate(fft_time, fft_response, time);
  }
  if(periodic) {
    fft_time.pop_back();
    fft_response.pop_back();
  }
  if(bandpass && is_reflection_id(channel_id)) {
    // The wrapped t≈0 response sits in the last dtf_wrap_guard resolution cells before 1/Δf.
    double const resolution = 1.0 / grid.span;
    out.faults =
        dtf_faults(fft_response, fft_time, std::max(grid.start, 0.0), std::min(grid.stop, grid.alias_free - (dtf_wrap_guard * resolution)),
                   spec.velocity_factor, std::pow(10.0, spec.dtf_threshold / 20.0), resolution, window_sidelobe_db(spec.window, spec.kaiser_beta));
  }
  if(spec.gate.has_value() && spec.gate->on) {
    out.gated_s = gate_back(spectra.raw, spectra.grid_len, grid.delta_f, spec.gate.value(), bandpass, count);
  }
  return out;
}

} // namespace

TimeDomainOfFrame time_domain_of(device::Frame const &frame, TimeDomainSpec const &spec) {
  TimeDomainOfFrame done;
  TimeDomainResult &out = done.result;
  out.mode = spec.mode;

  auto const checked = check_grid(frame.x, spec);
  if(!checked.has_value()) {
    out.reason = checked.error();
    return done;
  }
  GridInfo const &grid = *checked;
  // Echoed only once the transform runs: the badge and the provenance say that the gate is applied.
  if(spec.gate.has_value() && spec.gate->on) {
    out.gate = spec.gate;
  }

  std::size_t const points = spec.points;
  std::vector<double> time_grid(points);
  double const step = points > 1 ? (grid.stop - grid.start) / static_cast<double>(points - 1) : 0.0;
  for(auto index : iota(std::size_t{0}, points)) {
    time_grid[index] = grid.start + (step * static_cast<double>(index));
  }
  out.time = time_grid;
  double const velocity_factor = spec.velocity_factor;
  std::vector<double> reflection(points);
  std::vector<double> transmission(points);
  for(auto index : iota(std::size_t{0}, points)) {
    reflection[index] = time_grid[index] * velocity_factor * speed_of_light / round_trip_factor;
    transmission[index] = time_grid[index] * velocity_factor * speed_of_light;
  }
  out.reflection_distance = std::move(reflection);
  out.transmission_distance = std::move(transmission);

  done.gated.resize(frame.channels.size());
  out.values.resize(frame.channels.size());
  out.faults.resize(frame.channels.size());
  for(auto const &[position, channel] : enumerate(frame.channels)) {
    auto const *points_f = std::get_if<std::vector<std::complex<float>>>(&channel.data);
    if(points_f == nullptr) {
      continue; // a real channel carries no time domain
    }
    ChannelTransform result = transform_channel(*points_f, channel.id, spec, time_grid, grid);
    if(result.has_nan) {
      out.warnings.push_back("the channel " + channel.id + " holds NaN points, treated as 0");
    }
    auto const index = static_cast<std::size_t>(position);
    out.values[index] = std::move(result.response);
    out.faults[index] = std::move(result.faults);
    done.gated[index] = std::move(result.gated_s);
  }

  return done;
}

} // namespace rfbench::measure
