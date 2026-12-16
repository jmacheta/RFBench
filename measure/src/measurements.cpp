// The measurements of doc/measurement.md#measurements: the seven kinds the server computes from the processed
// frame's first channel, and the settings check of doc/protocol.md#layer-2.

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

// The bounds of the settings the protocol carries (doc/protocol.md#layer-2).
constexpr std::size_t max_adjacent = 4;
constexpr std::uint32_t min_harmonics = 2;
constexpr std::uint32_t max_harmonics = 10;
constexpr std::uint32_t min_peaks = 1;
constexpr std::uint32_t max_peaks = 100;

// The seven measurement ids (doc/measurement.md#measurements).
constexpr std::array<std::string_view, 7> measurement_ids{"channel_power", "aclr", "obw", "cnr", "harmonics", "toi",
                                                          "peak_table"};

// One channel prepared for the measurements: the x of every point, its level in the unit's dB scale and its linear
// power, with the frame's x extent.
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
 * The index of the highest point within ±window of an expected frequency, or the point nearest it when the window
 * holds none (doc/measurement.md#measurements).
 *
 * @param prepared the prepared channel
 * @param expected the frequency, in the frame's x unit
 * @param window the search half-width, in the frame's x unit
 *
 * @return the point's index
 */
std::size_t search_at(Prepared const &prepared, double expected, double window) {
  std::optional<std::size_t> best;
  for (auto [index, frequency] : enumerate(prepared.x)) {
    auto const point = static_cast<std::size_t>(index);
    if (std::abs(frequency - expected) > window) {
      continue;
    }
    if (!best.has_value() || prepared.level[point] > prepared.level[best.value()]) {
      best = point;
    }
  }
  if (best.has_value()) {
    return best.value();
  }
  auto const nearest = std::ranges::min_element(prepared.x, {}, [expected](double value) { return std::abs(value - expected); });
  return static_cast<std::size_t>(nearest - prepared.x.begin());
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
 * The channel power (doc/measurement.md#measurements): the power of the window's points and the density per Hz.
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
 * The ACLR (doc/measurement.md#measurements): the main channel's power and the power and ratio of every adjacent
 * channel's two sides.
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
 * The OBW of the whole frame (doc/measurement.md#measurements): the x % power edges from the two running sums, or
 * the x dB down edges interpolated from the highest point.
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
 * The CNR (doc/measurement.md#measurements): the carrier power, the noise band's power and density, and C/N and
 * C/N0 in dB.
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
 * The harmonics and THD (doc/measurement.md#measurements): the fundamental by peak search or as given, every
 * harmonic searched at n · f0, and the THD of the harmonics in the span.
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
    fundamental_at = search_at(prepared, fundamental, spec.window);
  } else {
    fundamental_at = highest_of(prepared);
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
    std::size_t const point = search_at(prepared, expected, spec.window);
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
 * One IM3 product of the TOI and its side's third-order intercept (doc/measurement.md#measurements).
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
  std::size_t const point = search_at(prepared, expected, spec.window);
  side.x = prepared.x[point];
  side.power = from_db(prepared.level[point], prepared.scale);
  side.toi = from_db(tone_level + ((tone_level - prepared.level[point]) / 2), prepared.scale);
}

/**
 * The TOI (doc/measurement.md#measurements): the two tones — given or the two highest peaks — the IM3 products at
 * 2f1 − f2 and 2f2 − f1 and the TOI per side and their mean.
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
      std::size_t const point = search_at(prepared, frequency, spec.window);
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
    out.warnings.emplace_back("both IM3 products are outside span");
    return;
  }
  out.value = std::ranges::fold_left(sides, 0.0, std::plus<>()) / static_cast<double>(sides.size());
}

/**
 * The peak table (doc/measurement.md#measurements): the local maxima that stand out by the excursion and reach the
 * threshold, the first `peaks` of them, highest first.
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
 * The ACLR settings' checks (doc/protocol.md#layer-2).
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
 * The OBW settings' checks (doc/protocol.md#layer-2).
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
 * The CNR settings' checks (doc/protocol.md#layer-2).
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
 * The window check of harmonics and toi (doc/protocol.md#layer-2).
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
 * The harmonics' count check (doc/protocol.md#layer-2).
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
 * The TOI settings' checks (doc/protocol.md#layer-2).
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
 * The peak table's count check (doc/protocol.md#layer-2).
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

} // namespace

std::optional<std::string> check_measurement(MeasurementSpec const &spec) {
  if (std::ranges::find(measurement_ids, std::string_view{spec.id}) == measurement_ids.end()) {
    return "measurement is not channel_power, aclr, obw, cnr, harmonics, toi or peak_table";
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
    prepared.level.push_back(to_db(value, prepared.scale));
    prepared.power.push_back(to_power(value, prepared.scale));
  }
  if (prepared.x.empty()) {
    out.warnings.emplace_back("the channel holds no points");
    return out;
  }
  auto const [low, high] = std::ranges::minmax(prepared.x);
  prepared.x_min = low;
  prepared.x_max = high;
  Provenance prov = provenance_inputs(frame, schema);
  prov.detector = detector_of(frame, schema, channel.id);
  if (!prov.rbw.has_value()) {
    out.warnings.emplace_back("no RBW in the provenance");
    return out;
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
  } else { // peak_table; check() refuses any other id
    run_peak_table(out, prepared, spec, excursion);
  }
  return out;
}

} // namespace rfbench::measure