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
#include <vector>

#include "pocketfft_hdronly.h"

#include "iq_demod.hpp"

namespace rfbench::measure {
namespace {

constexpr double two_pi = 2 * std::numbers::pi;
constexpr double min_periods = 2;
constexpr std::size_t max_harmonics = 10;
constexpr double tone_over_mean = 50; // a spectral peak this far above the mean bin (in power) is a tone
constexpr double flat_carrier = 1.5;  // E|z|^4 / (E|z|^2)^2 of a constant envelope: 1, of noise: 2

// The least-squares solution of the normal equations `matrix` x = `right` (row major); Gauss with partial pivoting.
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
    if(std::abs(diagonal) < 1e-12) {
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
    result[row] = std::abs(diagonal) < 1e-12 ? 0 : value / diagonal;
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

// The columns of the model at one sample: the powers of t, then cos and sin of each harmonic.
void columns(std::size_t index, std::size_t count, double omega, std::size_t degree, std::size_t harmonics, double *out) {
  double const t = time_of(index, count);
  double power = 1;
  for(std::size_t at = 0; at <= degree; ++at) {
    *out++ = power;
    power *= t;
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
      double const t = time_of(index, count);
      row[linear] = t * ((previous->tones[1] * row[degree + 1]) - (previous->tones[0] * row[degree + 2]));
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
    Fit moved = fit(values, tone.model.omega, degree, 1, &tone.model);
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
  double const b0 = high ? scale : warped * warped * scale;
  double const b1 = high ? -2 * b0 : 2 * b0;
  double const a1 = 2 * ((warped * warped) - 1) * scale;
  double const a2 = (1 - (std::numbers::sqrt2 * warped) + (warped * warped)) * scale;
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
    double x1 = line.front();
    double x2 = x1;
    double y1 = high ? 0 : x1;
    double y2 = y1;
    for(double &value : line) {
      double const out = (b0 * value) + (b1 * x1) + (b0 * x2) - (a1 * y1) - (a2 * y2);
      x2 = x1;
      x1 = value;
      y2 = y1;
      y1 = out;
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

} // namespace

Demodulated demodulate(std::span<std::complex<float> const> samples, double rate, IqViewSpec const &spec, double bandwidth, bool volts) {
  Demodulated out;
  std::size_t const count = samples.size() - 1;
  auto const number = [&out](std::string_view id) -> std::optional<double> & {
    return out.numbers[static_cast<std::size_t>(std::ranges::find(demod_result_ids, id) - demod_result_ids.begin())];
  };
  bool const am = spec.demod == Demod::am;
  bool const fm = spec.demod == Demod::fm;

  // The series to demodulate: the envelope, the frequency in Hz or the unwrapped phase in rad.
  std::vector<double> series(count);
  std::vector<double> frequency(am ? 0 : count);
  double power = 0;
  double fourth = 0;
  std::complex<double> lag{}; // the sum of the steps, weighted by the amplitudes: the mean frequency
  double unwrapped = std::arg(std::complex<double>{samples[0]});
  for(std::size_t index = 0; index < count; ++index) {
    std::complex<double> const sample{samples[index + 1]};
    std::complex<double> const step = sample * std::conj(std::complex<double>{samples[index]});
    double const squared = std::norm(sample);
    power += squared;
    fourth += squared * squared;
    lag += step;
    if(am) {
      series[index] = std::sqrt(squared);
      continue;
    }
    double const turned = std::arg(step);
    unwrapped += turned;
    frequency[index] = turned * rate / two_pi;
    series[index] = fm ? frequency[index] : unwrapped;
  }
  power /= static_cast<double>(count);
  fourth /= static_cast<double>(count);
  double const dbm = volts ? 10 : 0;

  std::size_t const degree = am ? 0 : fm ? 1 : 2; // of the carrier: its level, offset and drift
  // The smallest modulating tone that is not rounding: 0.01 % of AM depth, 0.001 rad, 1e-5 of the rate.
  double const smallest = am ? 1e-4 * std::sqrt(power) : fm ? 1e-5 * rate : 1e-3;
  // The rate is searched in the envelope or the frequency; PM then takes its numbers from the phase at that rate.
  Tone tone = strongest_tone(am ? series : frequency, am ? 0 : 1,
                             spec.demod == Demod::pm ? smallest * rate / two_pi * 4 / static_cast<double>(count) : smallest);
  if(spec.demod == Demod::pm) {
    tone.model = fit(series, tone.model.omega, degree, 1);
    tone.found = tone.found && tone.model.amplitude(0) > smallest;
  }
  double const tone_hz = tone.model.omega * rate / two_pi;
  bool const short_capture = tone.found && tone_hz * static_cast<double>(count) / rate < 0.99 * min_periods;
  bool const rated = tone.found && !short_capture;
  bool const carrier = power > 0 && (tone.found || fourth / (power * power) < flat_carrier);

  Fit const trend = tone.found ? tone.model : fit(series, 0, degree, 0);
  double const level = am ? trend.poly[0] : std::sqrt(power);
  number("carrier_power") = (20 * std::log10(std::max(level, 1e-15))) + dbm;
  std::vector<double> signal = without(series, trend, false);
  if(am) {
    double const scale = level > 0 ? 100 / level : 0;
    std::ranges::transform(signal, signal.begin(), [scale](double value) { return value * scale; });
  }
  if(spec.high_pass > 0) {
    butterworth(signal, spec.high_pass, rate, true);
  }
  if(spec.low_pass > 0) {
    butterworth(signal, spec.low_pass, rate, false);
  }
  if(fm && spec.deemphasis > 0) {
    deemphasize(signal, spec.deemphasis, rate);
  }

  // The numbers and the spectrum leave out where the post-detection filters settle: one and a half periods of the lowest corner at
  // both ends, 6 time constants of the de-emphasis at the start, together at most half the capture.
  auto const settling = [&](double samples) { return std::min(count / 4, static_cast<std::size_t>(samples)); };
  double const lowest = spec.high_pass > 0 ? spec.high_pass : spec.low_pass;
  std::size_t const after = lowest > 0 ? settling(1.5 * rate / lowest) : 0;
  std::size_t const before = std::max(after, fm ? settling(6 * spec.deemphasis * rate) : 0);
  std::vector<double> const settled(signal.begin() + static_cast<std::ptrdiff_t>(before), signal.end() - static_cast<std::ptrdiff_t>(after));

  if(!carrier) {
    add_warning(out.warning, "no carrier");
  } else if(short_capture) {
    add_warning(out.warning, "the capture is shorter than two periods of the modulation");
  }
  if(carrier) {
    // AM's frequency is the carrier's own, so its amplitude modulation does not touch it.
    if(am) {
      number("carrier_error") = std::arg(lag) * rate / two_pi;
    } else if(!short_capture) {
      number("carrier_error") = fm ? trend.poly[0] : trend.poly[1] / (static_cast<double>(count) / 2) * rate / two_pi;
    }
  }
  if(carrier && !short_capture) {
    auto const [low, high] = std::ranges::minmax_element(settled);
    double squares = 0;
    for(double const value : settled) {
      squares += value * value;
    }
    number("peak_pos") = *high;
    number("peak_neg") = -*low;
    number("half_peak") = (*high - *low) / 2;
    number("rms") = std::sqrt(squares / static_cast<double>(settled.size()));
  }
  if(carrier && rated) {
    number("rate") = tone_hz;
    auto const harmonics = std::clamp(static_cast<std::size_t>(std::numbers::pi * 0.98 / tone.model.omega), std::size_t{1}, max_harmonics);
    Fit const all = fit(settled, tone.model.omega, 0, harmonics);
    Fit const first{.poly = all.poly, .tones = {all.tones[0], all.tones[1]}, .omega = all.omega};
    double total = 0;
    double rest = 0;
    for(double const value : without(settled, Fit{.poly = all.poly, .tones = {}, .omega = 0}, false)) {
      total += value * value;
    }
    for(double const value : without(settled, first, true)) {
      rest += value * value;
    }
    double distortion = 0;
    for(std::size_t harmonic = 1; harmonic < harmonics; ++harmonic) {
      distortion += all.amplitude(harmonic) * all.amplitude(harmonic);
    }
    if(all.amplitude(0) > 0) {
      number("sinad") = 10 * std::log10(total / std::max(rest, total * 1e-15));
      number("thd") = 100 * std::sqrt(distortion) / all.amplitude(0);
    }
    // Carson's rule on the fitted tone, before the post-detection filters.
    double const swing = tone.model.amplitude(0);
    double const needed = am ? 2 * tone_hz : fm ? 2 * (swing + tone_hz) : 2 * (swing + 1) * tone_hz;
    if(needed > bandwidth) {
      add_warning(out.warning, std::format("the filter is narrower than the signal needs (Carson: {:.3g} kHz)", needed / 1000));
    }
  }

  out.signal.assign(signal.begin(), signal.end());
  auto const audio = spectrum_of(settled, 1);
  // Up to where the demodulated signal has content: the channel filter's width, or 4 times the low-pass.
  double const widest = spec.low_pass > 0 ? std::min(bandwidth, 4 * spec.low_pass) : bandwidth;
  auto const shown = static_cast<std::size_t>(std::ceil(std::min(widest, rate / 2) / rate * static_cast<double>(audio.size))) + 1;
  out.spectrum_step = rate / static_cast<double>(audio.size);
  out.spectrum.resize(std::min(shown, audio.bins.size()));
  for(std::size_t bin = 0; bin < out.spectrum.size(); ++bin) {
    double const sides = bin == 0 || bin + 1 == audio.bins.size() ? 1 : 2;
    out.spectrum[bin] = static_cast<float>(20 * std::log10(std::max(sides * std::abs(audio.bins[bin]) / audio.window_sum, 1e-12)));
  }
  return out;
}

} // namespace rfbench::measure
