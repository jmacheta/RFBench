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

struct Band {
  double power = 0;
  double sum = 0; // of the points as read
  std::size_t count = 0;
};

/** Half the way to each neighbour, at an end the whole way to the only one; 0 for a single point. */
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

/** Each point's power is in the noise bandwidth and counts for the width it stands for: points closer than the RBW are not counted twice. */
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

/** A part of a band has no power to compare. */
bool covers(Prepared const &prepared, double edge_low, double edge_high) {
  double const slack = (prepared.x_max - prepared.x_min) / static_cast<double>(std::max<std::size_t>(prepared.x.size() - 1, 1)) / 2;
  return edge_low >= prepared.x_min - slack && edge_high <= prepared.x_max + slack;
}

bool window_covered(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec) {
  // An end point stands for a whole spacing.
  double const spacing = (prepared.x_max - prepared.x_min) / static_cast<double>(std::max<std::size_t>(prepared.x.size() - 1, 1));
  bool const whole = spec.start >= prepared.x_min - spacing && spec.stop <= prepared.x_max + spacing;
  if(!whole) {
    out.warnings.emplace_back("the window is partly outside the span");
  }
  return whole;
}

// An IM3 product or harmonic this far above the noise reads at most 0.5 dB high.
constexpr double clear_of_noise_db = 10;

bool resolved(Noise const &noise, double level, bool held) {
  double const slack = held ? hold_db : 0;
  return level > noise.top - slack && level >= noise.floor + clear_of_noise_db - slack;
}

/** How far a peak's place wanders between frames: two points or the RBW. */
double near_of(Prepared const &prepared, Provenance const &prov) {
  double const spacing = (prepared.x_max - prepared.x_min) / static_cast<double>(std::max<std::size_t>(prepared.x.size() - 1, 1));
  return std::max(2 * spacing, prov.rbw.value_or(0));
}

// ponytail: one level for the whole trace; a floor that changes across the span (antenna factor) needs one per part
Noise noise_of(std::vector<double> const &levels) {
  constexpr std::size_t most = 8192; // enough for a median
  constexpr double low_share = 0.16; // one sigma below
  constexpr double sigmas = 5;
  constexpr double most_above_db = 15;   // the power of a single noise sample is that far above its median once in 3e9
  constexpr double most_scatter_db = 10; // noise has about 6 dB at most
  constexpr std::size_t fewest = 10;     // too few points to tell noise from signals: no gate
  std::size_t const step = (levels.size() / most) + 1;
  std::vector<double> held;
  held.reserve((levels.size() / step) + 1);
  for(std::size_t point = 0; point < levels.size(); point += step) {
    if(std::isfinite(levels[point])) {
      held.push_back(levels[point]);
    }
  }
  if(held.size() < fewest) {
    double const none = -std::numeric_limits<double>::infinity();
    return {.floor = none, .top = none};
  }
  std::ranges::sort(held);
  double const median = held[held.size() / 2];
  double const low = held[static_cast<std::size_t>(low_share * static_cast<double>(held.size()))];
  // Signals fill more than half of the trace: the noise is what lies below them.
  if(median - low > most_scatter_db) {
    return {.floor = low, .top = low + most_above_db};
  }
  return {.floor = median, .top = median + std::min(sigmas * (median - low), most_above_db)};
}

/** The first of a plateau. */
std::size_t highest_of(Prepared const &prepared) RFBENCH_PRE(!prepared.level.empty()) {
  auto const best = std::ranges::max_element(prepared.level);
  return static_cast<std::size_t>(best - prepared.level.begin());
}

bool in_span(Prepared const &prepared, double expected) { return expected >= prepared.x_min && expected <= prepared.x_max; }

bool gap_at(Prepared const &prepared, std::size_t point) RFBENCH_PRE(point < prepared.power.size()) { return std::isnan(prepared.power[point]); }

/** The point nearest to it when the window holds none; nullopt when no point there has a value. */
std::optional<std::size_t> search_at(Prepared const &prepared, double expected, double window) RFBENCH_PRE(!prepared.x.empty() && window >= 0) {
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

/** Linear between the two points. */
double crossing(Prepared const &prepared, std::size_t above, std::size_t below, double threshold)
    RFBENCH_PRE(above < prepared.level.size() && below < prepared.level.size()) {
  double const high = prepared.level[above];
  double const low = prepared.level[below];
  if(!(high > threshold) || high == low) {
    return prepared.x[above];
  }
  return prepared.x[above] + ((high - threshold) / (high - low) * (prepared.x[below] - prepared.x[above]));
}

/** Harmonics, TOI and the peak table pass over such points. */
bool reads_gap(Prepared const &prepared, MeasurementSpec const &spec) {
  if(spec.id == "harmonics" || spec.id == "toi" || spec.id == "peak_table" || spec.id == "spurious") {
    return false;
  }
  auto const within = [&prepared](double low, double high) {
    return std::ranges::any_of(iota(std::size_t{0}, prepared.x.size()),
                               [&](std::size_t point) { return prepared.x[point] >= low && prepared.x[point] <= high && gap_at(prepared, point); });
  };
  auto const around = [&within](double centre, double width) { return within(centre - (width / 2), centre + (width / 2)); };
  double const centre = (spec.start + spec.stop) / 2;
  if(spec.id == "channel_power" || spec.id == "noise_figure") {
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

/** A power in 50 ohm of a field strength, or a window holding a point without a value. */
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

void run_channel_power(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec) {
  Band const band = band_of(prepared, spec.start, spec.stop);
  if(band.count == 0) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  out.value = from_power(band.power, prepared.scale);
  // A density over the whole window would count what was not swept as silent.
  if(window_covered(out, prepared, spec) && spec.stop > spec.start) {
    out.density = (10.0 * std::log10(band.power)) - (10.0 * std::log10(spec.stop - spec.start));
  }
}

void run_aclr(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec) {
  Band const main = band_of(prepared, spec.start, spec.stop);
  if(main.count == 0) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  out.value = from_power(main.power, prepared.scale);
  window_covered(out, prepared, spec);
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

/** From two running sums, or interpolated from the highest point. */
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
  window_covered(out, prepared, spec);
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

/** The receiver's input ends in 50 ohm at room temperature, or what stands before it does. */
void run_noise_figure(MeasurementResult &out, Prepared const &prepared, Provenance const &prov, TraceMode mode, MeasurementSpec const &spec) {
  constexpr double thermal_density = -173.975; // kT at 290 K, dBm/Hz
  if(out.unit != "dBm") {
    out.unit = "dB";
    out.warnings.emplace_back("needs a level in dBm");
    return;
  }
  out.unit = "dB";
  Band const noise = band_of(prepared, spec.start, spec.stop);
  if(noise.count == 0) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  auto const correction = noise_correction(prov, mode, out.warnings);
  if(!correction.has_value()) {
    return;
  }
  bool const mean_of_samples = prov.detector == "sample" && noise.count > 1;
  double const density =
      (10.0 * std::log10(noise.sum / static_cast<double>(noise.count) / prepared.noise_bandwidth)) + (mean_of_samples ? 0.0 : correction.value());
  out.density = density;
  double const whole = density - spec.gain - thermal_density;
  if(!spec.receiver_nf.has_value()) {
    out.value = whole;
  } else {
    double const factor = std::pow(10, whole / 10) - ((std::pow(10, *spec.receiver_nf / 10) - 1) / std::pow(10, spec.gain / 10));
    if(factor > 0) {
      out.value = 10 * std::log10(factor);
    }
  }
  if(out.value.value_or(-1) < 0) {
    out.warnings.emplace_back("below the noise of 50 ohm: check the level calibration and the gain");
  }
}

/** The highest point; the one of the frame before while it is about as high. */
std::size_t fundamental_of(Prepared const &prepared, MeasurementResult const &previous, double near) {
  std::size_t const highest = highest_of(prepared);
  if(!previous.value.has_value() || !previous.fundamental_x.has_value()) {
    return highest;
  }
  auto const held = search_at(prepared, *previous.fundamental_x, near);
  return held.has_value() && prepared.level[*held] >= prepared.level[highest] - hold_db ? *held : highest;
}

void run_harmonics(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec, MeasurementResult const &previous, double near) {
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
    fundamental_at = fundamental_of(prepared, previous, near);
    if(gap_at(prepared, fundamental_at)) {
      out.warnings.emplace_back("the trace has no value at the fundamental");
      return;
    }
    fundamental = prepared.x[fundamental_at];
  }
  out.fundamental_x = fundamental;
  out.value = from_db(prepared.level[fundamental_at], prepared.scale);
  double const fundamental_level = prepared.level[fundamental_at];
  Noise const noise = noise_of(prepared.level);
  if(!(fundamental_level > noise.top - (previous.value.has_value() ? hold_db : 0))) {
    out.value.reset();
    out.warnings.emplace_back("no signal above the noise");
    return;
  }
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
    bool const held =
        std::ranges::any_of(previous.harmonics, [n](HarmonicResult const &one) { return one.n == n && one.level.has_value() && !one.at_most; });
    entry.at_most = !resolved(noise, prepared.level[point], held);
    if(!entry.at_most) {
      thd_power += std::pow(10.0, entry.level.value() / 10.0);
    }
    any = true;
    out.harmonics.push_back(std::move(entry));
  }
  if(!any) {
    out.warnings.emplace_back("no harmonics in the span");
    return;
  }
  if(!(thd_power > 0)) {
    out.warnings.emplace_back("the harmonics are in the noise");
    return;
  }
  out.thd_percent = 100.0 * std::sqrt(thd_power);
  out.thd_db = 10.0 * std::log10(thd_power);
}

// The level is in the unit's dB scale.
struct Tone {
  double x = 0;
  double level = 0;
};

/** `tone_level` is the tone's on that side. */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the two doubles read in that order at both call sites
void run_toi_side(ToiSide &side, Prepared const &prepared, MeasurementSpec const &spec, Noise const &noise, double expected, double tone_level,
                  ToiSide const &previous) {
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
  side.at_least = !resolved(noise, prepared.level[point], previous.toi.has_value() && !previous.at_least);
  // A dip of the noise is no product that low.
  double const level = side.at_least ? std::max(prepared.level[point], noise.floor) : prepared.level[point];
  side.power = from_db(level, prepared.scale);
  side.toi = from_db(tone_level + ((tone_level - level) / 2), prepared.scale);
}

/** IM3 products at 2f1 − f2 and 2f2 − f1. */
void run_toi(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec, MeasurementResult const &previous) {
  Noise const noise = noise_of(prepared.level);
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
    std::ranges::sort(tones, {}, &Tone::x); // two equal tones must not swap from frame to frame
  }
  if(!(std::min(tones[0].level, tones[1].level) > noise.top - (previous.tone1_power.has_value() ? hold_db : 0))) {
    out.warnings.emplace_back("no two tones above the noise");
    return;
  }
  out.tone1_x = tones[0].x;
  out.tone1_power = from_db(tones[0].level, prepared.scale);
  out.tone2_x = tones[1].x;
  out.tone2_power = from_db(tones[1].level, prepared.scale);
  Tone const &low = tones[0].x <= tones[1].x ? tones[0] : tones[1];
  Tone const &high = tones[0].x <= tones[1].x ? tones[1] : tones[0];
  run_toi_side(out.im3_lower, prepared, spec, noise, (2 * low.x) - high.x, low.level, previous.im3_lower);
  run_toi_side(out.im3_upper, prepared, spec, noise, (2 * high.x) - low.x, high.level, previous.im3_upper);
  auto const sides_of = [&out](bool bounds) {
    std::vector<double> found;
    for(ToiSide const *side : {&out.im3_lower, &out.im3_upper}) {
      if(side->toi.has_value() && side->at_least == bounds) {
        found.push_back(side->toi.value());
      }
    }
    return found;
  };
  std::vector<double> sides = sides_of(false);
  if(sides.empty()) {
    sides = sides_of(true);
    out.at_least = !sides.empty();
  }
  if(sides.empty()) {
    bool const outside = out.im3_lower.reason == "outside span" && out.im3_upper.reason == "outside span";
    out.warnings.emplace_back(outside ? "both IM3 products are outside span" : "both IM3 products have no value");
    return;
  }
  out.value = std::ranges::fold_left(sides, 0.0, std::plus<>()) / static_cast<double>(sides.size());
}

void run_peak_table(MeasurementResult &out, Prepared const &prepared, MeasurementSpec const &spec, double excursion,
                    MeasurementResult const &previous, double near) {
  double const threshold_db = spec.threshold.has_value() ? to_db(spec.threshold.value(), prepared.scale) : noise_of(prepared.level).top;
  if(std::isfinite(threshold_db)) {
    out.threshold = from_db(threshold_db, prepared.scale);
  }
  std::vector<bool> taken(previous.peaks.size());
  for(Peak const &peak : peaks_of(prepared.level)) {
    double const at_x = prepared.x[(peak.first + peak.last) / 2];
    bool const held = take(previous.peaks, taken, at_x, near);
    // A threshold the user gave is kept to; the noise gate and the excursion hold what they let in.
    double const gate = threshold_db - (held && !spec.threshold.has_value() ? hold_db : 0);
    if(peak.level >= gate && stands_out(prepared.level, peak, std::max(excursion - (held ? hold_db : 0), 0.0))) {
      out.peaks.push_back(PeakEntry{.x = at_x, .y = from_db(peak.level, prepared.scale)});
    }
  }
  if(out.peaks.empty()) {
    out.warnings.emplace_back("no peaks above the threshold");
    return;
  }
  out.value = out.peaks.front().y;
  keep_order(out.peaks, previous.peaks, near, [&prepared](PeakEntry const &entry) { return to_db(entry.y, prepared.scale); });
  if(out.peaks.size() > spec.peaks) {
    out.peaks.resize(spec.peaks);
  }
}

/** With a warning where it is a guess or the points miss signals. */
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

struct Run {
  TraceMode mode;
  double excursion;
  std::string x_unit;
  MeasurementResult const *previous = nullptr;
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
  } else if(spec.id == "noise_figure") {
    run_noise_figure(out, prepared, prov, how.mode, spec);
  } else if(spec.id == "harmonics") {
    run_harmonics(out, prepared, spec, *how.previous, near_of(prepared, prov));
  } else if(spec.id == "toi") {
    run_toi(out, prepared, spec, *how.previous);
  } else if(spec.id == "peak_table") {
    run_peak_table(out, prepared, spec, how.excursion, *how.previous, near_of(prepared, prov));
  } else if(spec.id == "burst") {
    run_burst(out, prepared, prov, spec);
  } else if(spec.id == "gate") {
    run_gate(out, prepared, spec);
  } else if(spec.id == "phase_noise") {
    run_phase_noise(out, prepared, prov, how.mode, spec, *how.previous);
  } else if(spec.id == "sem") {
    run_sem(out, prepared, prov, spec);
  } else if(spec.id == "spurious") {
    run_spurious(out, prepared, prov, spec, how.excursion, *how.previous);
  } else { // am; check() refuses any other id
    out.unit = "%";
    run_am(out, prepared);
  }
}

} // namespace

MeasurementResult evaluate_measurement(device::Frame const &frame, device::Schema const &schema, MeasurementSpec const &spec, TraceMode mode,
                                       double excursion, MeasurementResult const *previous) {
  MeasurementResult const none{};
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
  if(spec.id == "filter") {
    run_filter(out, frame, spec);
    return out;
  }
  if(spec.id == "compression") {
    run_compression(out, frame, spec);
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
  if(spec.id == "channel_power" || spec.id == "aclr" || spec.id == "cnr" || spec.id == "noise_figure") {
    set_noise_bandwidth(out, prepared, *prov.rbw, prov.enbw_ratio);
  }
  run_measurement(out, prepared, prov, spec,
                  {.mode = mode, .excursion = excursion, .x_unit = frame.x.unit, .previous = previous != nullptr ? previous : &none});
  return out;
}

} // namespace rfbench::measure
