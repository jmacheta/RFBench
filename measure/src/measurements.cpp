// The measurements: the kinds the server computes from the processed frame's first channel; the shared band and
// crossing helpers and the power and peak measurements of a spectrum.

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

// The power summed over the points of a band, and how many points the band held.
struct Band {
  double power = 0;
  double sum = 0; // of the points as read
  std::size_t count = 0;
};

/**
 * The width of x a point stands for: half the way to each neighbour, at an end the whole way to the only one.
 *
 * @param x the points' x, ascending
 * @param index the point
 *
 * @return the width, in the frame's x unit; 0 for a single point
 */
double width_of(std::vector<double> const &grid, std::size_t index) {
  if(grid.size() < 2) {
    return 0;
  }
  if(index == 0) {
    return grid[1] - grid[0];
  }
  if(index + 1 == grid.size()) {
    return grid[index] - grid[index - 1];
  }
  return (grid[index + 1] - grid[index - 1]) / 2;
}

/**
 * The power between the two edges, a channel window or an adjacent band: each point's power is in the noise bandwidth
 * and counts for the width it stands for, so that points closer than the RBW are not counted twice.
 *
 * @param prepared the prepared channel
 * @param edge_low the band's low edge, in the frame's x unit
 * @param edge_high the band's high edge
 *
 * @return the linear power, the plain sum of the points and their count
 */
Band band_of(Prepared const &prepared, double edge_low, double edge_high) {
  Band band;
  for(auto [position, frequency] : enumerate(prepared.x)) {
    if(frequency < edge_low || frequency > edge_high) {
      continue;
    }
    auto const index = static_cast<std::size_t>(position);
    band.power += prepared.power[index] * width_of(prepared.x, index) / prepared.noise_bandwidth;
    band.sum += prepared.power[index];
    ++band.count;
  }
  return band;
}

/** Whether a band lies in the sweep, whose points each stand for half their distance to either side: a part of a band has no power to compare. */
bool covers(Prepared const &prepared, double edge_low, double edge_high) {
  double const slack = (prepared.x_max - prepared.x_min) / static_cast<double>(std::max<std::size_t>(prepared.x.size() - 1, 1)) / 2;
  return edge_low >= prepared.x_min - slack && edge_high <= prepared.x_max + slack;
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
bool in_span(Prepared const &prepared, double expected) { return expected >= prepared.x_min && expected <= prepared.x_max; }

/**
 * Whether a point has no value.
 *
 * @param prepared the prepared channel
 * @param point the point's index
 *
 * @return true for a point without a value
 */
bool gap_at(Prepared const &prepared, std::size_t point) { return std::isnan(prepared.power[point]); }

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
  for(auto [index, frequency] : enumerate(prepared.x)) {
    auto const point = static_cast<std::size_t>(index);
    if(std::abs(frequency - expected) > window || gap_at(prepared, point)) {
      continue;
    }
    if(!best.has_value() || prepared.level[point] > prepared.level[best.value()]) {
      best = point;
    }
  }
  if(best.has_value()) {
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
  if(!(high > threshold) || high == low) {
    return prepared.x[above];
  }
  return prepared.x[above] + ((high - threshold) / (high - low) * (prepared.x[below] - prepared.x[above]));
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
  if(spec.id == "harmonics" || spec.id == "toi" || spec.id == "peak_table" || spec.id == "spurious") {
    return false;
  }
  auto const within = [&prepared](double low, double high) {
    return std::ranges::any_of(iota(std::size_t{0}, prepared.x.size()),
                               [&](std::size_t point) { return prepared.x[point] >= low && prepared.x[point] <= high && gap_at(prepared, point); });
  };
  // A window of a centre and a width.
  auto const around = [&within](double centre, double width) { return within(centre - (width / 2), centre + (width / 2)); };
  double const centre = (spec.start + spec.stop) / 2;
  if(spec.id == "channel_power") {
    return within(spec.start, spec.stop);
  }
  if(spec.id == "aclr") {
    return within(spec.start, spec.stop) || std::ranges::any_of(spec.adjacent, [&](auto const &band) {
             return around(centre - band.offset, band.bandwidth) || around(centre + band.offset, band.bandwidth);
           });
  }
  if(spec.id == "cnr") {
    return within(spec.start, spec.stop) || around(centre + spec.noise_offset, spec.noise_bandwidth);
  }
  if(spec.id == "gate") {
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
bool refused_for_chain(MeasurementResult &out, std::string const &unit, Prepared const &prepared, MeasurementSpec const &spec) {
  if(unit == "dBµV/m" &&
     (spec.id == "channel_power" || spec.id == "aclr" || spec.id == "cnr" || spec.id == "toi" || spec.id == "gate" || spec.id == "sem")) {
    out.warnings.emplace_back("a power in 50 ohm is not defined for a field strength in dBµV/m");
    return true;
  }
  if(reads_gap(prepared, spec)) {
    out.warnings.emplace_back("the trace has points without a value");
    return true;
  }
  if((spec.id == "harmonics" || spec.id == "toi" || spec.id == "peak_table" || spec.id == "spurious") &&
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
  if(band.count == 0) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  out.value = from_power(band.power, prepared.scale);
  if(spec.stop > spec.start) {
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
  if(main.count == 0) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  out.value = from_power(main.power, prepared.scale);
  double const centre = (spec.start + spec.stop) / 2;
  // A band the sweep does not hold as a whole counts as empty.
  auto const side = [&prepared](double middle, double bandwidth) {
    double const low = middle - (bandwidth / 2);
    double const high = middle + (bandwidth / 2);
    return covers(prepared, low, high) ? band_of(prepared, low, high) : Band{};
  };
  for(auto const &[index, band_spec] : enumerate(spec.adjacent)) {
    AclrBandResult entry{.offset = band_spec.offset, .bandwidth = band_spec.bandwidth};
    Band const lower = side(centre - band_spec.offset, band_spec.bandwidth);
    Band const upper = side(centre + band_spec.offset, band_spec.bandwidth);
    if(lower.count == 0 || upper.count == 0) {
      out.warnings.emplace_back(std::format("adjacent channel A{} is outside the span", index + 1));
    }
    if(lower.count > 0) {
      entry.lower_power = from_power(lower.power, prepared.scale);
      entry.lower_ratio = 10.0 * std::log10(lower.power / main.power);
    }
    if(upper.count > 0) {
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
  if(spec.mode == "db_down") {
    std::size_t const peak = highest_of(prepared);
    double const threshold = prepared.level[peak] - spec.db_down;
    for(std::size_t index = peak; index-- > 0;) {
      if(prepared.level[index] <= threshold) {
        lower = crossing(prepared, index + 1, index, threshold);
        break;
      }
    }
    for(std::size_t index = peak; index + 1 < prepared.level.size(); ++index) {
      if(prepared.level[index + 1] <= threshold) {
        upper = crossing(prepared, index, index + 1, threshold);
        break;
      }
    }
    if(!lower.has_value()) {
      out.warnings.emplace_back(std::format("the level does not fall {} dB on the lower side", spec.db_down));
    }
    if(!upper.has_value()) {
      out.warnings.emplace_back(std::format("the level does not fall {} dB on the upper side", spec.db_down));
    }
  } else {
    double const total = std::ranges::fold_left(prepared.power, 0.0, std::plus<>());
    double const share = (100.0 - spec.percent) / 200.0 * total;
    double running = 0;
    for(auto [index, power] : enumerate(prepared.power)) {
      running += power;
      if(running >= share) {
        lower = prepared.x[static_cast<std::size_t>(index)];
        break;
      }
    }
    running = 0;
    for(auto [index, power] : enumerate(prepared.power | std::views::reverse)) {
      running += power;
      if(running >= share) {
        upper = prepared.x[prepared.power.size() - 1 - static_cast<std::size_t>(index)];
        break;
      }
    }
  }
  if(!lower.has_value() || !upper.has_value()) {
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
 */
void run_cnr(MeasurementResult &out, Prepared const &prepared, Provenance const &prov, TraceMode mode, MeasurementSpec const &spec) {
  out.unit = "dB";
  Band const carrier = band_of(prepared, spec.start, spec.stop);
  if(carrier.count == 0) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  double const noise_centre = ((spec.start + spec.stop) / 2) + spec.noise_offset;
  double const noise_low = noise_centre - (spec.noise_bandwidth / 2);
  double const noise_high = noise_centre + (spec.noise_bandwidth / 2);
  Band const noise = band_of(prepared, noise_low, noise_high);
  if(noise.count == 0 || !covers(prepared, noise_low, noise_high)) {
    out.warnings.emplace_back("the noise band is outside the span");
    return;
  }
  out.carrier = from_power(carrier.power, prepared.scale);
  out.noise = from_power(noise.power, prepared.scale);
  auto const correction = noise_correction(prov, mode, out.warnings);
  if(!correction.has_value()) {
    return;
  }
  // The correction is for the level of one sample; the mean power of several needs none.
  bool const mean_of_samples = prov.detector == "sample" && noise.count > 1;
  double const density =
      (10.0 * std::log10(noise.sum / static_cast<double>(noise.count) / prepared.noise_bandwidth)) + (mean_of_samples ? 0.0 : correction.value());
  out.density = density;
  if(spec.stop <= spec.start) {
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
  if(spec.fundamental.has_value()) {
    fundamental = spec.fundamental.value();
    if(!in_span(prepared, fundamental)) {
      out.fundamental_x = fundamental;
      out.warnings.emplace_back("the fundamental is outside span");
      return;
    }
    auto const found = search_at(prepared, fundamental, spec.window);
    if(!found.has_value()) {
      out.fundamental_x = fundamental;
      out.warnings.emplace_back("the trace has no value at the fundamental");
      return;
    }
    fundamental_at = found.value();
  } else {
    fundamental_at = highest_of(prepared);
    if(gap_at(prepared, fundamental_at)) {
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
  for(std::uint32_t n = min_harmonics; n <= spec.count; ++n) {
    double const expected = static_cast<double>(n) * fundamental;
    HarmonicResult entry{.n = n};
    if(!in_span(prepared, expected)) {
      entry.reason = "outside span";
      out.harmonics.push_back(std::move(entry));
      continue;
    }
    auto const found = search_at(prepared, expected, spec.window);
    if(!found.has_value()) {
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
  if(!any) {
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
void run_toi_side(ToiSide &side, Prepared const &prepared, MeasurementSpec const &spec, double expected, double tone_level) {
  if(!in_span(prepared, expected)) {
    side.reason = "outside span";
    return;
  }
  auto const found = search_at(prepared, expected, spec.window);
  if(!found.has_value()) {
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
  if(spec.tone1.has_value() && spec.tone2.has_value()) {
    std::array<double, 2> const given{spec.tone1.value(), spec.tone2.value()};
    for(auto [position, frequency] : enumerate(given)) {
      if(!in_span(prepared, frequency)) {
        out.warnings.emplace_back(std::format("the tone at {} is outside span", frequency));
        return;
      }
      auto const found = search_at(prepared, frequency, spec.window);
      if(!found.has_value()) {
        out.warnings.emplace_back(std::format("the trace has no value at the tone at {}", frequency));
        return;
      }
      std::size_t const point = found.value();
      tones[static_cast<std::size_t>(position)] = Tone{.x = prepared.x[point], .level = prepared.level[point]};
    }
  } else {
    auto const found = peaks_of(prepared.level);
    if(found.size() < 2) {
      out.warnings.emplace_back("fewer than two peaks");
      return;
    }
    std::array<Peak, 2> const top{found[0], found[1]};
    for(auto [position, peak] : enumerate(top)) {
      tones[static_cast<std::size_t>(position)] = Tone{.x = prepared.x[(peak.first + peak.last) / 2], .level = peak.level};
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
  for(ToiSide const *side : {&out.im3_lower, &out.im3_upper}) {
    if(side->toi.has_value()) {
      sides.push_back(side->toi.value());
    }
  }
  if(sides.empty()) {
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
  double const threshold_db = spec.threshold.has_value() ? to_db(spec.threshold.value(), prepared.scale) : -std::numeric_limits<double>::infinity();
  for(Peak const &peak : peaks_of(prepared.level)) {
    if(!stands_out(prepared.level, peak, excursion) || peak.level < threshold_db) {
      continue;
    }
    out.peaks.push_back(PeakEntry{.x = prepared.x[(peak.first + peak.last) / 2], .y = from_db(peak.level, prepared.scale)});
    if(out.peaks.size() >= spec.peaks) {
      break;
    }
  }
  if(out.peaks.empty()) {
    out.warnings.emplace_back("no peaks above the threshold");
    return;
  }
  out.value = out.peaks.front().y;
}

/**
 * The noise bandwidth a band's points are weighed by, with a warning where it is a guess or the points miss signals.
 *
 * @param out the result that takes the warnings
 * @param prepared the prepared channel, its noise bandwidth is set
 * @param rbw the RBW
 * @param enbw_ratio its noise bandwidth divided by it, where the frame says so
 */
void set_noise_bandwidth(MeasurementResult &out, Prepared &prepared, double rbw, std::optional<double> enbw_ratio) {
  constexpr double rounding = 1.01; // a spacing of one RBW is fine, whatever the grid's rounding
  prepared.noise_bandwidth = rbw * enbw_ratio.value_or(1.0);
  if(!enbw_ratio.has_value()) {
    out.warnings.emplace_back("no ENBW ratio, using 1");
  }
  if((prepared.x_max - prepared.x_min) > rounding * rbw * static_cast<double>(prepared.x.size() - 1)) {
    out.warnings.emplace_back("point spacing above RBW: a narrow signal between the points is missed");
  }
}

// What a measurement is run with beside the prepared channel.
struct Run {
  TraceMode mode;
  double excursion;
  std::string x_unit;
};

void run_measurement(MeasurementResult &out, Prepared const &prepared, Provenance const &prov, MeasurementSpec const &spec, Run const &how) {
  if(spec.id == "channel_power") {
    run_channel_power(out, prepared, spec);
  } else if(spec.id == "aclr") {
    run_aclr(out, prepared, spec);
  } else if(spec.id == "obw") {
    out.unit = how.x_unit;
    run_obw(out, prepared, spec);
  } else if(spec.id == "cnr") {
    run_cnr(out, prepared, prov, how.mode, spec);
  } else if(spec.id == "harmonics") {
    run_harmonics(out, prepared, spec);
  } else if(spec.id == "toi") {
    run_toi(out, prepared, spec);
  } else if(spec.id == "peak_table") {
    run_peak_table(out, prepared, spec, how.excursion);
  } else if(spec.id == "burst") {
    run_burst(out, prepared, prov, spec);
  } else if(spec.id == "gate") {
    run_gate(out, prepared, spec);
  } else if(spec.id == "phase_noise") {
    run_phase_noise(out, prepared, prov, how.mode, spec);
  } else if(spec.id == "sem") {
    run_sem(out, prepared, prov, spec);
  } else if(spec.id == "spurious") {
    run_spurious(out, prepared, prov, spec, how.excursion);
  } else { // am; check() refuses any other id
    out.unit = "%";
    run_am(out, prepared);
  }
}

} // namespace

MeasurementResult evaluate_measurement(device::Frame const &frame, device::Schema const &schema, MeasurementSpec const &spec, TraceMode mode,
                                       double excursion) {
  MeasurementResult out{.id = spec.id, .value = std::nullopt, .unit = {}, .warnings = {}};
  if(frame.channels.empty()) {
    out.warnings.emplace_back("the stream has no channel");
    return out;
  }
  device::Channel const &channel = frame.channels.front();
  if(spec.id == "cable_loss") {
    // The cable loss reads a complex reflection channel, so it runs before the real-channel and power-unit guards.
    run_cable_loss(out, frame, channel, spec);
    return out;
  }
  out.unit = channel.unit;
  auto const *values = std::get_if<std::vector<float>>(&channel.data);
  if(values == nullptr) {
    out.warnings.emplace_back("not a real channel");
    return out;
  }
  Prepared prepared;
  prepared.scale = scale_of(channel.unit);
  if(prepared.scale == Scale::plain) {
    out.warnings.emplace_back("not a power unit");
    return out;
  }
  prepared.x = x_values(frame.x, values->size());
  prepared.level.reserve(values->size());
  prepared.power.reserve(values->size());
  for(float const value : *values) {
    bool const gap = std::isnan(value);
    prepared.level.push_back(gap ? -std::numeric_limits<double>::infinity() : to_db(value, prepared.scale));
    prepared.power.push_back(gap ? std::numeric_limits<double>::quiet_NaN() : to_power(value, prepared.scale));
  }
  if(prepared.x.empty()) {
    out.warnings.emplace_back("the channel holds no points");
    return out;
  }
  auto const [low, high] = std::ranges::minmax(prepared.x);
  prepared.x_min = low;
  prepared.x_max = high;
  if(refused_for_chain(out, channel.unit, prepared, spec)) {
    return out;
  }
  Provenance prov = provenance_inputs(frame, schema);
  prov.detector = detector_of(frame, schema, channel.id);
  if(!prov.rbw.has_value()) {
    out.warnings.emplace_back("no RBW in the provenance");
    return out;
  }
  // The zero-span measurements read a zero-span frame (x in s), every other one a spectrum.
  if(spec.id == "burst" || spec.id == "gate" || spec.id == "am") {
    if(frame.x.unit != "s") {
      out.warnings.emplace_back("not a zero span");
      return out;
    }
  } else if(frame.x.unit == "s") {
    out.warnings.emplace_back("not a spectrum");
    return out;
  }
  if(spec.id == "channel_power" || spec.id == "aclr" || spec.id == "cnr") {
    set_noise_bandwidth(out, prepared, *prov.rbw, prov.enbw_ratio);
  }
  run_measurement(out, prepared, prov, spec, {.mode = mode, .excursion = excursion, .x_unit = frame.x.unit});
  return out;
}

} // namespace rfbench::measure
