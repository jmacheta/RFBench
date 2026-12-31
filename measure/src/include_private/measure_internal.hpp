#ifndef RFBENCH_MEASURE_INTERNAL_HPP
#define RFBENCH_MEASURE_INTERNAL_HPP

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/measure/levels.hpp"
#include "rfbench/measure/measure.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::measure {

using std::views::enumerate;
using std::views::iota;

// dBµV across 50 Ω
inline constexpr double dbuv_per_dbm = 106.99;

/** dB to add to a level (as to_db reads it) for dBµV; nullopt for a unit that is no voltage or power. */
[[nodiscard]] std::optional<double> to_dbuv(std::string_view unit);

struct TraceMath {
  char op = '-';           // - + * /
  std::size_t trace = 0;   // its index
  std::uint8_t memory = 0; // of that trace; 0: the trace itself
};

/** "<op>T<n>" or "<op>T<n>M<k>"; nullopt for any other text. */
[[nodiscard]] std::optional<TraceMath> parse_math(std::string_view text);

inline constexpr std::uint32_t min_harmonics = 2;

// A dB unit, watts, volts, or plain values without a power.
enum class Scale : std::uint8_t { db, watt, volt, plain };

inline Scale scale_of(std::string_view unit) {
  if(unit.starts_with("dB")) {
    return Scale::db;
  }
  if(unit == "W") {
    return Scale::watt;
  }
  if(unit == "V") {
    return Scale::volt;
  }
  return Scale::plain;
}

/** Plain values pass through. */
inline double to_power(double value, Scale scale) {
  switch(scale) {
  case Scale::db:
    return std::pow(10.0, value / 10.0);
  case Scale::volt:
    return value * value;
  case Scale::watt:
  case Scale::plain:
    break;
  }
  return value;
}

inline double from_power(double power, Scale scale) {
  switch(scale) {
  case Scale::db:
    return 10.0 * std::log10(power);
  case Scale::volt:
    return std::sqrt(power);
  case Scale::watt:
  case Scale::plain:
    break;
  }
  return power;
}

/** The scale markers compare in; plain values pass through. */
inline double to_db(double value, Scale scale) {
  switch(scale) {
  case Scale::watt:
    return 10.0 * std::log10(value);
  case Scale::volt:
    return 20.0 * std::log10(std::abs(value));
  case Scale::db:
  case Scale::plain:
    break;
  }
  return value;
}

inline double from_db(double level, Scale scale) {
  switch(scale) {
  case Scale::watt:
    return std::pow(10.0, level / 10.0);
  case Scale::volt:
    return std::pow(10.0, level / 20.0);
  case Scale::db:
  case Scale::plain:
    break;
  }
  return level;
}

inline std::optional<std::size_t> first_channel(device::Frame const &frame, device::Id const &id) {
  auto const found = std::ranges::find(frame.channels, id, &device::Channel::id);
  if(found == frame.channels.end()) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(found - frame.channels.begin());
}

inline bool is_complex(device::Channel const &channel) { return std::holds_alternative<std::vector<std::complex<float>>>(channel.data); }

inline std::vector<double> x_values(device::Axis const &axis, std::size_t count) {
  if(auto const *points = std::get_if<std::vector<double>>(&axis.points); points != nullptr) {
    std::vector<double> out = *points;
    out.resize(count, out.empty() ? 0.0 : out.back());
    return out;
  }
  auto const &grid = std::get<device::Grid>(axis.points);
  double const step = count > 1 ? (grid.stop - grid.start) / static_cast<double>(count - 1) : 0.0;
  std::vector<double> out(count);
  for(auto [index, value] : enumerate(out)) {
    value = grid.start + (static_cast<double>(index) * step);
  }
  return out;
}

/** "" when the provenance carries none of the parameter's choices. */
inline std::string choice_tag_value(device::Parameter const &parameter, device::Frame const &frame) {
  auto const *const value = device::find_value(frame.provenance, parameter.id);
  if(value == nullptr || !std::holds_alternative<std::string>(*value)) {
    return {};
  }
  auto const choice = std::ranges::find(parameter.choices, std::get<std::string>(*value), &device::Choice::id);
  return choice == parameter.choices.end() ? std::string{} : choice->tag_value;
}

/** "" when the device has no such parameter or the provenance none of its choices. */
inline std::string tag_value_of(device::Frame const &frame, device::Schema const &schema, std::string_view tag) {
  auto const *const parameter = device::find_tagged(schema.parameters, tag);
  return parameter == nullptr ? std::string{} : choice_tag_value(*parameter, frame);
}

inline std::optional<double> number_of(device::Frame const &frame, device::Schema const &schema, std::string_view tag) {
  auto const *const parameter = device::find_tagged(schema.parameters, tag);
  if(parameter == nullptr) {
    return std::nullopt;
  }
  auto const *const value = device::find_value(frame.provenance, parameter->id);
  return value == nullptr ? std::nullopt : device::as_number(*value);
}

/** The channel's own `<id>.detector`, else the stream's `detector`; "" when the provenance carries neither. */
inline std::string detector_of(device::Frame const &frame, device::Schema const &schema, device::Id const &channel) {
  auto const *const own = device::find_parameter(schema.parameters, channel + ".detector");
  if(own != nullptr && own->tag == "spectrum.detector") {
    if(auto const tag_value = choice_tag_value(*own, frame); !tag_value.empty()) {
      return tag_value;
    }
  }
  return tag_value_of(frame, schema, "spectrum.detector");
}

/** The channel's `<id>.mode`, else the stream's; "" when the device has none. */
inline std::string device_mode_of(device::Frame const &frame, device::Schema const &schema, device::Id const &channel) {
  auto const *const own = device::find_parameter(schema.parameters, channel + ".mode");
  if(own != nullptr && own->tag == "spectrum.trace_mode") {
    return choice_tag_value(*own, frame);
  }
  return tag_value_of(frame, schema, "spectrum.trace_mode");
}

/** `detector` is per channel and replaced by detector_of at the marker. */
inline Provenance provenance_inputs(device::Frame const &frame, device::Schema const &schema) {
  return Provenance{.rbw = number_of(frame, schema, "spectrum.rbw"),
                    .enbw_ratio = number_of(frame, schema, "spectrum.enbw_ratio"),
                    .detector = tag_value_of(frame, schema, "spectrum.detector"),
                    .device_trace_mode = tag_value_of(frame, schema, "spectrum.trace_mode")};
}

/** Returns why they are refused. */
[[nodiscard]] std::optional<std::string> check_limits(std::vector<LimitSpec> const &limits, std::vector<MarkerSpec> const &markers,
                                                      std::vector<device::Id> const &channels);

/** `window` is the last frame's x range; without it the span rule is not checked. Returns why they are refused. */
[[nodiscard]] std::optional<std::string> check_ripple(std::vector<RippleTableSpec> const &tables,
                                                      std::optional<std::pair<double, double>> const &window);

inline std::size_t data_points(device::Channel const &channel) {
  if(auto const *values = std::get_if<std::vector<float>>(&channel.data); values != nullptr) {
    return values->size();
  }
  return std::get<std::vector<std::complex<float>>>(channel.data).size();
}

/** Not measured: NaN in the point, in either part of a complex one, or in its delay or unwrapped phase. */
inline bool has_no_value(device::Channel const &channel, std::size_t point, std::vector<double> const &levels = {})
    RFBENCH_PRE(point < data_points(channel)) {
  if(!levels.empty() && std::isnan(levels[point])) {
    return true;
  }
  if(auto const *values = std::get_if<std::vector<float>>(&channel.data); values != nullptr) {
    return std::isnan((*values)[point]);
  }
  auto const value = std::get<std::vector<std::complex<float>>>(channel.data)[point];
  return std::isnan(value.real()) || std::isnan(value.imag());
}

/** Of limit lines or ripple tables: a failure stands, a pass needs every one of them evaluated. */
template <typename Entry> std::optional<bool> overall_of(std::vector<Entry> const &entries) {
  if(std::ranges::any_of(entries, [](Entry const &one) { return one.evaluated && !one.passed; })) {
    return false;
  }
  return std::ranges::all_of(entries, &Entry::evaluated) ? std::optional{true} : std::nullopt;
}

/** group_delay from a phase already unwrapped. */
[[nodiscard]] std::vector<double> delay_of(std::vector<double> const &phase, std::vector<double> const &freqs, DelayAperture const &aperture);

/** +∞ for an SWR at |Γ| ≥ 1; nullopt for a non-finite one and for delay and unwrap, whose arrays the callers hold. */
[[nodiscard]] std::optional<double> format_level(std::complex<double> const &value, SFormat format);

/** What a `delay` (s) or an `unwrap` (°) line reads instead of the points; empty for any other format. */
[[nodiscard]] std::vector<double> format_levels(device::Channel const &channel, SFormat format, std::vector<double> const &freqs,
                                                DelayAperture const &aperture);

/** `levels` is the channel's format_levels; nullopt for a non-finite level. */
[[nodiscard]] std::optional<double> point_level(device::Channel const &channel, std::size_t index, SFormat format, std::vector<double> const &levels)
    RFBENCH_PRE(index < data_points(channel));

inline bool is_reflection_id(std::string_view id) { return id.size() == 3 && (id[0] == 's' || id[0] == 'S') && id[1] == id[2]; }

// A run of equal levels whose neighbours, or the trace edge, are lower.
struct Peak {
  std::size_t first = 0;
  std::size_t last = 0;
  double level = 0;
};

/** Highest first, then by x. */
inline std::vector<Peak> peaks_of(std::vector<double> const &levels) {
  std::vector<Peak> peaks;
  std::size_t const count = levels.size();
  std::size_t first = 0;
  while(first < count) {
    RFBENCH_ASSERT(!std::isnan(levels[first])); // -inf stands for no value
    std::size_t last = first;
    while(last + 1 < count && levels[last + 1] == levels[first]) {
      ++last;
    }
    double const level = levels[first];
    bool const left_lower = first == 0 || levels[first - 1] < level;
    bool const right_lower = last + 1 == count || levels[last + 1] < level;
    // A point without a value reads as -inf and is no peak.
    if(left_lower && right_lower && level > -std::numeric_limits<double>::infinity()) {
      peaks.push_back(Peak{.first = first, .last = last, .level = level});
    }
    first = last + 1;
  }
  std::ranges::stable_sort(peaks, [](Peak const &first_peak, Peak const &second_peak) { return first_peak.level > second_peak.level; });
  return peaks;
}

/** The points of the line a sweep from 0 Hz starts on: the analyzer's own oscillator, not a signal. */
[[nodiscard]] std::size_t zero_line(std::vector<double> const &freqs, std::vector<double> const &levels) RFBENCH_PRE(freqs.size() == levels.size());

/**
 * On each side the level falls `excursion` dB below it before it rises above it again or the trace ends; a side without points
 * does not count.
 */
inline bool stands_out(std::vector<double> const &levels, Peak const &peak, double excursion)
    RFBENCH_PRE(peak.first <= peak.last && peak.last < levels.size() && excursion >= 0) {
  double const floor = peak.level - excursion;
  auto const falls = [&levels, &peak, floor](auto indices) {
    for(std::size_t const index : indices) {
      if(levels[index] <= floor) {
        return true;
      }
      if(levels[index] > peak.level) {
        return false;
      }
    }
    return std::ranges::empty(indices);
  };
  auto const has_value = [&levels](std::size_t index) { return levels[index] > -std::numeric_limits<double>::infinity(); };
  return falls(iota(std::size_t{0}, peak.first) | std::views::reverse | std::views::take_while(has_value)) &&
         falls(iota(peak.last + 1, levels.size()) | std::views::take_while(has_value));
}

// The mean of the logarithm of an exponentially distributed power sits 2.51 dB below the logarithm of its mean.
inline constexpr double log_average_correction = 2.51;

/** The unit of 10·log10 of a power per Hz. */
inline std::string density_unit(std::string const &unit) {
  if(unit == "W") {
    return "dBW/Hz";
  }
  return unit == "V" ? "dBV/Hz" : unit + "/Hz";
}

/** A band narrower than the RBW cannot be read: the levels stay in the RBW. `row` is its row's id, e.g. "range". */
inline void warn_narrow(MeasurementResult &out, Limit const &limit, double rbw, std::string_view what) {
  constexpr double rounding = 0.99;
  if(limit.bandwidth.has_value() && *limit.bandwidth < rounding * rbw) {
    out.warnings.emplace_back(std::string{what} + ": its bandwidth is below the RBW, the levels are read in the RBW");
  }
}

inline bool detector_suits_noise(Provenance const &prov) { return prov.detector == "sample" || prov.detector == "rms"; }

/** Hz: RBW · ENBW ratio, the ratio 1 with a warning when unknown; nullopt with the reason without an RBW. 0 is as unknown. */
inline std::optional<double> noise_bandwidth_of(Provenance const &prov, std::vector<std::string> &warnings) {
  double const rbw = prov.rbw.value_or(0);
  if(!(rbw > 0)) {
    warnings.emplace_back("no RBW in the provenance");
    return std::nullopt;
  }
  double const ratio = prov.enbw_ratio.value_or(0);
  if(ratio > 0) {
    return rbw * ratio;
  }
  warnings.emplace_back("no ENBW ratio, using 1");
  return rbw;
}

/** dB; nullopt when the detector or a trace mode allows none, with the reasons in `warnings`. */
inline std::optional<double> noise_correction(Provenance const &prov, TraceMode mode, std::vector<std::string> &warnings) {
  bool const held =
      mode == TraceMode::max_hold || mode == TraceMode::min_hold || prov.device_trace_mode == "max_hold" || prov.device_trace_mode == "min_hold";
  if(held) {
    warnings.emplace_back("held trace");
    return std::nullopt;
  }
  if(!detector_suits_noise(prov)) {
    warnings.emplace_back("a noise density needs the RMS or sample detector" + (prov.detector.empty() ? std::string{} : ", not " + prov.detector));
    return std::nullopt;
  }
  if(prov.device_trace_mode == "average") {
    // No parameter says in which domain a device averages, so a device average has no known correction.
    warnings.emplace_back("the device average has no averaging domain in the provenance");
    return std::nullopt;
  }
  if(mode == TraceMode::average) {
    return 0.0; // layer 2 averages in power
  }
  return prov.detector == "sample" ? log_average_correction : 0.0;
}

/** Returns why it is refused. */
[[nodiscard]] std::optional<std::string> check_transducers(std::vector<TransducerSpec> const &chain);

/** Returns why they are refused. */
[[nodiscard]] std::optional<std::string> check_deembed(ExtensionSpec const &extension, std::vector<FixtureSpec> const &fixtures);

struct TimeDomainOfFrame {
  TimeDomainResult result;
  std::vector<std::optional<std::vector<std::complex<float>>>> gated; // per channel of the frame, set with the gate on
};

/**
 * The transform for the header's `time_domain`; with the gate on, also the gated S of each complex channel, which replaces its data
 * for every later step.
 */
[[nodiscard]] TimeDomainOfFrame time_domain_of(device::Frame const &frame, TimeDomainSpec const &spec);

// A point without a value has level -inf, which wins no search, and power NaN.
struct Prepared {
  Scale scale = Scale::plain;
  std::vector<double> x;
  std::vector<double> level;
  std::vector<double> power;
  double x_min = 0;
  double x_max = 0;
  double noise_bandwidth = 1; // RBW · ENBW ratio, the width the power of one point is in
  std::size_t hidden = 0;     // the first points, the line at 0 Hz: unseen

  [[nodiscard]] bool consistent() const { return level.size() == x.size() && power.size() == x.size() && x_min <= x_max && noise_bandwidth > 0; }
};

// The top of the parabola through three equally spaced points: `shift` in points from the middle one.
struct Vertex {
  double shift = 0;
  double height = 0;
};

/** nullopt without a maximum; a minimum is found with all three negated. */
inline std::optional<Vertex> vertex(double left, double middle, double right) {
  double const bend = left - (2 * middle) + right;
  if(!std::isfinite(bend) || !(bend < 0)) {
    return std::nullopt;
  }
  double const shift = 0.5 * (left - right) / bend;
  return Vertex{.shift = shift, .height = middle - ((left - right) * shift / 4)};
}

/** The x where the line from `above` to `below` passes `threshold`; `above.x` when it does not start over it. */
inline double crossing(Point above, Point below, double threshold) {
  if(!(above.y > threshold) || above.y == below.y) {
    return above.x;
  }
  return above.x + ((above.y - threshold) / (above.y - below.y) * (below.x - above.x));
}

struct Line {
  double slope = 0;
  double offset = 0; // at x = 0
};

/** The least-squares line; flat through the mean where x does not spread. */
inline Line fit_line(std::span<double const> x, std::span<double const> y) RFBENCH_PRE(!x.empty() && x.size() == y.size()) {
  auto const count = static_cast<double>(x.size());
  double const mean_x = std::ranges::fold_left(x, 0.0, std::plus{}) / count;
  double const mean_y = std::ranges::fold_left(y, 0.0, std::plus{}) / count;
  double over = 0;
  double under = 0;
  for(auto const &[at_x, at_y] : std::views::zip(x, y)) {
    over += (at_x - mean_x) * (at_y - mean_y);
    under += (at_x - mean_x) * (at_x - mean_x);
  }
  double const slope = under > 0 ? over / under : 0;
  return {.slope = slope, .offset = mean_y - (slope * mean_x)};
}

/** The values of S21 or S12, whichever channel comes first; nullptr: neither is there. */
inline std::vector<std::complex<float>> const *transmission_of(device::Frame const &frame) {
  auto const channel = std::ranges::find_if(frame.channels, [](device::Channel const &one) { return one.id == "s21" || one.id == "s12"; });
  return channel == frame.channels.end() ? nullptr : std::get_if<std::vector<std::complex<float>>>(&channel->data);
}

/** 10·log10 of the power per Hz of `width`. */
inline double density_db(double power, double width) { return 10.0 * std::log10(power / width); }

// Levels in dB.
struct Noise {
  double floor = 0; // the median
  double top = 0;   // what noise alone does not reach
};

// What was there on the frame before stays until it is this far past the threshold it came by, so that no result goes on and off.
inline constexpr double hold_db = 3;

/** Whether a row of the frame before is at `at`; each of them counts once, for the first that asks. */
template <typename Prior> bool take(std::vector<Prior> const &previous, std::vector<bool> &taken, double at, double near) {
  for(std::size_t index = 0; index < previous.size(); ++index) {
    if(!taken[index] && std::abs(previous[index].x - at) <= near) {
      taken[index] = true;
      return true;
    }
  }
  return false;
}

/** Rows arrive highest key first; those of the frame before keep their places until one is exceeded by more than hold_db. */
template <typename Entry, typename Key> void keep_order(std::vector<Entry> &rows, std::vector<Point> const &previous, double near, Key key) {
  std::ranges::stable_sort(rows, {}, [&previous, near](Entry const &row) {
    auto const found = std::ranges::find_if(previous, [&row, near](Point const &one) { return std::abs(one.x - row.x) <= near; });
    return found - previous.begin();
  });
  for(std::size_t next = 1; next < rows.size(); ++next) {
    for(std::size_t place = next; place > 0 && key(rows[place]) > key(rows[place - 1]) + hold_db; --place) {
      std::swap(rows[place], rows[place - 1]);
    }
  }
}

/** From the median and how far the lower points scatter below it, which signals above do not change. */
[[nodiscard]] Noise noise_of(std::vector<double> const &levels);

// Hz: what the points of a span are apart.
inline double spacing_of(Prepared const &prepared) {
  return prepared.x.size() < 2 ? 0.0 : (prepared.x_max - prepared.x_min) / static_cast<double>(prepared.x.size() - 1);
}

// What a sweep holds: its first and last point and what they are apart.
struct Swept {
  Interval span;
  double spacing = 0;
};
inline Swept swept_of(Prepared const &prepared) { return {.span = {.from = prepared.x_min, .to = prepared.x_max}, .spacing = spacing_of(prepared)}; }

// Hz: the one asked for and the one a point's level is in.
struct Bandwidths {
  double integration = 0; // 0: the points as read
  double noise = 0;
};

/** Half the way to each neighbour, at an end the whole way to the only one; 0 for a single point. */
inline double width_of(std::vector<double> const &grid, std::size_t index) {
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

/** The point nearest to `at_x`. */
inline std::size_t nearest_point(std::vector<double> const &grid, double at_x) RFBENCH_PRE(!grid.empty()) {
  auto const nearest = std::ranges::min_element(grid, {}, [at_x](double value) { return std::abs(value - at_x); });
  return static_cast<std::size_t>(nearest - grid.begin());
}

// The power over x. A point owns the cell from half way to its left neighbour to half way to its right one; an end point's cell ends at it.
struct Integrated {
  Prepared const *prepared = nullptr;
  double half = 0;  // half the integration bandwidth, x unit
  double noise = 1; // the width the power of one point is in
  std::vector<double> edges;
  std::vector<double> running; // the power below each edge

  Integrated(Prepared const &trace, Bandwidths widths)
      RFBENCH_PRE(widths.noise > 0 && widths.integration >= 0 && trace.x.size() == trace.power.size())
      : prepared{&trace}, half{widths.integration / 2}, noise{widths.noise}, edges(trace.x.size() + 1, 0.0), running(trace.x.size() + 1, 0.0) {
    std::size_t const count = trace.x.size();
    if(count == 0) {
      return;
    }
    edges.front() = trace.x.front();
    edges.back() = trace.x.back();
    for(std::size_t point = 1; point < count; ++point) {
      edges[point] = (trace.x[point - 1] + trace.x[point]) / 2;
    }
    for(std::size_t point = 0; point < count; ++point) {
      double const power = std::isnan(trace.power[point]) ? 0.0 : trace.power[point]; // a gap holds nothing
      running[point + 1] = running[point] + (power * (edges[point + 1] - edges[point]) / noise);
    }
  }

  /** Linear inside a cell. */
  [[nodiscard]] double below(double at_x) const {
    auto const past = static_cast<std::size_t>(std::ranges::upper_bound(edges, at_x) - edges.begin());
    if(past == 0) {
      return 0;
    }
    if(past == edges.size()) {
      return running.back();
    }
    double const share = (at_x - edges[past - 1]) / (edges[past] - edges[past - 1]);
    return running[past - 1] + (share * (running[past] - running[past - 1]));
  }

  /** The x below which `power` lies, 0 < power <= all of it. */
  [[nodiscard]] double reaching(double power) const RFBENCH_PRE(power > 0 && power <= running.back()) {
    auto const past = static_cast<std::size_t>(std::ranges::lower_bound(running, power) - running.begin());
    double const share = (power - running[past - 1]) / (running[past] - running[past - 1]);
    return edges[past - 1] + (share * (edges[past] - edges[past - 1]));
  }

  /** The power in the window, linear; a window of no width takes the point it lies on. */
  [[nodiscard]] double linear(Interval extent) const RFBENCH_PRE(extent.from <= extent.to) {
    if(extent.from < extent.to) {
      return std::max(below(extent.to) - below(extent.from), 0.0);
    }
    if(prepared->x.empty()) {
      return 0;
    }
    std::size_t const point = nearest_point(prepared->x, extent.from);
    double const width = width_of(prepared->x, point);
    return std::abs(prepared->x[point] - extent.from) <= width / 2 ? prepared->power[point] * width / noise : 0.0;
  }

  /** dB scale of the unit */
  [[nodiscard]] double between(Interval extent) const RFBENCH_PRE(extent.from <= extent.to) { return 10.0 * std::log10(linear(extent)); }

  /** As read with a bandwidth of 0, else the power in the bandwidth around it. */
  [[nodiscard]] double at(std::size_t point) const RFBENCH_PRE(point < prepared->x.size()) {
    double const x_value = prepared->x[point];
    return half > 0 ? between({.from = x_value - half, .to = x_value + half}) : prepared->level[point];
  }
};

/** The power in `bandwidth` around `centre`, the window moved into `allowed`; all of `allowed` where that is narrower. */
inline double level_within(Integrated const &levels, double centre, double bandwidth, Interval allowed)
    RFBENCH_PRE(bandwidth > 0 && allowed.from <= allowed.to) {
  if(allowed.width() <= bandwidth) {
    return levels.between(allowed);
  }
  double const moved = std::clamp(centre, allowed.from + (bandwidth / 2), allowed.to - (bandwidth / 2));
  return levels.between({.from = moved - (bandwidth / 2), .to = moved + (bandwidth / 2)});
}

/** The points at which (100 - percent) / 2 of the power has passed from either end; nullopt: the trace holds none. */
[[nodiscard]] std::pair<std::optional<double>, std::optional<double>> occupied_edges(Prepared const &prepared, double percent)
    RFBENCH_PRE(percent >= 0 && percent <= 100);

/** Where the outermost points `down` dB under the peak cross that level; nullopt: the trace ends or has a gap there. */
[[nodiscard]] std::pair<std::optional<double>, std::optional<double>> edges_below_peak(Prepared const &prepared, double down) RFBENCH_PRE(down > 0);

// A frame as a method reads it; `prepared` and `prov` are empty for the methods that read the channels themselves.
struct MeasurementInput {
  device::Frame const &frame; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): a view for one call
  Prepared prepared;
  Provenance prov;
  TraceMode mode = TraceMode::clear_write;
  double excursion = 0;
  MeasurementResult const &previous; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): as above
};

[[nodiscard]] Method const *method_of(std::string_view id);

/** Warns when it is not. */
bool window_covered(MeasurementResult &out, Swept const &swept, Interval window);

/** The row a method's skeleton holds. */
[[nodiscard]] inline Row &row_of(MeasurementResult &out, std::string_view id) {
  auto const found = std::ranges::find(out.rows, id, &Row::id);
  RFBENCH_ASSERT(found != out.rows.end());
  return *found;
}

/** nullptr when the frame before had none. */
[[nodiscard]] inline Row const *find_row(MeasurementResult const &result, std::string_view id) {
  auto const found = std::ranges::find(result.rows, id, &Row::id);
  return found == result.rows.end() ? nullptr : std::to_address(found);
}

inline bool held_value(MeasurementResult const &previous, std::string_view id) {
  Row const *const row = find_row(previous, id);
  return row != nullptr && row->value.has_value();
}

/** The places of the frame before: the rows `<id>1`, `<id>2`, … that hold one. */
[[nodiscard]] std::vector<Point> placed_before(MeasurementResult const &previous, std::string_view id);

// Where a limit counts from: the carrier and the channel's width.
struct Placement {
  double centre = 0;
  double width = 0;
};
/** The parts of the x axis a limit covers: one, or one on each side of the carrier. */
[[nodiscard]] std::vector<Interval> windows_of(Limit const &limit, Placement at_place);

/** How far a point is from where the limit counts from. */
[[nodiscard]] inline double distance_of(Limit const &limit, double x, double centre, double width) {
  if(limit.from == "zero") {
    return x;
  }
  return std::abs(x - centre) / (limit.from == "width" ? width : 1.0);
}

// One row of an ACLR's "adjacent" table: a band on each side of the channel.
struct Adjacent {
  double offset = 0; // Hz from the channel's middle
  double bandwidth = 0;
  bool relative = true; // the limit is on the ratio in dBc, else on the power
  std::optional<double> limit;
};
[[nodiscard]] std::vector<Adjacent> adjacent_of(MeasurementSpec const &spec);

/** The phase noise offsets and their limits; 1k, 10k, 100k and 1M where the settings name none. */
[[nodiscard]] std::vector<std::pair<double, std::optional<double>>> noise_offsets(MeasurementSpec const &spec);

[[nodiscard]] std::vector<Interval> reads_window(MeasurementSpec const &spec, MeasurementInput const &input);
[[nodiscard]] std::vector<Interval> reads_aclr(MeasurementSpec const &spec, MeasurementInput const &input);
[[nodiscard]] std::vector<Interval> reads_cnr(MeasurementSpec const &spec, MeasurementInput const &input);
[[nodiscard]] std::vector<Interval> reads_gate(MeasurementSpec const &spec, MeasurementInput const &input);

// The methods' computations. Those that need the RBW may rely on it: the caller checked.
using Run = void(MeasurementResult &out, MeasurementSpec const &spec, MeasurementInput const &input);
Run run_channel_power, run_aclr, run_obw, run_cnr, run_noise_figure, run_harmonics, run_toi, run_peak_table;
Run run_phase_noise, run_sem, run_spurious;
/** The period, repetition frequency and duty cycle need two bursts in the window. */
Run run_burst;
/** A missing gate edge reads as the window's. */
Run run_gate;
/** m = (Vmax − Vmin) / (Vmax + Vmin) of the voltage envelope. */
Run run_am;
/** A window of start and stop both 0 is the whole span. */
Run run_cable_loss;
Run run_filter, run_compression;

/** A marker on a memory is evaluated on that slot's frame, the others on the result's. */
std::vector<Readout> evaluate_on_traces(Result const &result, std::vector<MarkerSpec> const &rules, device::Schema const &schema,
                                        Memory const *memory, double excursion, std::vector<MarkerPlace> const &live_places,
                                        DelayAperture const &aperture);

// limits.cpp: what the live limit lines and the monitor judge alike.
/** nullopt outside the line's x range. */
std::optional<double> line_level(LimitSpec const &line, double at_x);

// What a relative line's points are offsets from.
struct Shift {
  double x = 0;
  double y = 0;
};

/** The reference level's value in y, or the marker's x and level; why there is none. The marker must sit on the line's channel. */
std::expected<Shift, std::string> reference_shifts(LimitSpec const &line, device::Frame const &frame, device::Schema const &schema,
                                                   std::vector<Readout> const &markers, std::string const &channel_id);

/** Why the line cannot judge a channel in `unit`; nullopt when it can. */
std::optional<std::string> line_refusal(LimitSpec const &line, bool complex_channel, std::string const &unit);

struct Margin {
  double limit = 0;  // in the unit of the levels
  double margin = 0; // negative over the limit
};

/** `point` is x and level; with `unit` the margin is in dB, else in the levels' unit. nullopt outside the line's x range. */
std::optional<Margin> margin_at(LimitSpec const &line, Point point, Shift shift = {}, LevelUnit const *unit = nullptr);

struct LevelCurve;
// level.cpp: K at a frequency, the points interpolated in dB over log f, the measured gain steps subtracted; why it is not calibrated.
[[nodiscard]] std::expected<double, std::string> level_k(LevelCurve const &curve, double at_hz, std::map<std::string, double> const &gains);

} // namespace rfbench::measure

#endif
