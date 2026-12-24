// Analog demodulation of one capture: AM, FM and PM, with the carrier's offset and drift fitted out together with the
// modulating tone.

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <format>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pocketfft_hdronly.h"

#include "iq_demod.hpp"

namespace rfbench::measure {
namespace {

constexpr double two_pi = 2 * std::numbers::pi;
constexpr double min_periods = 2;
constexpr std::size_t max_harmonics = 10;
constexpr double tone_over_mean = 50;  // a spectral peak this far above the mean bin (in power) is a tone
constexpr double singular = 1e-12;     // a pivot of the least squares below it carries nothing
constexpr double lowest_power = 1e-15; // a ratio or an amplitude below it is rounding
constexpr double lowest_line = 1e-12;  // of the spectrum, -240 dB
constexpr double flat_carrier = 1.5;   // E|z|^4 / (E|z|^2)^2 of a constant envelope: 1, of noise: 2

// The least-squares solution of the normal equations `matrix` x = `right` (row major); Gauss with partial pivoting.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the matrix and its right side, at one call
std::vector<double> solve(std::vector<double> matrix, std::vector<double> right) {
  std::size_t const size = right.size();
  for(std::size_t column = 0; column < size; ++column) {
    std::size_t pivot = column;
    for(std::size_t row = column + 1; row < size; ++row) {
      pivot = std::abs(matrix[(row * size) + column]) > std::abs(matrix[(pivot * size) + column]) ? row : pivot;
    }
    for(std::size_t at = 0; at < size; ++at) {
      std::swap(matrix[(column * size) + at], matrix[(pivot * size) + at]);
    }
    std::swap(right[column], right[pivot]);
    double const diagonal = matrix[(column * size) + column];
    if(std::abs(diagonal) < singular) {
      continue;
    }
    for(std::size_t row = column + 1; row < size; ++row) {
      double const factor = matrix[(row * size) + column] / diagonal;
      for(std::size_t at = column; at < size; ++at) {
        matrix[(row * size) + at] -= factor * matrix[(column * size) + at];
      }
      right[row] -= factor * right[column];
    }
  }
  std::vector<double> result(size, 0.0);
  for(std::size_t row = size; row-- > 0;) {
    double value = right[row];
    for(std::size_t at = row + 1; at < size; ++at) {
      value -= matrix[(row * size) + at] * result[at];
    }
    double const diagonal = matrix[(row * size) + row];
    result[row] = std::abs(diagonal) < singular ? 0 : value / diagonal;
  }
  return result;
}

// A fitted model: a polynomial in the time -1 … 1 across the capture, plus harmonics of a tone.
struct Fit {
  std::vector<double> poly;  // by power
  std::vector<double> tones; // cosine and sine amplitude of each harmonic
  double omega = 0;          // rad per sample of the fundamental

  [[nodiscard]] double amplitude(std::size_t harmonic) const { return std::hypot(tones[2 * harmonic], tones[(2 * harmonic) + 1]); }
};

// The time of sample n, -1 … 1 across `count` samples.
double time_of(std::size_t index, std::size_t count) {
  double const half = static_cast<double>(count) / 2;
  return (static_cast<double>(index) - (static_cast<double>(count - 1) / 2)) / half;
}

// The columns of the model at one sample: the powers of its time, then cos and sin of each harmonic.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the sample, the capture and the model's size, in the order of fit()
void columns(std::size_t index, std::size_t count, double omega, std::size_t degree, std::size_t harmonics, double *out) {
  double const time = time_of(index, count);
  double power = 1;
  for(std::size_t at = 0; at <= degree; ++at) {
    *out++ = power;
    power *= time;
  }
  if(harmonics == 0) {
    return;
  }
  double const angle = omega * (static_cast<double>(index) - (static_cast<double>(count - 1) / 2));
  std::complex<double> const fundamental{std::cos(angle), std::sin(angle)};
  std::complex<double> turn = fundamental;
  for(std::size_t at = 0; at < harmonics; ++at) {
    *out++ = turn.real();
    *out++ = turn.imag();
    turn *= fundamental;
  }
}

// Least squares of the model on `values`. With `previous`, one more column moves its frequency by Gauss-Newton.
Fit fit(std::vector<double> const &values, double omega, std::size_t degree, std::size_t harmonics, Fit const *previous = nullptr) {
  std::size_t const count = values.size();
  std::size_t const linear = degree + 1 + (2 * harmonics);
  std::size_t const size = linear + (previous != nullptr ? 1 : 0);
  std::vector<double> matrix(size * size, 0.0);
  std::vector<double> right(size, 0.0);
  std::vector<double> row(size);
  for(std::size_t index = 0; index < count; ++index) {
    columns(index, count, omega, degree, harmonics, row.data());
    if(previous != nullptr) {
      double const time = time_of(index, count);
      row[linear] = time * ((previous->tones[1] * row[degree + 1]) - (previous->tones[0] * row[degree + 2]));
    }
    for(std::size_t first = 0; first < size; ++first) {
      for(std::size_t second = first; second < size; ++second) {
        matrix[(first * size) + second] += row[first] * row[second];
      }
      right[first] += row[first] * values[index];
    }
  }
  for(std::size_t first = 0; first < size; ++first) {
    for(std::size_t second = 0; second < first; ++second) {
      matrix[(first * size) + second] = matrix[(second * size) + first];
    }
  }
  auto const solution = solve(std::move(matrix), std::move(right));
  auto const first_tone = solution.begin() + static_cast<std::ptrdiff_t>(degree + 1);
  Fit result{.poly = {solution.begin(), first_tone}, .tones = {first_tone, first_tone + static_cast<std::ptrdiff_t>(2 * harmonics)}, .omega = omega};
  if(previous != nullptr) {
    result.omega += solution[linear] / (static_cast<double>(count) / 2);
  }
  return result;
}

// What is left of the values without the fit's polynomial (and, with `tones`, without its harmonics).
std::vector<double> without(std::vector<double> const &values, Fit const &model, bool tones) {
  std::size_t const degree = model.poly.size() - 1;
  std::size_t const harmonics = tones ? model.tones.size() / 2 : 0;
  std::vector<double> row(degree + 1 + (2 * harmonics));
  std::vector<double> result(values.size());
  for(std::size_t index = 0; index < values.size(); ++index) {
    columns(index, values.size(), model.omega, degree, harmonics, row.data());
    double value = values[index];
    for(std::size_t at = 0; at < row.size(); ++at) {
      value -= row[at] * (at <= degree ? model.poly[at] : model.tones[at - degree - 1]);
    }
    result[index] = value;
  }
  return result;
}

// The Hann-windowed spectrum of the values, zero padded to a power of two at least `factor` times as long.
struct Spectrum {
  std::vector<std::complex<double>> bins; // 0 … size / 2
  std::size_t size = 0;
  double window_sum = 0;
};

Spectrum spectrum_of(std::vector<double> const &values, std::size_t factor) {
  Spectrum out;
  out.size = 2;
  while(out.size < values.size() * factor) {
    out.size *= 2;
  }
  std::vector<double> windowed(out.size, 0.0);
  for(std::size_t index = 0; index < values.size(); ++index) {
    double const window = 0.5 - (0.5 * std::cos(two_pi * (static_cast<double>(index) + 0.5) / static_cast<double>(values.size())));
    windowed[index] = values[index] * window;
    out.window_sum += window;
  }
  out.bins.resize((out.size / 2) + 1);
  pocketfft::r2c<double>({out.size}, {sizeof(double)}, {sizeof(std::complex<double>)}, 0, pocketfft::FORWARD, windowed.data(), out.bins.data(), 1.0);
  return out;
}

// The strongest tone of the values: the fitted model and whether it stands out of the rest.
struct Tone {
  Fit model;
  bool found = false;
};

Tone strongest_tone(std::vector<double> const &values, std::size_t degree, double smallest) {
  Fit const trend = fit(values, 0, degree, 0);
  auto const found = spectrum_of(without(values, trend, false), 2);
  std::size_t peak = 1;
  double total = 0;
  for(std::size_t bin = 1; bin < found.bins.size(); ++bin) {
    total += std::norm(found.bins[bin]);
    peak = std::norm(found.bins[bin]) > std::norm(found.bins[peak]) ? bin : peak;
  }
  double const top = std::norm(found.bins[peak]);
  double offset = 0; // of the true peak from the bin, a parabola through the logarithms
  if(peak + 1 < found.bins.size() && top > 0) {
    double const below = std::log(std::norm(found.bins[peak - 1]) + 1e-300);
    double const above = std::log(std::norm(found.bins[peak + 1]) + 1e-300);
    double const curve = below - (2 * std::log(top)) + above;
    offset = curve < 0 ? std::clamp(0.5 * (below - above) / curve, -0.5, 0.5) : 0;
  }
  double const bin_omega = two_pi / static_cast<double>(found.size);
  Tone tone{.model = fit(values, (static_cast<double>(peak) + offset) * bin_omega, degree, 1)};
  for(int pass = 0; pass < 4; ++pass) {
    Fit const moved = fit(values, tone.model.omega, degree, 1, &tone.model);
    double const omega = std::clamp(moved.omega, tone.model.omega - bin_omega, tone.model.omega + bin_omega);
    tone.model = fit(values, std::clamp(omega, bin_omega / 4, std::numbers::pi), degree, 1);
  }
  double const mean = total / static_cast<double>(found.bins.size() - 1);
  tone.found = tone.model.amplitude(0) > smallest && top > tone_over_mean * mean;
  return tone;
}

// A second-order Butterworth run forward and backward, -3 dB at `corner`: no phase shift, so the peaks stay.
void butterworth(std::vector<double> &values, double corner, double rate, bool high) {
  double const two_passes = std::pow(std::numbers::sqrt2 - 1, 0.25); // one pass is -1.5 dB at the corner
  double const warped = std::tan(std::numbers::pi * std::min(corner / rate, 0.49)) * (high ? two_passes : 1 / two_passes);
  double const scale = 1 / (1 + (std::numbers::sqrt2 * warped) + (warped * warped));
  double const gain = high ? scale : warped * warped * scale;
  double const gain_middle = high ? -2 * gain : 2 * gain;
  double const back_one = 2 * ((warped * warped) - 1) * scale;
  double const back_two = (1 - (std::numbers::sqrt2 * warped) + (warped * warped)) * scale;
  // Both ends are extended by their point reflection, long enough for the filter to settle.
  std::size_t const pad = std::min(values.size() - 1, static_cast<std::size_t>(3 * rate / std::max(corner, 1e-9)));
  std::vector<double> line;
  line.reserve(values.size() + (2 * pad));
  for(std::size_t at = pad; at > 0; --at) {
    line.push_back((2 * values.front()) - values[at]);
  }
  line.insert(line.end(), values.begin(), values.end());
  for(std::size_t at = 1; at <= pad; ++at) {
    line.push_back((2 * values.back()) - values[values.size() - 1 - at]);
  }
  for(int pass = 0; pass < 2; ++pass) {
    // the state a constant input of the first value leaves
    double in_one = line.front();
    double in_two = in_one;
    double out_one = high ? 0 : in_one;
    double out_two = out_one;
    for(double &value : line) {
      double const out = (gain * value) + (gain_middle * in_one) + (gain * in_two) - (back_one * out_one) - (back_two * out_two);
      in_two = in_one;
      in_one = value;
      out_two = out_one;
      out_one = out;
      value = out;
    }
    std::ranges::reverse(line);
  }
  std::copy_n(line.begin() + static_cast<std::ptrdiff_t>(pad), values.size(), values.begin());
}

// The first-order low-pass of a de-emphasis with time constant `tau`, warmed up on the capture's start run backwards.
void deemphasize(std::vector<double> &values, double tau, double rate) {
  double const step = 1 - std::exp(-1 / (rate * tau));
  std::size_t const warm = std::min(values.size() - 1, static_cast<std::size_t>(8 * tau * rate));
  double state = values[warm];
  for(std::size_t at = warm; at > 0; --at) {
    state += step * ((2 * values.front()) - values[at] - state);
  }
  for(double &value : values) {
    state += step * (value - state);
    value = state;
  }
}

void add_warning(std::string &warning, std::string const &text) { warning += (warning.empty() ? "" : "; ") + text; }

std::optional<double> &number(Demodulated &out, std::string_view name) {
  return out.numbers[static_cast<std::size_t>(std::ranges::find(demod_result_ids, name) - demod_result_ids.begin())];
}

// The capture as the series to demodulate.
struct Series {
  std::vector<double> values;    // the envelope, the frequency in Hz or the unwrapped phase in rad
  std::vector<double> frequency; // in Hz; empty for AM
  double power = 0;              // the mean square of the amplitude
  bool flat = false;             // the envelope is nearly constant, as a carrier's is and noise's is not
  double mean_step = 0;          // rad per sample, weighted by the amplitudes: the mean frequency
};

Series series_of(std::span<std::complex<float> const> samples, double rate, Demod kind) {
  std::size_t const count = samples.size() - 1;
  Series out;
  out.values.resize(count);
  out.frequency.resize(kind == Demod::am ? 0 : count);
  double fourth = 0;
  std::complex<double> lag{};
  double unwrapped = std::arg(std::complex<double>{samples[0]});
  for(std::size_t index = 0; index < count; ++index) {
    std::complex<double> const sample{samples[index + 1]};
    std::complex<double> const step = sample * std::conj(std::complex<double>{samples[index]});
    double const squared = std::norm(sample);
    out.power += squared;
    fourth += squared * squared;
    lag += step;
    if(kind == Demod::am) {
      out.values[index] = std::sqrt(squared);
      continue;
    }
    double const turned = std::arg(step);
    unwrapped += turned;
    out.frequency[index] = turned * rate / two_pi;
    out.values[index] = kind == Demod::fm ? out.frequency[index] : unwrapped;
  }
  out.power /= static_cast<double>(count);
  fourth /= static_cast<double>(count);
  out.flat = out.power > 0 && fourth / (out.power * out.power) < flat_carrier;
  out.mean_step = std::arg(lag);
  return out;
}

// The degree of the carrier's polynomial in the series: its level; its offset and drift; the phase of these.
std::size_t degree_of(Demod kind) {
  switch(kind) {
  case Demod::fm:
    return 1;
  case Demod::pm:
    return 2;
  default:
    return 0;
  }
}

// The modulating tone of a series. Its rate is searched in the envelope or the frequency; PM then takes its numbers from
// the phase at that rate.
Tone modulation_of(Series const &series, double rate, Demod kind) {
  // The smallest modulating tone that is not rounding.
  constexpr double smallest_depth = 1e-4;     // of the amplitude
  constexpr double smallest_deviation = 1e-5; // of the rate
  constexpr double smallest_phase = 1e-3;     // rad
  if(kind == Demod::am) {
    return strongest_tone(series.values, 0, smallest_depth * std::sqrt(series.power));
  }
  if(kind == Demod::fm) {
    return strongest_tone(series.frequency, 1, smallest_deviation * rate);
  }
  Tone tone = strongest_tone(series.frequency, 1, smallest_phase * rate / two_pi * 4 / static_cast<double>(series.values.size()));
  tone.model = fit(series.values, tone.model.omega, degree_of(kind), 1);
  tone.found = tone.found && tone.model.amplitude(0) > smallest_phase;
  return tone;
}

// Runs the post-detection filters over the signal.
// @return where they have settled
std::span<double const> post_detection(std::vector<double> &signal, double rate, IqViewSpec const &spec) {
  double const deemphasis = spec.demod == Demod::fm ? spec.deemphasis : 0;
  if(spec.high_pass > 0) {
    butterworth(signal, spec.high_pass, rate, true);
  }
  if(spec.low_pass > 0) {
    butterworth(signal, spec.low_pass, rate, false);
  }
  if(deemphasis > 0) {
    deemphasize(signal, deemphasis, rate);
  }
  // One and a half periods of the lowest corner at both ends, 6 time constants of the de-emphasis at the start, together
  // at most half the capture.
  auto const settling = [&](double samples) { return std::min(signal.size() / 4, static_cast<std::size_t>(samples)); };
  double const lowest = spec.high_pass > 0 ? spec.high_pass : spec.low_pass;
  std::size_t const after = lowest > 0 ? settling(1.5 * rate / lowest) : 0;
  std::size_t const before = std::max(after, settling(6 * deemphasis * rate));
  return std::span<double const>{signal}.subspan(before, signal.size() - before - after);
}

// The peaks and the RMS of the settled signal.
void add_swing(Demodulated &out, std::span<double const> settled) {
  auto const [low, high] = std::ranges::minmax_element(settled);
  double squares = 0;
  for(double const value : settled) {
    squares += value * value;
  }
  number(out, "peak_pos") = *high;
  number(out, "peak_neg") = -*low;
  number(out, "half_peak") = (*high - *low) / 2;
  number(out, "rms") = std::sqrt(squares / static_cast<double>(settled.size()));
}

double energy(std::vector<double> const &values) {
  double sum = 0;
  for(double const value : values) {
    sum += value * value;
  }
  return sum;
}

// SINAD and THD of the settled signal about the tone's `omega`.
void add_distortion(Demodulated &out, std::vector<double> const &settled, double omega) {
  auto const harmonics = std::clamp(static_cast<std::size_t>(std::numbers::pi * 0.98 / omega), std::size_t{1}, max_harmonics);
  Fit const all = fit(settled, omega, 0, harmonics);
  if(all.amplitude(0) <= 0) {
    return;
  }
  double const total = energy(without(settled, Fit{.poly = all.poly, .tones = {}, .omega = 0}, false));
  double const rest = energy(without(settled, Fit{.poly = all.poly, .tones = {all.tones[0], all.tones[1]}, .omega = all.omega}, true));
  double distortion = 0;
  for(std::size_t harmonic = 1; harmonic < harmonics; ++harmonic) {
    distortion += all.amplitude(harmonic) * all.amplitude(harmonic);
  }
  number(out, "sinad") = 10 * std::log10(total / std::max(rest, total * lowest_power));
  number(out, "thd") = 100 * std::sqrt(distortion) / all.amplitude(0);
}

// The bandwidth a tone of `tone_hz` with this swing takes by Carson's rule.
double carson(Demod kind, double swing, double tone_hz) {
  switch(kind) {
  case Demod::fm:
    return 2 * (swing + tone_hz);
  case Demod::pm:
    return 2 * (swing + 1) * tone_hz;
  default:
    return 2 * tone_hz;
  }
}

// The carrier's distance from the filter's middle in Hz. AM's comes from the phase steps, so its modulation does not
// touch it.
double carrier_error(Series const &series, Fit const &trend, double rate, Demod kind) {
  switch(kind) {
  case Demod::fm:
    return trend.poly[0];
  case Demod::pm:
    return trend.poly[1] / (static_cast<double>(series.values.size()) / 2) * rate / two_pi;
  default:
    return series.mean_step * rate / two_pi;
  }
}

// The spectrum of the settled signal, up to where it has content: the channel filter's width, or 4 times the low-pass.
void add_spectrum(Demodulated &out, std::vector<double> const &settled, double rate, double widest) {
  auto const audio = spectrum_of(settled, 1);
  auto const shown = static_cast<std::size_t>(std::ceil(std::min(widest, rate / 2) / rate * static_cast<double>(audio.size))) + 1;
  out.spectrum_step = rate / static_cast<double>(audio.size);
  out.spectrum.resize(std::min(shown, audio.bins.size()));
  for(std::size_t bin = 0; bin < out.spectrum.size(); ++bin) {
    double const sides = bin == 0 || bin + 1 == audio.bins.size() ? 1 : 2;
    out.spectrum[bin] = static_cast<float>(20 * std::log10(std::max(sides * std::abs(audio.bins[bin]) / audio.window_sum, lowest_line)));
  }
}

} // namespace

Demodulated demodulate(std::span<std::complex<float> const> samples, double rate, IqViewSpec const &spec, double bandwidth, bool volts) {
  Demodulated out;
  Series const series = series_of(samples, rate, spec.demod);
  Tone const tone = modulation_of(series, rate, spec.demod);
  double const tone_hz = tone.model.omega * rate / two_pi;
  bool const short_capture = tone.found && tone_hz * static_cast<double>(series.values.size()) / rate < 0.99 * min_periods;
  bool const carrier = series.power > 0 && (tone.found || series.flat);

  Fit const trend = tone.found ? tone.model : fit(series.values, 0, degree_of(spec.demod), 0);
  double const level = spec.demod == Demod::am ? trend.poly[0] : std::sqrt(series.power);
  number(out, "carrier_power") = (20 * std::log10(std::max(level, lowest_power))) + (volts ? 10 : 0);
  std::vector<double> signal = without(series.values, trend, false);
  if(spec.demod == Demod::am) {
    double const scale = level > 0 ? 100 / level : 0;
    std::ranges::transform(signal, signal.begin(), [scale](double value) { return value * scale; });
  }
  auto const kept = post_detection(signal, rate, spec);
  std::vector<double> const settled{kept.begin(), kept.end()};

  if(!carrier) {
    add_warning(out.warning, "no carrier");
  } else if(short_capture) {
    add_warning(out.warning, "the capture is shorter than two periods of the modulation");
  }
  if(carrier && (spec.demod == Demod::am || !short_capture)) {
    number(out, "carrier_error") = carrier_error(series, trend, rate, spec.demod);
  }
  if(carrier && !short_capture) {
    add_swing(out, settled);
    if(tone.found) {
      number(out, "rate") = tone_hz;
      add_distortion(out, settled, tone.model.omega);
      // On the fitted tone, before the post-detection filters.
      if(double const needed = carson(spec.demod, tone.model.amplitude(0), tone_hz); needed > bandwidth) {
        add_warning(out.warning, std::format("the filter is narrower than the signal needs (Carson: {:.3g} kHz)", needed / 1000));
      }
    }
  }

  out.signal.assign(signal.begin(), signal.end());
  add_spectrum(out, settled, rate, spec.low_pass > 0 ? std::min(bandwidth, 4 * spec.low_pass) : bandwidth);
  return out;
}

} // namespace rfbench::measure
