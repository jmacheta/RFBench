// The measurements: the ten kinds the server computes from the processed frame's first channel, and the layer-2
// settings check.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <numeric>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

// The bounds of the settings the protocol carries.
constexpr std::size_t max_adjacent = 4;
constexpr std::uint32_t min_harmonics = 2;
constexpr std::uint32_t max_harmonics = 10;
constexpr std::uint32_t min_peaks = 1;
constexpr std::uint32_t max_peaks = 100;

// The measurement ids.
constexpr std::array<std::string_view, 11> measurement_ids{"channel_power", "aclr",      "obw",      "cnr",
                                                           "harmonics",     "toi",       "peak_table", "burst",
                                                           "gate",          "am",        "cable_loss"};

// The caveat a burst result carries when its rise or fall is faster than about 1/RBW.
constexpr std::string_view zero_span_caveat =
    "the envelope is the level filtered by the RBW and read by the channel's detector;"
    " rise and fall faster than about 1/RBW are not resolved";

// One channel prepared for the measurements: the x of every point, its level in the unit's dB scale and its linear
// power, with the frame's x extent. A point without a value has level -inf, which wins no search, and power NaN.
struct Prepared {
  Scale scale = Scale::plain;
  std::vector<double> x;
  std::vector<double> level;
  std::vector<double> power;
  double x_min = 0;
  double x_max = 0;
};

// The power summed over the points of a band, and how many points the band held.
struct Band {
  double power = 0;
  std::size_t count = 0;
};

/**
 * The power of the points whose x lies between the two edges, a channel window or an adjacent band.
 *
 * @param prepared the prepared channel
 * @param edge_low the band's low edge, in the frame's x unit
 * @param edge_high the band's high edge
 *
 * @return the summed linear power and the point count
 */
Band band_of(Prepared const &prepared, double edge_low, double edge_high) {
  Band band;
  for (auto [index, frequency] : enumerate(prepared.x)) {
    if (frequency < edge_low || frequency > edge_high) {
      continue;
    }
    band.power += prepared.power[static_cast<std::size_t>(index)];
    ++band.count;
  }
  return band;
}

/**
 * The index of the highest point of the channel, the first of a plateau.
 *
 * @param prepared the prepared channel
 *
 * @return the point's index
 */
std::size_t highest_of(Prepared const &prepared) {
  auto const best = std::ranges::max_element(prepared.level);
  return static_cast<std::size_t>(best - prepared.level.begin());
}

/**
 * Whether an expected frequency lies inside the frame's x extent.
 *
 * @param prepared the prepared channel
 * @param expected the frequency, in the frame's x unit
 *
 * @return true when it lies between the first and the last x
 */
bool in_span(Prepared const &prepared, double expected) {
  return expected >= prepared.x_min && expected <= prepared.x_max;
}

/**
 * Whether a point has no value.
 *
 * @param prepared the prepared channel
 * @param point the point's index
 *
 * @return true for a point without a value
 */
bool gap_at(Prepared const &prepared, std::size_t point) {
  return std::isnan(prepared.power[point]);
}

/**
 * The index of the highest point within ±window of an expected frequency, or the point nearest it when the window
 * holds none.
 *
 * @param prepared the prepared channel
 * @param expected the frequency, in the frame's x unit
 * @param window the search half-width, in the frame's x unit
 *
 * @return the point's index, or nullopt when no point there has a value
 */
std::optional<std::size_t> search_at(Prepared const &prepared, double expected, double window) {
  std::optional<std::size_t> best;
  for (auto [index, frequency] : enumerate(prepared.x)) {
    auto const point = static_cast<std::size_t>(index);
    if (std::abs(frequency - expected) > window || gap_at(prepared, point)) {
      continue;
    }
    if (!best.has_value() || prepared.level[point] > prepared.level[best.value()]) {
      best = point;
    }
  }
  if (best.has_value()) {
    return best;
  }
  auto const nearest = std::ranges::min_element(prepared.x, {}, [expected](double value) { return std::abs(value - expected); });
  auto const point = static_cast<std::size_t>(nearest - prepared.x.begin());
  return gap_at(prepared, point) ? std::nullopt : std::optional<std::size_t>{point};
}

/**
 * The x where the level falls to a threshold between a point above it and the next point outward, interpolated
 * linearly — the crossing of the N dB down markers.
 *
 * @param prepared the prepared channel
 * @param above the point above the threshold (or at it)
 * @param below the neighbouring point at or below it
 * @param threshold the level, in the unit's dB scale
 *
 * @return the x of the crossing
 */
double crossing(Prepared const &prepared, std::size_t above, std::size_t below, double threshold) {
  double const high = prepared.level[above];
  double const low = prepared.level[below];
  if (!(high > threshold) || high == low) {
    return prepared.x[above];
  }
  return prepared.x[above] + ((high - threshold) / (high - low) * (prepared.x[below] - prepared.x[above]));
}

/**
 * The x where the linear power reaches `target` between two adjacent points, interpolated linearly — the 10 % and 90 %
 * points of a burst's rise and fall.
 *
 * @param prepared the prepared channel
 * @param i_below the point whose power is below the target
 * @param i_above the neighbouring point whose power is at or above the target
 * @param target the linear power to reach
 *
 * @return the x of the crossing
 */
double power_crossing(Prepared const &prepared, std::size_t i_below, std::size_t i_above, double target) {
  double const below = prepared.power[i_below];
  double const above = prepared.power[i_above];
  if (above == below) {
    return prepared.x[i_above];
  }
  double const fraction = (target - below) / (above - below);
  return prepared.x[i_below] + (fraction * (prepared.x[i_above] - prepared.x[i_below]));
}

/**
 * Whether a point without a value lies in a window the measurement reads. The searches of harmonics, TOI and the peak
 * table read none: they pass over such points.
 *
 * @param prepared the prepared channel
 * @param spec the measurement
 *
 * @return true when the measurement cannot be taken
 */
bool reads_gap(Prepared const &prepared, MeasurementSpec const &spec) {
  if (spec.id == "harmonics" || spec.id == "toi" || spec.id == "peak_table") {
    return false;
  }
  auto const within = [&prepared](double low, double high) {
    return std::ranges::any_of(iota(std::size_t{0}, prepared.x.size()), [&](std::size_t point) {
      return prepared.x[point] >= low && prepared.x[point] <= high && gap_at(prepared, point);
    });
  };
  // A window of a centre and a width.
  auto const around = [&within](double centre, double width) { return within(centre - (width / 2), centre + (width / 2)); };
  double const centre = (spec.start + spec.stop) / 2;
  if (spec.id == "channel_power") {
    return within(spec.start, spec.stop);
  }
  if (spec.id == "aclr") {
    return within(spec.start, spec.stop) || std::ranges::any_of(spec.adjacent, [&](auto const &band) {
             return around(centre - band.offset, band.bandwidth) || around(centre + band.offset, band.bandwidth);
           });
  }
  if (spec.id == "cnr") {
    return within(spec.start, spec.stop) || around(centre + spec.noise_offset, spec.noise_bandwidth);
  }
  if (spec.id == "gate") {
    return within(spec.gate_start.value_or(prepared.x_min), spec.gate_stop.value_or(prepared.x_max));
  }
  return within(prepared.x_min, prepared.x_max); // OBW, burst and AM read the whole frame
}

/**
 * What a transducer chain can rule out: a power in 50 ohm of a field strength and a window holding a point without a
 * value are refused, the searches that pass over such points say so.
 *
 * @param out the result the warning goes to
 * @param unit the channel's unit
 * @param prepared the prepared channel
 * @param spec the measurement
 *
 * @return true when the measurement is refused
 */
bool refused_for_chain(MeasurementResult &out, std::string const &unit, Prepared const &prepared,
                       MeasurementSpec const &spec) {
  if (unit == "dBµV/m" && (spec.id == "channel_power" || spec.id == "aclr" || spec.id == "cnr" || spec.id == "toi" ||
                           spec.id == "gate")) {
    out.warnings.emplace_back("a power in 50 ohm is not defined for a field strength in dBµV/m");
    return true;
  }
  if (reads_gap(prepared, spec)) {
    out.warnings.emplace_back("the trace has points without a value");
    return true;
  }
  if ((spec.id == "harmonics" || spec.id == "toi" || spec.id == "peak_table") &&
      std::ranges::any_of(prepared.power, [](double power) { return std::isnan(power); })) {
    out.warnings.emplace_back("points without a value are skipped");
  }
  return false;
}

/**
 * The channel power: the power of the window's points and the density per Hz.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 * @param spec the measurement
 */
void run_channel_power(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec) {
  Band const band = band_of(prepared, spec.start, spec.stop);
  if (band.count == 0) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  out.value = from_power(band.power, prepared.scale);
  if (spec.stop > spec.start) {
    out.density = (10.0 * std::log10(band.power)) - (10.0 * std::log10(spec.stop - spec.start));
  }
}

/**
 * The ACLR: the main channel's power and the power and ratio of every adjacent channel's two sides.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 * @param spec the measurement
 */
void run_aclr(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec) {
  Band const main = band_of(prepared, spec.start, spec.stop);
  if (main.count == 0) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  out.value = from_power(main.power, prepared.scale);
  double const centre = (spec.start + spec.stop) / 2;
  for (auto const &band_spec : spec.adjacent) {
    AclrBandResult entry{.offset = band_spec.offset, .bandwidth = band_spec.bandwidth};
    Band const lower = band_of(prepared, centre - band_spec.offset - (band_spec.bandwidth / 2),
                               centre - band_spec.offset + (band_spec.bandwidth / 2));
    Band const upper = band_of(prepared, centre + band_spec.offset - (band_spec.bandwidth / 2),
                               centre + band_spec.offset + (band_spec.bandwidth / 2));
    if (lower.count == 0 || upper.count == 0) {
      out.warnings.emplace_back(std::format("the adjacent channel at offset {} holds no points", band_spec.offset));
    }
    if (lower.count > 0) {
      entry.lower_power = from_power(lower.power, prepared.scale);
      entry.lower_ratio = 10.0 * std::log10(lower.power / main.power);
    }
    if (upper.count > 0) {
      entry.upper_power = from_power(upper.power, prepared.scale);
      entry.upper_ratio = 10.0 * std::log10(upper.power / main.power);
    }
    out.adjacent.push_back(entry); // trivially copyable, no move
  }
}

/**
 * The OBW of the whole frame: the x % power edges from the two running sums, or the x dB down edges interpolated from
 * the highest point.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 * @param spec the measurement
 */
void run_obw(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec) {
  std::optional<double> lower;
  std::optional<double> upper;
  if (spec.mode == "db_down") {
    std::size_t const peak = highest_of(prepared);
    double const threshold = prepared.level[peak] - spec.db_down;
    for (std::size_t index = peak; index-- > 0;) {
      if (prepared.level[index] <= threshold) {
        lower = crossing(prepared, index + 1, index, threshold);
        break;
      }
    }
    for (std::size_t index = peak; index + 1 < prepared.level.size(); ++index) {
      if (prepared.level[index + 1] <= threshold) {
        upper = crossing(prepared, index, index + 1, threshold);
        break;
      }
    }
    if (!lower.has_value()) {
      out.warnings.emplace_back(std::format("the level does not fall {} dB on the lower side", spec.db_down));
    }
    if (!upper.has_value()) {
      out.warnings.emplace_back(std::format("the level does not fall {} dB on the upper side", spec.db_down));
    }
  } else {
    double const total = std::ranges::fold_left(prepared.power, 0.0, std::plus<>());
    double const share = (100.0 - spec.percent) / 200.0 * total;
    double running = 0;
    for (auto [index, power] : enumerate(prepared.power)) {
      running += power;
      if (running >= share) {
        lower = prepared.x[static_cast<std::size_t>(index)];
        break;
      }
    }
    running = 0;
    for (auto [index, power] : enumerate(prepared.power | std::views::reverse)) {
      running += power;
      if (running >= share) {
        upper = prepared.x[prepared.power.size() - 1 - static_cast<std::size_t>(index)];
        break;
      }
    }
  }
  if (!lower.has_value() || !upper.has_value()) {
    return;
  }
  out.value = upper.value() - lower.value();
  out.lower = lower;
  out.upper = upper;
  out.centre = (lower.value() + upper.value()) / 2;
  out.offset = out.centre.value() - ((prepared.x_min + prepared.x_max) / 2);
}

/**
 * The CNR: the carrier power, the noise band's power and density, and C/N and C/N0 in dB.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 * @param prov the frame's provenance inputs
 * @param mode the layer-2 trace mode of the trace whose channel is read
 * @param spec the measurement
 * @param rbw the frame's RBW in Hz, already checked to be present
 */
void run_cnr(MeasurementResult &out, Prepared const &prepared, Provenance const &prov, TraceMode mode,
             MeasurementSpec const &spec, double rbw) {
  out.unit = "dB";
  Band const carrier = band_of(prepared, spec.start, spec.stop);
  if (carrier.count == 0) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  double const noise_centre = ((spec.start + spec.stop) / 2) + spec.noise_offset;
  Band const noise = band_of(prepared, noise_centre - (spec.noise_bandwidth / 2), noise_centre + (spec.noise_bandwidth / 2));
  if (noise.count == 0) {
    out.warnings.emplace_back("the noise band holds no points");
    return;
  }
  out.carrier = from_power(carrier.power, prepared.scale);
  out.noise = from_power(noise.power, prepared.scale);
  auto const correction = noise_correction(prov, mode, out.warnings);
  if (!correction.has_value()) {
    return;
  }
  double enbw = 1;
  if (prov.enbw_ratio.has_value()) {
    enbw = prov.enbw_ratio.value();
  } else {
    out.warnings.emplace_back("no ENBW ratio, using 1");
  }
  double const density = (10.0 * std::log10(noise.power / static_cast<double>(noise.count))) -
                         (10.0 * std::log10(rbw * enbw)) + correction.value();
  out.density = density;
  if (spec.stop <= spec.start) {
    out.warnings.emplace_back("the carrier window holds no bandwidth");
    return;
  }
  out.cn0 = (10.0 * std::log10(carrier.power)) - density;
  out.value = out.cn0.value() - (10.0 * std::log10(spec.stop - spec.start));
}

/**
 * The harmonics and THD: the fundamental by peak search or as given, every harmonic searched at n · f0, and the THD of
 * the harmonics in the span.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 * @param spec the measurement
 */
void run_harmonics(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec) {
  std::size_t fundamental_at = 0;
  double fundamental = 0;
  if (spec.fundamental.has_value()) {
    fundamental = spec.fundamental.value();
    if (!in_span(prepared, fundamental)) {
      out.fundamental_x = fundamental;
      out.warnings.emplace_back("the fundamental is outside span");
      return;
    }
    auto const found = search_at(prepared, fundamental, spec.window);
    if (!found.has_value()) {
      out.fundamental_x = fundamental;
      out.warnings.emplace_back("the trace has no value at the fundamental");
      return;
    }
    fundamental_at = found.value();
  } else {
    fundamental_at = highest_of(prepared);
    if (gap_at(prepared, fundamental_at)) {
      out.warnings.emplace_back("the trace has no value at the fundamental");
      return;
    }
    fundamental = prepared.x[fundamental_at];
  }
  out.fundamental_x = fundamental;
  out.value = from_db(prepared.level[fundamental_at], prepared.scale);
  double const fundamental_level = prepared.level[fundamental_at];
  double thd_power = 0;
  bool any = false;
  for (std::uint32_t n = min_harmonics; n <= spec.count; ++n) {
    double const expected = static_cast<double>(n) * fundamental;
    HarmonicResult entry{.n = n};
    if (!in_span(prepared, expected)) {
      entry.reason = "outside span";
      out.harmonics.push_back(std::move(entry));
      continue;
    }
    auto const found = search_at(prepared, expected, spec.window);
    if (!found.has_value()) {
      entry.reason = "no value";
      out.harmonics.push_back(std::move(entry));
      continue;
    }
    std::size_t const point = found.value();
    entry.x = prepared.x[point];
    entry.level = prepared.level[point] - fundamental_level;
    thd_power += std::pow(10.0, entry.level.value() / 10.0);
    any = true;
    out.harmonics.push_back(std::move(entry));
  }
  if (!any) {
    out.warnings.emplace_back("no harmonics in the span");
    return;
  }
  out.thd_percent = 100.0 * std::sqrt(thd_power);
  out.thd_db = 10.0 * std::log10(thd_power);
}

/**
 * One IM3 product of the TOI and its side's third-order intercept.
 *
 * @param side the result's side to fill
 * @param prepared the prepared channel
 * @param spec the measurement
 * @param expected the product's frequency, in the frame's x unit
 * @param tone_level the tone on that side's level, in the unit's dB scale
 */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the two doubles read in that order at both call sites
void run_toi_side(ToiSide &side, Prepared const &prepared, MeasurementSpec const &spec, double expected,
                  double tone_level) {
  if (!in_span(prepared, expected)) {
    side.reason = "outside span";
    return;
  }
  auto const found = search_at(prepared, expected, spec.window);
  if (!found.has_value()) {
    side.reason = "no value";
    return;
  }
  std::size_t const point = found.value();
  side.x = prepared.x[point];
  side.power = from_db(prepared.level[point], prepared.scale);
  side.toi = from_db(tone_level + ((tone_level - prepared.level[point]) / 2), prepared.scale);
}

/**
 * The TOI: the two tones — given or the two highest peaks — the IM3 products at 2f1 − f2 and 2f2 − f1 and the TOI per
 * side and their mean.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 * @param spec the measurement
 */
void run_toi(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec) {
  // One tone: its x and its level in the unit's dB scale.
  struct Tone {
    double x = 0;
    double level = 0;
  };
  std::array<Tone, 2> tones;
  if (spec.tone1.has_value() && spec.tone2.has_value()) {
    std::array<double, 2> const given{spec.tone1.value(), spec.tone2.value()};
    for (auto [position, frequency] : enumerate(given)) {
      if (!in_span(prepared, frequency)) {
        out.warnings.emplace_back(std::format("the tone at {} is outside span", frequency));
        return;
      }
      auto const found = search_at(prepared, frequency, spec.window);
      if (!found.has_value()) {
        out.warnings.emplace_back(std::format("the trace has no value at the tone at {}", frequency));
        return;
      }
      std::size_t const point = found.value();
      tones[static_cast<std::size_t>(position)] = Tone{.x = prepared.x[point], .level = prepared.level[point]};
    }
  } else {
    auto const found = peaks_of(prepared.level);
    if (found.size() < 2) {
      out.warnings.emplace_back("fewer than two peaks");
      return;
    }
    std::array<Peak, 2> const top{found[0], found[1]};
    for (auto [position, peak] : enumerate(top)) {
      tones[static_cast<std::size_t>(position)] =
          Tone{.x = prepared.x[(peak.first + peak.last) / 2], .level = peak.level};
    }
  }
  out.tone1_x = tones[0].x;
  out.tone1_power = from_db(tones[0].level, prepared.scale);
  out.tone2_x = tones[1].x;
  out.tone2_power = from_db(tones[1].level, prepared.scale);
  Tone const &low = tones[0].x <= tones[1].x ? tones[0] : tones[1];
  Tone const &high = tones[0].x <= tones[1].x ? tones[1] : tones[0];
  run_toi_side(out.im3_lower, prepared, spec, (2 * low.x) - high.x, low.level);
  run_toi_side(out.im3_upper, prepared, spec, (2 * high.x) - low.x, high.level);
  std::vector<double> sides;
  for (ToiSide const *side : {&out.im3_lower, &out.im3_upper}) {
    if (side->toi.has_value()) {
      sides.push_back(side->toi.value());
    }
  }
  if (sides.empty()) {
    bool const outside = out.im3_lower.reason == "outside span" && out.im3_upper.reason == "outside span";
    out.warnings.emplace_back(outside ? "both IM3 products are outside span" : "both IM3 products have no value");
    return;
  }
  out.value = std::ranges::fold_left(sides, 0.0, std::plus<>()) / static_cast<double>(sides.size());
}

/**
 * The peak table: the local maxima that stand out by the excursion and reach the threshold, the first `peaks` of them,
 * highest first.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 * @param spec the measurement
 * @param excursion the stream's peak excursion, dB
 */
void run_peak_table(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec, double excursion) {
  double const threshold_db =
      spec.threshold.has_value() ? to_db(spec.threshold.value(), prepared.scale) : -std::numeric_limits<double>::infinity();
  for (Peak const &peak : peaks_of(prepared.level)) {
    if (!stands_out(prepared.level, peak, excursion) || peak.level < threshold_db) {
      continue;
    }
    out.peaks.push_back(PeakEntry{.x = prepared.x[(peak.first + peak.last) / 2], .y = from_db(peak.level, prepared.scale)});
    if (out.peaks.size() >= spec.peaks) {
      break;
    }
  }
  if (out.peaks.empty()) {
    out.warnings.emplace_back("no peaks above the threshold");
    return;
  }
  out.value = out.peaks.front().y;
}

/**
 * The rise's 10 % point: interpolated between the last point below `t10` and the first at or above it, scanning down
 * from `first` within the gap before the burst and up otherwise, never reaching an earlier burst.
 *
 * @param prepared the prepared channel
 * @param first the first on-point's index
 * @param gap_start the first index of the gap before the burst
 * @param last the last on-point's index
 * @param t10 the 10 % point in linear power
 *
 * @return the crossing's x, or nullopt when the rise holds no point below `t10`
 */
std::optional<double> rise_ten_x(Prepared const &prepared, std::size_t first, std::size_t gap_start, std::size_t last, double t10) {
  if (prepared.power[first] < t10) {
    for (std::size_t i = first + 1; i <= last; ++i) {
      if (prepared.power[i] >= t10) {
        return power_crossing(prepared, i - 1, i, t10);
      }
    }
    return std::nullopt;
  }
  for (std::size_t j = first; j-- > gap_start;) {
    if (prepared.power[j] < t10) {
      return power_crossing(prepared, j, j + 1, t10);
    }
  }
  return std::nullopt;
}

/**
 * The rise's 90 % point: the first point at or above `t90` and the crossing before it, scanning up from `first`.
 *
 * @param prepared the prepared channel
 * @param first the first on-point's index
 * @param last the last on-point's index
 * @param t90 the 90 % point in linear power
 *
 * @return the crossing's x, or nullopt when the rise holds no point at or above `t90`
 */
std::optional<double> rise_ninety_x(Prepared const &prepared, std::size_t first, std::size_t last, double t90) {
  for (std::size_t j = first; j <= last; ++j) {
    if (prepared.power[j] >= t90) {
      return j > 0 ? std::optional<double>{power_crossing(prepared, j - 1, j, t90)} : std::nullopt;
    }
  }
  return std::nullopt;
}

/**
 * The first burst's rise and fall: the 10 % and 90 % points of the linear power step from the off level to the burst's
 * mean on-level power, interpolated between the points, and the rise and fall times between them; the fall is searched
 * from the burst's end — backwards inside it when its last on-point is already below the 90 % point — so ripple on the
 * top is not taken as the fall.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 * @param first the first on-point's index of the first burst
 * @param last the last on-point's index of the first burst
 * @param gap_start the first index of the gap before the burst
 * @param fall_bound the last index searched for the fall, before the next burst
 * @param off_power the off level in linear power
 */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): gap_start and fall_bound name different indices; a wrapper type adds noise
void burst_edges(MeasurementResult &out, Prepared const &prepared, std::size_t first, std::size_t last, std::size_t gap_start,
                 std::size_t fall_bound, double off_power) {
  double on_sum = 0;
  for (std::size_t i = first; i <= last; ++i) {
    on_sum += prepared.power[i];
  }
  double const step = (on_sum / static_cast<double>(last - first + 1)) - off_power;
  if (step <= 0) {
    return;
  }
  double const t10 = off_power + (0.1 * step);
  double const t90 = off_power + (0.9 * step);
  std::optional<double> const t10_x = rise_ten_x(prepared, first, gap_start, last, t10);
  std::optional<double> const t90_x = rise_ninety_x(prepared, first, last, t90);
  if (t10_x.has_value()) {
    out.rise_points.push_back(BurstPoint{.x = t10_x.value(), .level = from_power(t10, prepared.scale)});
  }
  if (t90_x.has_value()) {
    out.rise_points.push_back(BurstPoint{.x = t90_x.value(), .level = from_power(t90, prepared.scale)});
  }
  if (t10_x.has_value() && t90_x.has_value()) {
    out.rise_time = t90_x.value() - t10_x.value();
  } else {
    out.warnings.emplace_back("the first burst's rise is not inside the window");
  }
  // The fall is searched from the burst's end onward; when the burst's last on-point already sits below the 90 %
  // point the crossing is searched backwards inside the burst, never past it.
  std::optional<std::size_t> f90_at;
  if (prepared.power[last] < t90) {
    for (std::size_t j = last; j-- > first;) {
      if (prepared.power[j] >= t90) {
        f90_at = j + 1;
        break;
      }
    }
  } else {
    for (std::size_t j = last + 1; j <= fall_bound; ++j) {
      if (prepared.power[j] < t90) {
        f90_at = j;
        break;
      }
    }
  }
  if (!f90_at.has_value()) {
    out.warnings.emplace_back("the first burst's fall is not inside the window");
    return;
  }
  double const f90_x = power_crossing(prepared, f90_at.value(), f90_at.value() - 1, t90);
  out.fall_points.push_back(BurstPoint{.x = f90_x, .level = from_power(t90, prepared.scale)});
  std::optional<double> f10_x;
  for (std::size_t k = f90_at.value(); k <= fall_bound; ++k) {
    if (prepared.power[k] < t10) {
      f10_x = power_crossing(prepared, k, k - 1, t10);
      out.fall_points.push_back(BurstPoint{.x = f10_x.value(), .level = from_power(t10, prepared.scale)});
      break;
    }
  }
  if (f10_x.has_value()) {
    out.fall_time = f10_x.value() - f90_x;
  } else {
    out.warnings.emplace_back("the first burst's fall is not inside the window");
  }
}

/**
 * The mean of the linear power over the off-points outside the rise and fall ramp intervals: the points between the 10
 * % and 90 % crossings of each edge are ramp, not off level.
 *
 * @param prepared the prepared channel
 * @param off_points the off-points' indices
 * @param out the result whose rise_points and fall_points give the ramp intervals
 *
 * @return the mean and how many points it averaged, or nullopt when no off-point lies outside the ramps
 */
std::optional<std::pair<double, std::size_t>> off_level_excluding_ramps(Prepared const &prepared,
                                                                        std::vector<std::size_t> const &off_points,
                                                                        MeasurementResult const &out) {
  double sum = 0;
  std::size_t count = 0;
  for (std::size_t const point : off_points) {
    double const time = prepared.x[point];
    bool const in_rise = out.rise_points.size() == 2 && time > out.rise_points[0].x && time < out.rise_points[1].x;
    bool const in_fall = out.fall_points.size() == 2 && time > out.fall_points[0].x && time < out.fall_points[1].x;
    if (!in_rise && !in_fall) {
      sum += prepared.power[point];
      ++count;
    }
  }
  if (count == 0) {
    return std::nullopt;
  }
  return std::pair<double, std::size_t>{sum / static_cast<double>(count), count};
}

// The frame split at the on/off threshold: the on-periods, the complete ones and their places, the off-points and the
// power sums.
struct ThresholdSplit {
  std::vector<std::pair<std::size_t, std::size_t>> periods;
  std::vector<std::pair<std::size_t, std::size_t>> complete;
  std::vector<std::size_t> complete_at;
  std::vector<std::size_t> off_points;
  double on_sum = 0;
  double off_sum = 0;
  std::size_t on_count = 0;
};

/**
 * The frame split at the on/off threshold: a point at or above it opens or continues an on-period, one below it minus
 * 1 dB closes the period, and the on-periods touching neither window edge are the complete ones.
 *
 * @param prepared the prepared channel
 * @param threshold_power the on/off threshold in linear power
 *
 * @return the on-periods, the complete ones and their places, the off-points and the power sums
 */
ThresholdSplit split_at_threshold(Prepared const &prepared, double threshold_power) {
  ThresholdSplit split;
  std::optional<std::size_t> run_start;
  // The 1 dB hold keeps ripple near the threshold from splitting one burst.
  double const hold_power = threshold_power * std::pow(10.0, -0.1);
  std::size_t const point_count = prepared.power.size();
  for (std::size_t i = 0; i < point_count; ++i) {
    if (!run_start.has_value()) {
      if (prepared.power[i] >= threshold_power) {
        run_start = i;
        split.on_sum += prepared.power[i];
        ++split.on_count;
      } else {
        split.off_points.push_back(i);
      }
      continue;
    }
    if (prepared.power[i] >= threshold_power) {
      split.on_sum += prepared.power[i];
      ++split.on_count;
    } else if (prepared.power[i] < hold_power) {
      split.periods.emplace_back(*run_start, i - 1);
      run_start.reset();
      split.off_points.push_back(i);
    }
  }
  if (run_start.has_value()) {
    split.periods.emplace_back(*run_start, point_count - 1);
  }
  // A burst touching the window's edge is cut: its width and its place in the train are not observable.
  for (std::size_t k = 0; k < split.periods.size(); ++k) {
    auto const [start, end] = split.periods[k];
    if (start > 0 && end + 1 < point_count) {
      split.complete.emplace_back(start, end);
      split.complete_at.push_back(k);
    }
  }
  for (std::size_t const point : split.off_points) {
    split.off_sum += prepared.power[point];
  }
  return split;
}

/**
 * The burst / power versus time measurement: the on/off threshold, the burst power over the on-periods, the off level,
 * the first burst's rise and fall and width, and the period, repetition frequency and duty cycle when at least two
 * bursts are in the window.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 * @param prov the frame's provenance inputs, for the RBW of the caveat
 * @param spec the measurement
 */
void run_burst(MeasurementResult &out, Prepared const &prepared, Provenance const &prov, MeasurementSpec const &spec) {
  std::size_t const point_count = prepared.power.size();
  // The on/off threshold in linear power: the absolute level when given, else `db` dB below the peak.
  double const peak_power = *std::ranges::max_element(prepared.power);
  double const threshold_power =
      spec.threshold.has_value() ? to_power(spec.threshold.value(), prepared.scale) : peak_power * std::pow(10.0, -spec.db / 10.0);
  out.threshold = from_power(threshold_power, prepared.scale);
  ThresholdSplit const split = split_at_threshold(prepared, threshold_power);
  // A window whose points are all on carries no off-point: a reason, never bursts of noise.
  if (split.periods.empty() || split.off_points.empty()) {
    out.warnings.emplace_back("no burst above the threshold");
    return;
  }
  double off_power = split.off_sum / static_cast<double>(split.off_points.size());
  std::size_t off_adj_count = 0;
  double width = 0;
  if (!split.complete.empty()) {
    auto const [first, last] = split.complete.front();
    std::size_t const gap_start = split.complete_at.front() > 0 ? split.periods[split.complete_at.front() - 1].second + 1 : 0;
    std::size_t const fall_bound = split.complete.size() > 1 ? split.complete[1].first - 1 : point_count - 1;
    // The width spans the burst's threshold crossings, interpolated at both edges; the right crossing sits between
    // the last on-point and the next, so a band point at the burst's end cannot extrapolate it.
    std::size_t last_on = last;
    while (prepared.power[last_on] < threshold_power) {
      --last_on;
    }
    width = power_crossing(prepared, last_on + 1, last_on, threshold_power) -
            power_crossing(prepared, first - 1, first, threshold_power);
    burst_edges(out, prepared, first, last, gap_start, fall_bound, off_power);
    if (auto const adjusted = off_level_excluding_ramps(prepared, split.off_points, out); adjusted.has_value()) {
      off_power = adjusted->first;
      off_adj_count = adjusted->second;
    }
  }
  // The mean burst power must stand at least `db` above the off level, else the window carries the reason and no
  // number, never bursts of noise.
  if (split.on_sum / static_cast<double>(split.on_count) < off_power * std::pow(10.0, spec.db / 10.0)) {
    out.warnings.emplace_back("no burst above the threshold");
    return;
  }
  out.value = from_power(split.on_sum / static_cast<double>(split.on_count), prepared.scale);
  for (auto const &[start, end] : split.periods) {
    out.on_periods.push_back(BurstPeriod{.start = prepared.x[start], .end = prepared.x[end]});
  }
  if (off_adj_count > 0) {
    out.off_level = from_power(off_power, prepared.scale);
  }
  if (split.complete.empty()) {
    out.warnings.emplace_back("the bursts touch the window's edge");
    return;
  }
  out.width = width;
  // The period, repetition frequency and duty cycle need at least two complete bursts; with fewer they are not guessed.
  if (split.complete.size() < 2) {
    out.warnings.emplace_back("needs two bursts");
  } else {
    double period_sum = 0;
    for (std::size_t k = 1; k < split.complete.size(); ++k) {
      period_sum += prepared.x[split.complete[k].first] - prepared.x[split.complete[k - 1].first];
    }
    double const period = period_sum / static_cast<double>(split.complete.size() - 1);
    out.period = period;
    out.frequency = 1.0 / period;
    out.duty_cycle = 100.0 * width / period;
  }
  // The caveat rides along only when a measured rise or fall is faster than about 1/RBW; the reasons come first.
  if (prov.rbw.has_value()) {
    double const one_over_rbw = 1.0 / prov.rbw.value();
    if ((out.rise_time.has_value() && out.rise_time.value() < one_over_rbw) ||
        (out.fall_time.has_value() && out.fall_time.value() < one_over_rbw)) {
      out.warnings.emplace_back(zero_span_caveat);
    }
  }
}

/**
 * The time gate: the mean, peak and minimum power inside `gate_start`…`gate_stop`, a missing edge reading as the whole
 * window.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 * @param spec the measurement
 */
void run_gate(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec) {
  double const start = spec.gate_start.value_or(prepared.x_min);
  double const stop = spec.gate_stop.value_or(prepared.x_max);
  double gate_sum = 0;
  std::size_t gate_count = 0;
  std::optional<double> peak_level;
  std::optional<double> min_level;
  for (auto [index, time] : enumerate(prepared.x)) {
    auto const point = static_cast<std::size_t>(index);
    if (time < start || time > stop) {
      continue;
    }
    gate_sum += prepared.power[point];
    ++gate_count;
    if (!peak_level.has_value() || prepared.level[point] > peak_level.value()) {
      peak_level = prepared.level[point];
    }
    if (!min_level.has_value() || prepared.level[point] < min_level.value()) {
      min_level = prepared.level[point];
    }
  }
  if (!peak_level.has_value() || !min_level.has_value()) {
    out.warnings.emplace_back("no points in the gate");
    return;
  }
  out.value = from_power(gate_sum / static_cast<double>(gate_count), prepared.scale);
  out.peak = from_db(peak_level.value(), prepared.scale);
  out.min = from_db(min_level.value(), prepared.scale);
}

/**
 * The AM modulation depth: m = (Vmax − Vmin) / (Vmax + Vmin) of the voltage envelope in %, and the modulation frequency
 * from the envelope's period.
 *
 * @param out the result to fill
 * @param prepared the prepared channel
 */
void run_am(MeasurementResult &out, Prepared const &prepared) {
  // The voltage envelope: the linear power's square root, the level converted from the power unit to voltage.
  std::vector<double> voltage;
  voltage.reserve(prepared.power.size());
  for (double const power : prepared.power) {
    voltage.push_back(std::sqrt(power));
  }
  auto const [vmin, vmax] = std::ranges::minmax(voltage);
  double const total = vmax + vmin;
  if (total <= 0) {
    out.warnings.emplace_back("the envelope is zero");
    return;
  }
  out.vmax = from_power(vmax * vmax, prepared.scale);
  out.vmin = from_power(vmin * vmin, prepared.scale);
  out.value = 100.0 * (vmax - vmin) / total;
  // The modulation frequency: 1 over the period of the rising crossings of the mid level, interpolated between the
  // points; a crossing counts only after the envelope went below the mid level minus a tenth of its span.
  double const mid = total / 2;
  double const band = 0.1 * (vmax - vmin);
  std::vector<double> crossings;
  bool armed = false;
  for (std::size_t i = 1; i < voltage.size(); ++i) {
    if (voltage[i - 1] < mid - band) {
      armed = true;
    }
    if (armed && voltage[i - 1] < mid && voltage[i] >= mid) {
      double const crossing_x =
          prepared.x[i - 1] + (((mid - voltage[i - 1]) * (prepared.x[i] - prepared.x[i - 1])) / (voltage[i] - voltage[i - 1]));
      crossings.push_back(crossing_x);
      armed = false;
    }
  }
  if (crossings.size() < 2) {
    out.warnings.emplace_back("the envelope holds no two peaks");
    return;
  }
  double const period = (crossings.back() - crossings.front()) / static_cast<double>(crossings.size() - 1);
  out.frequency = 1.0 / period;
}

/**
 * The ACLR settings' checks.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_aclr(MeasurementSpec const &spec) {
  if (spec.adjacent.size() > max_adjacent) {
    return "measurement: more than 4 adjacent channels";
  }
  if (spec.adjacent.empty()) {
    return "measurement: aclr needs an adjacent channel";
  }
  for (auto const &band : spec.adjacent) {
    if (!std::isfinite(band.bandwidth) || band.bandwidth <= 0) {
      return "measurement: an adjacent bandwidth is not above 0";
    }
  }
  return std::nullopt;
}

/**
 * The OBW settings' checks.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_obw(MeasurementSpec const &spec) {
  if (spec.mode != "percent" && spec.mode != "db_down") {
    return "measurement: mode is not percent or db_down";
  }
  if (!std::isfinite(spec.percent) || spec.percent < 0 || spec.percent > 100) {
    return "measurement: percent is not within 0-100";
  }
  if (!std::isfinite(spec.db_down) || spec.db_down <= 0) {
    return "measurement: db_down is not above 0";
  }
  return std::nullopt;
}

/**
 * The CNR settings' checks.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_cnr(MeasurementSpec const &spec) {
  if (!std::isfinite(spec.noise_bandwidth) || spec.noise_bandwidth <= 0) {
    return "measurement: the noise bandwidth is not above 0";
  }
  double const centre = ((spec.start + spec.stop) / 2) + spec.noise_offset;
  if (centre + (spec.noise_bandwidth / 2) > spec.start && centre - (spec.noise_bandwidth / 2) < spec.stop) {
    return "measurement: the noise band overlaps the carrier";
  }
  return std::nullopt;
}

/**
 * The window check of harmonics and toi.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_window(MeasurementSpec const &spec) {
  if (!std::isfinite(spec.window) || spec.window < 0) {
    return "measurement: window is not a number of at least 0";
  }
  return std::nullopt;
}

/**
 * The harmonics' count check.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_count(MeasurementSpec const &spec) {
  if (spec.count < min_harmonics || spec.count > max_harmonics) {
    return "measurement: count is not within 2-10";
  }
  return std::nullopt;
}

/**
 * The TOI settings' checks.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_toi(MeasurementSpec const &spec) {
  if (spec.tone1.has_value() != spec.tone2.has_value()) {
    return "measurement: toi needs both tones or none";
  }
  return std::nullopt;
}

/**
 * The peak table's count check.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_peaks(MeasurementSpec const &spec) {
  if (spec.peaks < min_peaks || spec.peaks > max_peaks) {
    return "measurement: peaks is not within 1-100";
  }
  return std::nullopt;
}

/**
 * The burst settings' checks: the on/off threshold's drop below the peak.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_burst(MeasurementSpec const &spec) {
  if (!std::isfinite(spec.db) || spec.db < 0) {
    return "measurement: db is not a number of at least 0";
  }
  return std::nullopt;
}

/**
 * The cable_loss settings' check: the cable's length, above 0 when given.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_cable_loss(MeasurementSpec const &spec) {
  if (spec.length.has_value() && (!std::isfinite(spec.length.value()) || spec.length.value() <= 0)) {
    return "measurement: length is not above 0";
  }
  return std::nullopt;
}

/**
 * The cable loss: from the S11 (or S22) of a cable ended in a short or open, the one-way loss loss(f) = −10·log10|S11|
 * dB — half the return loss RL = −20·log10|S11|, the round trip losing twice the cable loss. The result is the mean
 * loss over the window in dB, the loss at the window's first and last points, and the loss per metre when `length` is
 * given. A window of start and stop both 0 reads as the whole span.
 *
 * @param out the result to fill
 * @param frame the processed frame, for the x axis
 * @param channel the frame's first channel
 * @param spec the measurement
 */
void run_cable_loss(MeasurementResult &out, device::Frame const &frame, device::Channel const &channel,
                    MeasurementSpec const &spec) {
  out.unit = "dB";
  auto const *values = std::get_if<std::vector<std::complex<float>>>(&channel.data);
  if (values == nullptr || !is_reflection_id(channel.id)) {
    out.warnings.emplace_back("not a reflection");
    return;
  }
  std::vector<double> const freqs = x_values(frame.x, values->size());
  if (freqs.empty()) {
    out.warnings.emplace_back("the channel holds no points");
    return;
  }
  double const x_min = freqs.front();
  double const x_max = freqs.back();
  bool const whole_span = spec.start == 0 && spec.stop == 0;
  double const low = whole_span ? x_min : spec.start;
  double const high = whole_span ? x_max : spec.stop;
  if (high < x_min || low > x_max) {
    out.warnings.emplace_back("the window is outside the span");
    return;
  }
  std::vector<double> losses;
  for (auto [index, freq] : enumerate(freqs)) {
    if (freq < low || freq > high) {
      continue;
    }
    auto const point = static_cast<std::size_t>(index);
    auto const real_part = static_cast<double>((*values)[point].real());
    auto const imag_part = static_cast<double>((*values)[point].imag());
    double const magnitude = std::hypot(real_part, imag_part);
    if (magnitude <= 0 || !std::isfinite(magnitude)) {
      continue; // a zero or non-finite point carries no loss
    }
    losses.push_back(-10.0 * std::log10(magnitude));
  }
  if (losses.empty()) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  double sum = 0;
  for (double const loss : losses) {
    sum += loss;
  }
  double const mean = sum / static_cast<double>(losses.size());
  out.value = mean;
  out.start_loss = losses.front();
  out.stop_loss = losses.back();
  if (spec.length.has_value() && spec.length.value() > 0) {
    out.per_metre = mean / spec.length.value();
  }
}

} // namespace

std::optional<std::string> check_measurement(MeasurementSpec const &spec) {
  if (std::ranges::find(measurement_ids, std::string_view{spec.id}) == measurement_ids.end()) {
    return "measurement is not channel_power, aclr, obw, cnr, harmonics, toi, peak_table, burst, gate, am or cable_loss";
  }
  if (!std::isfinite(spec.start)) {
    return "measurement: start is not a number";
  }
  if (!std::isfinite(spec.stop)) {
    return "measurement: stop is not a number";
  }
  if (spec.start > spec.stop) {
    return "measurement: the channel's start is above its stop";
  }
  if (spec.gate_start.has_value() && !std::isfinite(spec.gate_start.value())) {
    return "measurement: gate_start is not a number";
  }
  if (spec.gate_stop.has_value() && !std::isfinite(spec.gate_stop.value())) {
    return "measurement: gate_stop is not a number";
  }
  if (spec.id == "aclr") {
    return check_aclr(spec);
  }
  if (spec.id == "obw") {
    return check_obw(spec);
  }
  if (spec.id == "cnr") {
    return check_cnr(spec);
  }
  if (spec.id == "harmonics") {
    if (auto const why = check_window(spec); why.has_value()) {
      return why;
    }
    return check_count(spec);
  }
  if (spec.id == "toi") {
    if (auto const why = check_window(spec); why.has_value()) {
      return why;
    }
    return check_toi(spec);
  }
  if (spec.id == "peak_table") {
    return check_peaks(spec);
  }
  if (spec.id == "burst") {
    return check_burst(spec);
  }
  if (spec.id == "cable_loss") {
    return check_cable_loss(spec);
  }
  return std::nullopt;
}

MeasurementResult evaluate_measurement(device::Frame const &frame, device::Schema const &schema,
                                       MeasurementSpec const &spec, TraceMode mode, double excursion) {
  MeasurementResult out{.id = spec.id, .value = std::nullopt, .unit = {}, .warnings = {}};
  if (frame.channels.empty()) {
    out.warnings.emplace_back("the stream has no channel");
    return out;
  }
  device::Channel const &channel = frame.channels.front();
  if (spec.id == "cable_loss") {
    // The cable loss reads a complex reflection channel, so it runs before the real-channel and power-unit guards.
    run_cable_loss(out, frame, channel, spec);
    return out;
  }
  out.unit = channel.unit;
  auto const *values = std::get_if<std::vector<float>>(&channel.data);
  if (values == nullptr) {
    out.warnings.emplace_back("not a real channel");
    return out;
  }
  Prepared prepared;
  prepared.scale = scale_of(channel.unit);
  if (prepared.scale == Scale::plain) {
    out.warnings.emplace_back("not a power unit");
    return out;
  }
  prepared.x = x_values(frame.x, values->size());
  prepared.level.reserve(values->size());
  prepared.power.reserve(values->size());
  for (float const value : *values) {
    bool const gap = std::isnan(value);
    prepared.level.push_back(gap ? -std::numeric_limits<double>::infinity() : to_db(value, prepared.scale));
    prepared.power.push_back(gap ? std::numeric_limits<double>::quiet_NaN() : to_power(value, prepared.scale));
  }
  if (prepared.x.empty()) {
    out.warnings.emplace_back("the channel holds no points");
    return out;
  }
  auto const [low, high] = std::ranges::minmax(prepared.x);
  prepared.x_min = low;
  prepared.x_max = high;
  if (refused_for_chain(out, channel.unit, prepared, spec)) {
    return out;
  }
  Provenance prov = provenance_inputs(frame, schema);
  prov.detector = detector_of(frame, schema, channel.id);
  if (!prov.rbw.has_value()) {
    out.warnings.emplace_back("no RBW in the provenance");
    return out;
  }
  // The zero-span measurements read a zero-span frame (x in s).
  if (spec.id == "burst" || spec.id == "gate" || spec.id == "am") {
    if (frame.x.unit != "s") {
      out.warnings.emplace_back("not a zero span");
      return out;
    }
  }
  if (spec.id == "channel_power") {
    run_channel_power(out, prepared, spec);
  } else if (spec.id == "aclr") {
    run_aclr(out, prepared, spec);
  } else if (spec.id == "obw") {
    out.unit = frame.x.unit;
    run_obw(out, prepared, spec);
  } else if (spec.id == "cnr") {
    run_cnr(out, prepared, prov, mode, spec, prov.rbw.value());
  } else if (spec.id == "harmonics") {
    run_harmonics(out, prepared, spec);
  } else if (spec.id == "toi") {
    run_toi(out, prepared, spec);
  } else if (spec.id == "peak_table") {
    run_peak_table(out, prepared, spec, excursion);
  } else if (spec.id == "burst") {
    run_burst(out, prepared, prov, spec);
  } else if (spec.id == "gate") {
    run_gate(out, prepared, spec);
  } else { // am; check() refuses any other id
    out.unit = "%";
    run_am(out, prepared);
  }
  return out;
}

} // namespace rfbench::measure