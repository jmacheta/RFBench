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

std::optional<LineState> line_state(std::optional<double> margin, double within, std::optional<LineState> before) {
  if(!margin) {
    return std::nullopt;
  }
  auto const state_of = [within](double value) {
    if(value < 0) {
      return LineState::fail;
    }
    return value < within ? LineState::close : LineState::pass;
  };
  LineState const now = state_of(*margin);
  if(!before || now >= *before) {
    return now;
  }
  double const hold = within > 0 ? 1 : 0;
  return std::min(state_of(*margin - hold), *before);
}

std::string_view line_state_name(LineState state) {
  constexpr std::array<std::string_view, 3> names{"pass", "close", "fail"};
  return names[static_cast<std::size_t>(state)];
}

namespace {

struct Band {
  double power = 0;
  double sum = 0; // of the points as read
  std::size_t count = 0;
};

/** The power as the integral over the cells; the sum and the count of the points in the window for a density. */
Band band_of(Prepared const &prepared, double edge_low, double edge_high) {
  Band band;
  for(auto [position, frequency] : enumerate(prepared.x)) {
    if(frequency < edge_low || frequency > edge_high) {
      continue;
    }
    band.sum += prepared.power[static_cast<std::size_t>(position)];
    ++band.count;
  }
  if(band.count != 0) {
    band.power = Integrated{prepared, {.integration = 0, .noise = prepared.noise_bandwidth}}.linear({.low = edge_low, .high = edge_high});
  }
  return band;
}

/** A part of a band has no power to compare. */
bool covers(Prepared const &prepared, double edge_low, double edge_high) {
  double const slack = (prepared.x_max - prepared.x_min) / static_cast<double>(std::max<std::size_t>(prepared.x.size() - 1, 1)) / 2;
  return edge_low >= prepared.x_min - slack && edge_high <= prepared.x_max + slack;
}

// The channel window of the settings.
Interval window_of(MeasurementSpec const &spec) { return {.from = number_of_field(spec, "start"), .to = number_of_field(spec, "stop")}; }

Interval around(double centre, double width) { return {.from = centre - (width / 2), .to = centre + (width / 2)}; }

} // namespace

bool window_covered(MeasurementResult &out, Prepared const &prepared, Interval window) {
  // An end point stands for a whole spacing.
  double const spacing = spacing_of(prepared);
  bool const whole = window.from >= prepared.x_min - spacing && window.to <= prepared.x_max + spacing;
  if(!whole) {
    out.warnings.emplace_back("the window is partly outside the span");
  }
  return whole;
}

namespace {

// An IM3 product or harmonic this far above the noise reads at most 0.5 dB high.
constexpr double clear_of_noise_db = 10;

bool resolved(Noise const &noise, double level, bool held) {
  double const slack = held ? hold_db : 0;
  return level > noise.top - slack && level >= noise.floor + clear_of_noise_db - slack;
}

/** How far a peak's place wanders between frames: two points or the RBW. */
double near_of(MeasurementInput const &input) { return std::max(2 * spacing_of(input.prepared), input.prov.rbw.value_or(0)); }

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
    // Of equal levels the nearest.
    auto const better = [&](std::size_t other) {
      return prepared.level[point] > prepared.level[other] ||
             (prepared.level[point] == prepared.level[other] && std::abs(frequency - expected) < std::abs(prepared.x[other] - expected));
    };
    if(!best.has_value() || better(best.value())) {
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

} // namespace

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

std::size_t zero_line(std::vector<double> const &freqs, std::vector<double> const &levels) {
  constexpr double near_db = 3; // of the noise: the line ends there, or in the valley before a signal
  constexpr double rise_db = 6;
  if(freqs.size() < 2 || freqs[0] < 0 || freqs[0] > freqs[1] - freqs[0]) {
    return 0;
  }
  double const floor = noise_of(levels).floor;
  if(!std::isfinite(floor)) {
    return 0;
  }
  std::size_t lowest = 0;
  for(std::size_t point = 0; point < levels.size() && levels[lowest] > floor + near_db; ++point) {
    if(levels[point] >= levels[lowest] + rise_db) {
      break;
    }
    lowest = levels[point] < levels[lowest] ? point : lowest;
  }
  return lowest;
}

std::vector<Point> placed_before(MeasurementResult const &previous, std::string_view id) {
  std::vector<Point> out;
  for(std::size_t place = 1;; ++place) {
    Row const *const row = find_row(previous, std::format("{}{}", id, place));
    if(row == nullptr) {
      return out;
    }
    if(row->x.has_value()) {
      out.push_back({.x = *row->x, .y = row->value.value_or(0)});
    }
  }
}

std::vector<Window> windows_of(Limit const &limit, Placement at_place) {
  auto const [centre, width] = at_place;
  if(limit.from == "zero") {
    return {{.low = limit.start, .high = limit.stop}};
  }
  double const unit = limit.from == "width" ? width : 1;
  std::vector<Window> out;
  if(limit.side != "upper") {
    out.push_back({.low = centre - (limit.stop * unit), .high = centre - (limit.start * unit)});
  }
  if(limit.side != "lower") {
    out.push_back({.low = centre + (limit.start * unit), .high = centre + (limit.stop * unit)});
  }
  // From the carrier itself both sides are one window.
  if(out.size() == 2 && limit.start == 0) {
    return {{.low = out[0].low, .high = out[1].high}};
  }
  return out;
}

std::vector<Interval> reads_window(MeasurementSpec const &spec, MeasurementInput const & /*input*/) { return {window_of(spec)}; }

std::vector<Interval> reads_aclr(MeasurementSpec const &spec, MeasurementInput const & /*input*/) {
  Interval const main = window_of(spec);
  std::vector<Interval> out{main};
  double const centre = (main.from + main.to) / 2;
  for(auto const &band : spec.fields.value("adjacent", nlohmann::json::array())) {
    double const offset = band.value("offset", 0.0);
    double const bandwidth = band.value("bandwidth", 0.0);
    out.push_back(around(centre - offset, bandwidth));
    out.push_back(around(centre + offset, bandwidth));
  }
  return out;
}

std::vector<Interval> reads_cnr(MeasurementSpec const &spec, MeasurementInput const & /*input*/) {
  Interval const main = window_of(spec);
  return {main, around(((main.from + main.to) / 2) + number_of_field(spec, "noise_offset"), number_of_field(spec, "noise_bandwidth"))};
}

std::vector<Interval> reads_gate(MeasurementSpec const &spec, MeasurementInput const &input) {
  return {{.from = optional_field(spec, "gate_start").value_or(input.prepared.x_min),
           .to = optional_field(spec, "gate_stop").value_or(input.prepared.x_max)}};
}

void run_channel_power(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  Interval const window = window_of(spec);
  out.art.bands.push_back(window);
  Band const band = band_of(prepared, window.from, window.to);
  if(band.count == 0) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  out.value = from_power(band.power, prepared.scale);
  // A density over the whole window would count what was not swept as silent.
  bool const whole = window_covered(out, prepared, window);
  if(whole && window.to > window.from) {
    row_of(out, "density").value = (10.0 * std::log10(band.power)) - (10.0 * std::log10(window.to - window.from));
  }
  if(auto const limit = optional_field(spec, "limit"); limit.has_value()) {
    Row &row = row_of(out, "limit");
    row.value = out.value;
    row.limit = limit;
    row.margin = to_db(*limit, prepared.scale) - to_db(*out.value, prepared.scale);
    row.partial = !whole;
  }
}

void run_aclr(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  Interval const window = window_of(spec);
  nlohmann::json const bands = spec.fields.value("adjacent", nlohmann::json::array());
  out.unit = "dBc";
  out.art.bands.push_back(window);
  double const centre = (window.from + window.to) / 2;
  for(auto const &band_spec : bands) {
    double const offset = band_spec.value("offset", 0.0);
    double const bandwidth = band_spec.value("bandwidth", 0.0);
    out.art.bands.push_back(around(centre - offset, bandwidth));
    out.art.bands.push_back(around(centre + offset, bandwidth));
  }
  Band const main = band_of(prepared, window.from, window.to);
  if(main.count == 0) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  row_of(out, "channel_power").value = from_power(main.power, prepared.scale);
  bool const whole = window_covered(out, prepared, window);
  // A band the sweep does not hold as a whole counts as empty.
  auto const side = [&prepared](Interval part) { return covers(prepared, part.from, part.to) ? band_of(prepared, part.from, part.to) : Band{}; };
  for(std::size_t place = 0; place < bands.size(); ++place) {
    nlohmann::json const &band_spec = bands[place];
    double const offset = band_spec.value("offset", 0.0);
    double const bandwidth = band_spec.value("bandwidth", 0.0);
    bool const relative = band_spec.value("unit", std::string{"dBc"}) == "dBc";
    bool outside = false;
    for(auto const &[name, sign] : {std::pair{"lower", -1.0}, std::pair{"upper", 1.0}}) {
      Band const part = side(around(centre + (sign * offset), bandwidth));
      Row &power = row_of(out, std::format("a{}_{}", place + 1, name));
      Row &ratio = row_of(out, std::format("a{}_{}_rel", place + 1, name));
      Row &limited = relative ? ratio : power;
      if(auto const found = band_spec.find("limit"); found != band_spec.end() && found->is_number()) {
        limited.limit = found->get<double>();
      }
      if(part.count == 0) {
        outside = true;
        power.reason = "outside the span";
        ratio.reason = "outside the span";
        continue;
      }
      power.value = from_power(part.power, prepared.scale);
      ratio.value = 10.0 * std::log10(part.power / main.power);
      out.value = std::max(out.value.value_or(*ratio.value), *ratio.value);
      if(relative && !whole) {
        ratio.partial = true;
        ratio.reason = "window partly outside span";
      } else if(limited.limit.has_value()) {
        limited.margin = relative ? *limited.limit - *ratio.value : to_db(*limited.limit, prepared.scale) - to_db(*power.value, prepared.scale);
      }
    }
    if(outside) {
      out.warnings.emplace_back(std::format("adjacent channel A{} is outside the span", place + 1));
    }
  }
}

std::pair<std::optional<double>, std::optional<double>> occupied_edges(Prepared const &prepared, double percent) {
  Integrated const sums{prepared, {.integration = 0, .noise = 1}};
  double const total = sums.running.back();
  double const share = (100.0 - percent) / 200.0 * total;
  if(!(share > 0)) {
    return {};
  }
  return {sums.reaching(share), sums.reaching(total - share)};
}

std::pair<std::optional<double>, std::optional<double>> edges_below_peak(Prepared const &prepared, double down) {
  std::optional<double> lower;
  std::optional<double> upper;
  if(prepared.level.empty()) {
    return {lower, upper};
  }
  double const threshold = prepared.level[highest_of(prepared)] - down;
  auto const reaches = [threshold](double level) { return level >= threshold; };
  auto const first = static_cast<std::size_t>(std::ranges::find_if(prepared.level, reaches) - prepared.level.begin());
  auto const last = prepared.level.size() - 1 -
                    static_cast<std::size_t>(std::ranges::find_if(prepared.level | std::views::reverse, reaches) - prepared.level.rbegin());
  if(first > 0 && first < prepared.level.size() && std::isfinite(prepared.level[first - 1])) {
    lower = crossing(prepared, first, first - 1, threshold);
  }
  if(last + 1 < prepared.level.size() && std::isfinite(prepared.level[last + 1])) {
    upper = crossing(prepared, last, last + 1, threshold);
  }
  return {lower, upper};
}

/** From two running sums, or interpolated from the highest point. */
void run_obw(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  out.unit = input.frame.x.unit;
  std::optional<double> lower;
  std::optional<double> upper;
  if(choice_of_field(spec, "mode") == "db_down") {
    double const down = number_of_field(spec, "db_down");
    std::size_t const peak = highest_of(prepared);
    double const threshold = prepared.level[peak] - down;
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
      out.warnings.emplace_back(std::format("the level does not fall {} dB on the lower side", down));
    }
    if(!upper.has_value()) {
      out.warnings.emplace_back(std::format("the level does not fall {} dB on the upper side", down));
    }
  } else {
    std::tie(lower, upper) = occupied_edges(prepared, number_of_field(spec, "percent"));
  }
  if(!lower.has_value() || !upper.has_value()) {
    return;
  }
  double const width = upper.value() - lower.value();
  double const centre = (lower.value() + upper.value()) / 2;
  out.value = width;
  row_of(out, "lower").value = lower;
  row_of(out, "upper").value = upper;
  row_of(out, "centre").value = centre;
  row_of(out, "offset").value = centre - ((prepared.x_min + prepared.x_max) / 2);
  out.art.lines = {*lower, *upper};
  if(auto const limit = optional_field(spec, "limit"); limit.has_value()) {
    Row &row = row_of(out, "limit");
    row.value = width;
    row.limit = limit;
    row.margin = *limit - width;
    row.hold = spacing_of(prepared);
  }
}

void run_cnr(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  Provenance const &prov = input.prov;
  out.unit = "dB";
  Interval const window = window_of(spec);
  Interval const noise_window =
      around(((window.from + window.to) / 2) + number_of_field(spec, "noise_offset"), number_of_field(spec, "noise_bandwidth"));
  out.art.bands = {window, noise_window};
  Band const carrier = band_of(prepared, window.from, window.to);
  if(carrier.count == 0) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  Band const noise = band_of(prepared, noise_window.from, noise_window.to);
  if(noise.count == 0 || !covers(prepared, noise_window.from, noise_window.to)) {
    out.warnings.emplace_back("the noise band is outside the span");
    return;
  }
  window_covered(out, prepared, window);
  row_of(out, "carrier").value = from_power(carrier.power, prepared.scale);
  row_of(out, "noise").value = from_power(noise.power, prepared.scale);
  auto const correction = noise_correction(prov, input.mode, out.warnings);
  if(!correction.has_value()) {
    return;
  }
  // The correction is for the level of one sample; the mean power of several needs none.
  bool const mean_of_samples = prov.detector == "sample" && noise.count > 1;
  double const density =
      (10.0 * std::log10(noise.sum / static_cast<double>(noise.count) / prepared.noise_bandwidth)) + (mean_of_samples ? 0.0 : correction.value());
  row_of(out, "density").value = density;
  if(window.to <= window.from) {
    out.warnings.emplace_back("the carrier window holds no bandwidth");
    return;
  }
  double const cn0 = (10.0 * std::log10(carrier.power)) - density;
  row_of(out, "cn0").value = cn0;
  out.value = cn0 - (10.0 * std::log10(window.to - window.from));
}

/** The receiver's input ends in 50 ohm at room temperature, or what stands before it does. */
void run_noise_figure(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  constexpr double thermal_density = -173.975; // kT at 290 K, dBm/Hz
  Prepared const &prepared = input.prepared;
  Provenance const &prov = input.prov;
  Interval const window = window_of(spec);
  out.art.bands.push_back(window);
  bool const in_dbm = out.unit == "dBm";
  out.unit = "dB";
  if(!in_dbm) {
    out.warnings.emplace_back("needs a level in dBm");
    return;
  }
  Band const noise = band_of(prepared, window.from, window.to);
  if(noise.count == 0) {
    out.warnings.emplace_back("no points in the window");
    return;
  }
  auto const correction = noise_correction(prov, input.mode, out.warnings);
  if(!correction.has_value()) {
    return;
  }
  bool const mean_of_samples = prov.detector == "sample" && noise.count > 1;
  double const density =
      (10.0 * std::log10(noise.sum / static_cast<double>(noise.count) / prepared.noise_bandwidth)) + (mean_of_samples ? 0.0 : correction.value());
  row_of(out, "density").value = density;
  double const gain = number_of_field(spec, "gain");
  double const whole = density - gain - thermal_density;
  if(auto const receiver = optional_field(spec, "receiver_nf"); !receiver.has_value()) {
    out.value = whole;
  } else {
    double const factor = std::pow(10, whole / 10) - ((std::pow(10, *receiver / 10) - 1) / std::pow(10, gain / 10));
    if(factor > 0) {
      out.value = 10 * std::log10(factor);
    }
  }
  if(out.value.value_or(-1) < 0) {
    out.warnings.emplace_back("below the noise of 50 ohm: check the level calibration and the gain");
  }
}

namespace {

/** The highest point; the one of the frame before while it is about as high. */
std::size_t fundamental_of(Prepared const &prepared, MeasurementResult const &previous, double near) {
  std::size_t const highest = highest_of(prepared);
  Row const *const before = find_row(previous, "f0");
  if(before == nullptr || !before->value.has_value() || !before->x.has_value()) {
    return highest;
  }
  auto const held = search_at(prepared, *before->x, near);
  return held.has_value() && prepared.level[*held] >= prepared.level[highest] - hold_db ? *held : highest;
}

} // namespace

void run_harmonics(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  double const window = number_of_field(spec, "window");
  Row &fundamental_row = row_of(out, "f0");
  std::size_t fundamental_at = 0;
  double fundamental = 0;
  if(auto const given = optional_field(spec, "fundamental"); given.has_value()) {
    fundamental = *given;
    fundamental_row.x = fundamental;
    if(!in_span(prepared, fundamental)) {
      out.warnings.emplace_back("the fundamental is outside span");
      return;
    }
    auto const found = search_at(prepared, fundamental, std::max(window, spacing_of(prepared) / 2));
    if(!found.has_value()) {
      out.warnings.emplace_back("the trace has no value at the fundamental");
      return;
    }
    fundamental_at = found.value();
  } else {
    fundamental_at = fundamental_of(prepared, input.previous, near_of(input));
    if(gap_at(prepared, fundamental_at)) {
      out.warnings.emplace_back("the trace has no value at the fundamental");
      return;
    }
    fundamental = prepared.x[fundamental_at];
  }
  fundamental_row.x = fundamental;
  double const fundamental_level = prepared.level[fundamental_at];
  Noise const noise = noise_of(prepared.level);
  if(!resolved(noise, fundamental_level, held_value(input.previous, "f0"))) {
    out.warnings.emplace_back("no signal above the noise");
    return;
  }
  out.value = from_db(fundamental_level, prepared.scale);
  fundamental_row.value = out.value;
  out.art.marks.push_back({.x = fundamental, .y = *out.value, .label = "f0"});
  double thd_power = 0;
  bool any = false;
  auto const harmonics = static_cast<std::uint32_t>(number_of_field(spec, "count"));
  for(std::uint32_t n = min_harmonics; n <= harmonics; ++n) {
    double const expected = static_cast<double>(n) * fundamental;
    std::string const id = std::format("h{}", n);
    Row &row = row_of(out, id);
    if(!in_span(prepared, expected)) {
      row.reason = "outside span";
      continue;
    }
    // The fundamental is known to half a spacing, its harmonic to n times that.
    auto const found = search_at(prepared, expected, std::max(window, static_cast<double>(n) * spacing_of(prepared) / 2));
    if(!found.has_value()) {
      row.reason = "no value";
      continue;
    }
    std::size_t const point = found.value();
    row.x = prepared.x[point];
    row.value = prepared.level[point] - fundamental_level;
    Row const *const before = find_row(input.previous, id);
    bool const held = before != nullptr && before->value.has_value() && before->bound == Bound::none;
    if(resolved(noise, prepared.level[point], held)) {
      thd_power += std::pow(10.0, *row.value / 10.0);
    } else {
      row.bound = Bound::max;
      row.x = expected; // not where the noise happened to be highest
    }
    any = true;
    out.art.marks.push_back({.x = *row.x, .y = from_db(prepared.level[point], prepared.scale), .label = std::format("H{}", n)});
  }
  if(!any) {
    out.warnings.emplace_back("no harmonics in the span");
    return;
  }
  if(!(thd_power > 0)) {
    out.warnings.emplace_back("the harmonics are in the noise");
    return;
  }
  row_of(out, "thd_percent").value = 100.0 * std::sqrt(thd_power);
  row_of(out, "thd_db").value = 10.0 * std::log10(thd_power);
}

namespace {

// The level is in the unit's dB scale.
struct Tone {
  double x = 0;
  double level = 0;
};

// What both IM3 sides are read against.
struct Intermod {
  MeasurementInput const &input; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): a view for one call
  Noise noise;
  double window = 0;
};

// One IM3 product: "lower" or "upper", where it is expected, and the tone's level on that side.
struct Side {
  std::string name;
  double expected = 0;
  double tone_level = 0;
};

void run_toi_side(MeasurementResult &out, Intermod const &intermod, Side const &side) {
  auto const &[name, expected, tone_level] = side;
  Prepared const &prepared = intermod.input.prepared;
  Row &product = row_of(out, "im3_" + name);
  Row &intercept = row_of(out, "toi_" + name);
  auto const refuse = [&](char const *why) {
    product.reason = why;
    intercept.reason = why;
  };
  if(!in_span(prepared, expected)) {
    refuse("outside span");
    return;
  }
  // 2f1 − f2 is known to one and a half spacings.
  auto const found = search_at(prepared, expected, std::max(intermod.window, 1.5 * spacing_of(prepared)));
  if(!found.has_value()) {
    refuse("no value");
    return;
  }
  std::size_t const point = found.value();
  Row const *const before = find_row(intermod.input.previous, intercept.id);
  bool const held = before != nullptr && before->value.has_value() && before->bound == Bound::none;
  bool const bound = !resolved(intermod.noise, prepared.level[point], held);
  product.x = bound ? expected : prepared.x[point];
  // A dip of the noise is no product that low.
  double const level = bound ? std::max(prepared.level[point], intermod.noise.floor) : prepared.level[point];
  product.value = from_db(level, prepared.scale);
  product.bound = bound ? Bound::max : Bound::none;
  intercept.value = from_db(tone_level + ((tone_level - level) / 2), prepared.scale);
  intercept.bound = bound ? Bound::min : Bound::none;
  out.art.marks.push_back({.x = *product.x, .y = *product.value, .label = "IM3"});
}

/** The two tones given, or the two highest peaks that stand out by the excursion; nullopt with the reason in `out`. */
std::optional<std::array<Tone, 2>> tones_of(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input, double window) {
  Prepared const &prepared = input.prepared;
  std::array<Tone, 2> tones;
  auto const first = optional_field(spec, "tone1");
  auto const second = optional_field(spec, "tone2");
  if(first.has_value() && second.has_value()) {
    std::array<double, 2> const given{*first, *second};
    for(auto [position, frequency] : enumerate(given)) {
      if(!in_span(prepared, frequency)) {
        out.warnings.emplace_back(std::format("the tone at {} is outside span", frequency));
        return std::nullopt;
      }
      auto const found = search_at(prepared, frequency, window);
      if(!found.has_value()) {
        out.warnings.emplace_back(std::format("the trace has no value at the tone at {}", frequency));
        return std::nullopt;
      }
      std::size_t const point = found.value();
      tones[static_cast<std::size_t>(position)] = Tone{.x = prepared.x[point], .level = prepared.level[point]};
    }
  } else {
    auto found = peaks_of(prepared.level);
    bool const several = found.size() >= 2;
    double const excursion = std::max(input.excursion - (held_value(input.previous, "tone1") ? hold_db : 0), 0.0);
    std::erase_if(found, [&](Peak const &peak) { return !stands_out(prepared.level, peak, excursion); });
    if(found.size() < 2) {
      out.warnings.emplace_back(several ? "no two tones above the noise" : "fewer than two peaks");
      return std::nullopt;
    }
    std::array<Peak, 2> const top{found[0], found[1]};
    for(auto [position, peak] : enumerate(top)) {
      tones[static_cast<std::size_t>(position)] = Tone{.x = prepared.x[(peak.first + peak.last) / 2], .level = peak.level};
    }
    std::ranges::sort(tones, {}, &Tone::x); // two equal tones must not swap from frame to frame
  }
  return tones;
}

} // namespace

/** IM3 products at 2f1 − f2 and 2f2 − f1. */
void run_toi(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  Intermod const intermod{.input = input, .noise = noise_of(prepared.level), .window = number_of_field(spec, "window")};
  auto const found_tones = tones_of(out, spec, input, intermod.window);
  if(!found_tones.has_value()) {
    return;
  }
  std::array<Tone, 2> const &tones = *found_tones;
  if(!resolved(intermod.noise, std::min(tones[0].level, tones[1].level), held_value(input.previous, "tone1"))) {
    out.warnings.emplace_back("no two tones above the noise");
    return;
  }
  for(auto const &[position, tone] : enumerate(tones)) {
    Row &row = row_of(out, std::format("tone{}", position + 1));
    row.x = tone.x;
    row.value = from_db(tone.level, prepared.scale);
    out.art.marks.push_back({.x = tone.x, .y = *row.value, .label = std::format("f{}", position + 1)});
  }
  Tone const &low = tones[0].x <= tones[1].x ? tones[0] : tones[1];
  Tone const &high = tones[0].x <= tones[1].x ? tones[1] : tones[0];
  run_toi_side(out, intermod, {.name = "lower", .expected = (2 * low.x) - high.x, .tone_level = low.level});
  run_toi_side(out, intermod, {.name = "upper", .expected = (2 * high.x) - low.x, .tone_level = high.level});
  auto const sides_of = [&out](Bound bound) {
    std::vector<double> found;
    for(auto const *id : {"toi_lower", "toi_upper"}) {
      Row const &side = row_of(out, id);
      if(side.value.has_value() && side.bound == bound) {
        found.push_back(*side.value);
      }
    }
    return found;
  };
  std::vector<double> sides = sides_of(Bound::none);
  if(sides.empty()) {
    sides = sides_of(Bound::min);
    out.bound = sides.empty() ? Bound::none : Bound::min;
  }
  if(sides.empty()) {
    bool const outside = row_of(out, "toi_lower").reason == "outside span" && row_of(out, "toi_upper").reason == "outside span";
    out.warnings.emplace_back(outside ? "both IM3 products are outside span" : "both IM3 products have no value");
    return;
  }
  out.value = std::ranges::fold_left(sides, 0.0, std::plus<>()) / static_cast<double>(sides.size());
}

void run_peak_table(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  double const near = near_of(input);
  auto const given = optional_field(spec, "threshold");
  double const threshold_db = given.has_value() ? to_db(*given, prepared.scale) : noise_of(prepared.level).top;
  if(std::isfinite(threshold_db)) {
    row_of(out, "threshold").value = from_db(threshold_db, prepared.scale);
  } else {
    row_of(out, "threshold").reason = "too few points";
  }
  std::vector<Point> const before = placed_before(input.previous, "p");
  std::vector<bool> taken(before.size());
  std::vector<Point> found;
  for(Peak const &peak : peaks_of(prepared.level)) {
    double const at_x = prepared.x[(peak.first + peak.last) / 2];
    bool const held = take(before, taken, at_x, near);
    // A threshold the user gave is kept to; the noise gate and the excursion hold what they let in.
    double const gate = threshold_db - (held && !given.has_value() ? hold_db : 0);
    if(peak.level >= gate && stands_out(prepared.level, peak, std::max(input.excursion - (held ? hold_db : 0), 0.0))) {
      found.push_back({.x = at_x, .y = from_db(peak.level, prepared.scale)});
    }
  }
  if(found.empty()) {
    out.warnings.emplace_back("no peaks above the threshold");
    return;
  }
  out.value = found.front().y;
  keep_order(found, before, near, [&prepared](Point const &entry) { return to_db(entry.y, prepared.scale); });
  auto const places = std::min(found.size(), static_cast<std::size_t>(number_of_field(spec, "peaks")));
  for(std::size_t place = 0; place < places; ++place) {
    Row &row = row_of(out, std::format("p{}", place + 1));
    row.x = found[place].x;
    row.value = found[place].y;
    out.art.marks.push_back({.x = found[place].x, .y = found[place].y, .label = std::format("P{}", place + 1)});
  }
}

namespace {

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

/** A power in 50 ohm of a field strength, or a window holding a point without a value. */
bool refused_for_chain(MeasurementResult &out, Method const &method, MeasurementSpec const &spec, MeasurementInput const &input) {
  Prepared const &prepared = input.prepared;
  if(out.unit == "dBµV/m" && method.power_50ohm) {
    out.warnings.emplace_back("a power in 50 ohm is not defined for a field strength in dBµV/m");
    return true;
  }
  if(method.skips_gaps) {
    if(std::ranges::any_of(prepared.power, [](double power) { return std::isnan(power); })) {
      out.warnings.emplace_back("points without a value are skipped");
    }
    return false;
  }
  std::vector<Interval> const read =
      method.reads == nullptr ? std::vector<Interval>{{.from = prepared.x_min, .to = prepared.x_max}} : method.reads(spec, input);
  for(std::size_t point = 0; point < prepared.x.size(); ++point) {
    double const at_x = prepared.x[point];
    if(gap_at(prepared, point) && std::ranges::any_of(read, [at_x](Interval const &part) { return at_x >= part.from && at_x <= part.to; })) {
      out.warnings.emplace_back("the trace has points without a value");
      return true;
    }
  }
  return false;
}

/** The first channel as levels and powers, and what the method needs of the frame; false with the reason in `out`. */
bool prepare(MeasurementResult &out, Method const &method, MeasurementSpec const &spec, device::Schema const &schema, MeasurementInput &input) {
  device::Frame const &frame = input.frame;
  device::Channel const &channel = frame.channels.front();
  Prepared &prepared = input.prepared;
  auto const *values = std::get_if<std::vector<float>>(&channel.data);
  if(values == nullptr) {
    out.warnings.emplace_back("not a real channel");
    return false;
  }
  prepared.scale = scale_of(channel.unit);
  if(prepared.scale == Scale::plain) {
    out.warnings.emplace_back("not a power unit");
    return false;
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
    return false;
  }
  auto const [low, high] = std::ranges::minmax(prepared.x);
  prepared.x_min = low;
  prepared.x_max = high;
  if(refused_for_chain(out, method, spec, input)) {
    return false;
  }
  input.prov = provenance_inputs(frame, schema);
  input.prov.detector = detector_of(frame, schema, channel.id);
  if(!input.prov.rbw.has_value()) {
    out.warnings.emplace_back("no RBW in the provenance");
    return false;
  }
  // The zero-span measurements read a zero-span frame (x in s), every other one a spectrum.
  bool const zero_span = method.data == "zero_span";
  if(zero_span != (frame.x.unit == "s")) {
    out.warnings.emplace_back(zero_span ? "not a zero span" : "not a spectrum");
    return false;
  }
  if(!zero_span) {
    auto const line = static_cast<std::ptrdiff_t>(zero_line(prepared.x, prepared.level));
    std::fill_n(prepared.level.begin(), line, -std::numeric_limits<double>::infinity());
    std::fill_n(prepared.power.begin(), line, 0.0);
  }
  if(method.noise_bandwidth) {
    set_noise_bandwidth(out, prepared, *input.prov.rbw, input.prov.enbw_ratio);
  }
  return true;
}

/** Less than `hold` inside the limit only what passed before passes, so that a level at the limit does not flicker. */
void judge(Row &row, Row const *before) {
  if(!row.margin.has_value()) {
    return;
  }
  if(*row.margin >= 0 && *row.margin < row.hold && before != nullptr && before->margin.has_value() && before->passed != true) {
    row.passed = before->passed;
    return;
  }
  bool const passed = *row.margin >= 0;
  // A bound, or a part that was not seen, decides one way only.
  bool const open = passed ? row.bound == Bound::min || row.partial : row.bound == Bound::max;
  row.passed = open ? std::nullopt : std::optional{passed};
}

/** False with any failure, true when everything judged passes, none otherwise. */
std::optional<bool> overall(std::vector<Row> const &rows) {
  bool judged = false;
  bool open = false;
  for(Row const &row : rows) {
    if(!row.limit.has_value() && !row.margin.has_value() && !row.passed.has_value()) {
      continue;
    }
    if(row.passed == false) {
      return false;
    }
    judged = true;
    open = open || !row.passed.has_value();
  }
  return judged && !open ? std::optional{true} : std::nullopt;
}

/** Of a judged row. */
LineState state_of(Row const &row, Row const *before) {
  if(row.passed == false) {
    return LineState::fail;
  }
  auto const near = line_state(row.margin, row.unit.starts_with("dB") ? line_close_db : 0, before == nullptr ? std::nullopt : before->state);
  return near == LineState::close ? LineState::close : LineState::pass;
}

/** Units filled in, verdicts judged, and a reason wherever there is no value. */
void finish(MeasurementResult &out, std::string const &channel_unit, std::string const &x_unit, MeasurementResult const &previous) {
  std::string said;
  for(auto const &warning : out.warnings) {
    said += (said.empty() ? "" : "; ") + warning;
  }
  if(out.value.has_value() && !std::isfinite(*out.value)) {
    out.value.reset();
  }
  if(!out.value.has_value() && out.reason.empty()) {
    out.reason = said.empty() ? "no value" : said;
  }
  for(Row &row : out.rows) {
    if(row.unit == "level") {
      row.unit = channel_unit;
    } else if(row.unit == "x") {
      row.unit = x_unit;
    } else if(row.unit == "density") {
      row.unit = density_unit(channel_unit);
    }
    if(row.x.has_value() && row.x_unit.empty()) {
      row.x_unit = x_unit;
    }
    if(row.value.has_value() && !std::isfinite(*row.value)) {
      row.value.reset();
    }
    Row const *const before = find_row(previous, row.id);
    judge(row, before);
    if(row.passed.has_value()) {
      row.state = state_of(row, before);
    }
    if(!row.value.has_value() && row.reason.empty() && !row.quiet) {
      row.reason = said.empty() ? "no value" : said;
    }
  }
  out.passed = overall(out.rows);
}

} // namespace

MeasurementResult evaluate_measurement(device::Frame const &frame, device::Schema const &schema, MeasurementSpec const &spec, TraceMode mode,
                                       double excursion, MeasurementResult const *previous) {
  MeasurementResult const none{};
  MeasurementResult out{.id = spec.id};
  Method const *const method = method_of(spec.id);
  if(method == nullptr) {
    out.reason = "no such measurement";
    return out;
  }
  out.label = method->headline;
  out.rows = method->rows(spec);
  MeasurementInput input{
      .frame = frame, .prepared = {}, .prov = {}, .mode = mode, .excursion = excursion, .previous = previous != nullptr ? *previous : none};
  std::string channel_unit;
  if(frame.channels.empty()) {
    out.warnings.emplace_back("the stream has no channel");
  } else {
    channel_unit = frame.channels.front().unit;
    out.unit = channel_unit;
    if(method->channels || prepare(out, *method, spec, schema, input)) {
      method->run(out, spec, input);
    }
  }
  finish(out, channel_unit, frame.x.unit, input.previous);
  return out;
}

} // namespace rfbench::measure
