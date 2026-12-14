// Markers of doc/measurement.md#markers: x, peak, next peak and N dB down on one channel, with the delta to a reference.

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <optional>
#include <ranges>
#include <string>
#include <variant>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

// The point spacing warning of doc/measurement.md#rules-that-are-fixed.
constexpr std::string_view spacing_warning = "point spacing above RBW / 2";
// The warning of an x marker outside the frame's x range.
constexpr std::string_view window_warning = "out of window";
// The vertex of the parabola through three points lies at middle − (left − right) · offset / 4.
constexpr double vertex_factor = 0.25;

// One channel prepared for the searches: the x of every point and the level in dB.
struct Trace {
  device::Channel const *channel = nullptr;
  Scale scale = Scale::plain;
  std::vector<double> x;
  std::vector<double> level;
};

// A local maximum: a run of equal levels whose neighbours, or the trace edge, are lower.
struct Peak {
  std::size_t first = 0;
  std::size_t last = 0;
  double level = 0;
};

// What a later marker needs of an earlier one.
struct Placed {
  bool found = false;
  std::size_t index = 0;
  double x = 0;
  double level = 0; // dB
  device::Channel const *channel = nullptr;
};

/**
 * The x values of a frame's axis, one per point.
 *
 * @param axis the x axis
 * @param count the number of points of the channel
 *
 * @return the x values
 */
std::vector<double> x_values(device::Axis const &axis, std::size_t count) {
  if (auto const *points = std::get_if<std::vector<double>>(&axis.points); points != nullptr) {
    std::vector<double> out = *points;
    out.resize(count, out.empty() ? 0.0 : out.back());
    return out;
  }
  auto const &grid = std::get<device::Grid>(axis.points);
  double const step = count > 1 ? (grid.stop - grid.start) / static_cast<double>(count - 1) : 0.0;
  std::vector<double> out(count);
  for (auto [index, value] : enumerate(out)) {
    value = grid.start + (static_cast<double>(index) * step);
  }
  return out;
}

/**
 * Prepares a channel: x values and levels in dB (magnitude in dB for a complex channel).
 *
 * @param frame the frame
 * @param channel the channel
 *
 * @return the trace
 */
Trace prepare(device::Frame const &frame, device::Channel const &channel) {
  Trace trace{.channel = &channel, .scale = scale_of(channel.unit), .x = {}, .level = {}};
  if (auto const *values = std::get_if<std::vector<float>>(&channel.data); values != nullptr) {
    trace.level.reserve(values->size());
    for (float const value : *values) {
      trace.level.push_back(to_db(value, trace.scale));
    }
  } else {
    auto const &complex = std::get<std::vector<std::complex<float>>>(channel.data);
    trace.level.reserve(complex.size());
    for (auto const &value : complex) {
      trace.level.push_back(10.0 * std::log10(std::norm(std::complex<double>(value))));
    }
  }
  trace.x = x_values(frame.x, trace.level.size());
  return trace;
}

/**
 * The local maxima of a trace, highest first, then by x.
 *
 * @param trace the trace
 *
 * @return the peaks
 */
std::vector<Peak> peaks_of(Trace const &trace) {
  std::vector<Peak> peaks;
  std::size_t const count = trace.level.size();
  std::size_t first = 0;
  while (first < count) {
    std::size_t last = first;
    while (last + 1 < count && trace.level[last + 1] == trace.level[first]) {
      ++last;
    }
    double const level = trace.level[first];
    bool const left_lower = first == 0 || trace.level[first - 1] < level;
    bool const right_lower = last + 1 == count || trace.level[last + 1] < level;
    if (left_lower && right_lower) {
      peaks.push_back(Peak{.first = first, .last = last, .level = level});
    }
    first = last + 1;
  }
  std::ranges::stable_sort(peaks, [](Peak const &first_peak, Peak const &second_peak) { return first_peak.level > second_peak.level; });
  return peaks;
}

/**
 * Whether a peak stands out by the excursion: on each side the level falls at least `excursion` dB below it before it
 * rises above it again or the trace ends (doc/measurement.md#markers); a side without points does not count.
 *
 * @param trace the trace
 * @param peak the peak
 * @param excursion the peak excursion, dB
 *
 * @return true when the peak counts for next_peak
 */
bool stands_out(Trace const &trace, Peak const &peak, double excursion) {
  double const floor = peak.level - excursion;
  auto const falls = [&trace, &peak, floor](auto indices) {
    for (std::size_t const index : indices) {
      if (trace.level[index] <= floor) {
        return true;
      }
      if (trace.level[index] > peak.level) {
        return false;
      }
    }
    return std::ranges::empty(indices);
  };
  return falls(iota(std::size_t{0}, peak.first) | std::views::reverse) &&
         falls(iota(peak.last + 1, trace.level.size()));
}

/**
 * The spacing of the points around an index.
 *
 * @param trace the trace
 * @param index the point
 *
 * @return the larger distance to a neighbour, 0 for a single point
 */
double spacing_at(Trace const &trace, std::size_t index) {
  double spacing = 0;
  if (index > 0) {
    spacing = std::abs(trace.x[index] - trace.x[index - 1]);
  }
  if (index + 1 < trace.x.size()) {
    spacing = std::max(spacing, std::abs(trace.x[index + 1] - trace.x[index]));
  }
  return spacing;
}

/**
 * Places a marker on an extremum run: its middle, refined by the parabola through the dB levels of the point and its two
 * neighbours unless it lies at the edge, on a plateau or on a complex channel.
 *
 * @param trace the trace
 * @param peak the run
 * @param is_min true for a minimum (the parabola opens up), false for a maximum
 *
 * @return the placed marker
 */
Placed place_extremum(Trace const &trace, Peak const &peak, bool is_min) {
  std::size_t const index = (peak.first + peak.last) / 2;
  Placed placed{.found = true, .index = index, .x = trace.x[index], .level = trace.level[index], .channel = trace.channel};
  bool const complex = std::holds_alternative<std::vector<std::complex<float>>>(trace.channel->data);
  if (complex || peak.first != peak.last || index == 0 || index + 1 >= trace.level.size()) {
    return placed;
  }
  double const left = trace.level[index - 1];
  double const middle = trace.level[index];
  double const right = trace.level[index + 1];
  double const curvature = left - (2 * middle) + right;
  bool const proper = is_min ? curvature > 0 : curvature < 0;
  if (!proper || !std::isfinite(curvature)) {
    return placed;
  }
  double const offset = 0.5 * (left - right) / curvature; // in points, within ±0.5
  double const step = offset >= 0 ? trace.x[index + 1] - trace.x[index] : trace.x[index] - trace.x[index - 1];
  placed.x = trace.x[index] + (offset * step);
  placed.level = middle - (vertex_factor * (left - right) * offset);
  return placed;
}

/**
 * The run of the lowest value of a trace: the global minimum, the first run when the value repeats.
 *
 * @param trace the trace
 *
 * @return the run
 */
Peak lowest_run(Trace const &trace) {
  std::size_t best = 0;
  for (auto [index, value] : enumerate(trace.level)) {
    if (value < trace.level[best]) {
      best = static_cast<std::size_t>(index);
    }
  }
  std::size_t first = best;
  while (first > 0 && trace.level[first - 1] == trace.level[best]) {
    --first;
  }
  std::size_t last = best;
  while (last + 1 < trace.level.size() && trace.level[last + 1] == trace.level[best]) {
    ++last;
  }
  return Peak{.first = first, .last = last, .level = trace.level[best]};
}

/**
 * The next peak to the left (`to_left`) or right of a placed marker that stands out by the excursion: the local maxima
 * on that side of its x, nearest first, the first that stands out (doc/measurement.md#markers).
 *
 * @param trace the trace
 * @param relative the marker the search is relative to
 * @param excursion the peak excursion, dB
 * @param to_left true to search left, false right
 *
 * @return the placed marker, or not found
 */
Placed place_directional(Trace const &trace, Placed const &relative, double excursion, bool to_left) {
  struct Side {
    Peak peak;
    double x;
  };
  std::vector<Side> on_side;
  for (Peak const &peak : peaks_of(trace)) {
    double const peak_x = trace.x[(peak.first + peak.last) / 2];
    if ((to_left ? peak_x < relative.x : peak_x > relative.x)) {
      on_side.push_back(Side{.peak = peak, .x = peak_x});
    }
  }
  std::ranges::stable_sort(on_side, [to_left](Side const &first_side, Side const &second) {
    return to_left ? first_side.x > second.x : first_side.x < second.x;
  });
  for (Side const &side : on_side) {
    if (stands_out(trace, side.peak, excursion)) {
      return place_extremum(trace, side.peak, false);
    }
  }
  return {};
}

/**
 * Where the level crosses a threshold between a point above it and the next point outward, interpolated linearly.
 *
 * @param trace the trace
 * @param above the point above the threshold (or at it)
 * @param below the neighbouring point at or below it
 * @param threshold the level, dB
 *
 * @return the x of the crossing
 */
double crossing(Trace const &trace, std::size_t above, std::size_t below, double threshold) {
  double const high = trace.level[above];
  double const low = trace.level[below];
  if (!(high > threshold) || high == low) {
    return trace.x[above];
  }
  return trace.x[above] + ((high - threshold) / (high - low) * (trace.x[below] - trace.x[above]));
}

/**
 * The marker's readout from where it was placed: the level in the unit (real) or the point's value (complex).
 *
 * @param readout the readout to fill
 * @param trace the trace
 * @param placed where the marker is
 */
void fill_value(Readout &readout, Trace const &trace, Placed const &placed) {
  readout.found = true;
  readout.x = placed.x;
  if (auto const *values = std::get_if<std::vector<std::complex<float>>>(&trace.channel->data); values != nullptr) {
    readout.value = std::complex<double>((*values)[placed.index]);
  } else {
    readout.y = from_db(placed.level, trace.scale);
  }
}

// The log-averaging correction of doc/measurement.md#rules-that-are-fixed: the mean of the logarithm of an
// exponentially distributed power sits 2.51 dB below the logarithm of its mean.
constexpr double log_average_correction = 2.51;

/**
 * The noise power density at a point of a trace (doc/measurement.md#noise-marker): N = P − 10·log10(RBW · ENBW ratio)
 * + C, P the level in the channel's dB scale. Where the provenance lacks a term the rule fixes, it returns nullopt and
 * names the reason in `warnings`; the ENBW ratio falls back to 1 with a warning.
 *
 * @param trace the trace
 * @param index the point
 * @param prov the frame's provenance
 * @param trace_mode the layer-2 trace mode the frame was processed under
 * @param warnings where the reasons go
 *
 * @return the density in the channel's unit per Hz, or nullopt
 */
std::optional<double> noise_density(Trace const &trace, std::size_t index, Provenance const &prov, TraceMode trace_mode,
                                    std::vector<std::string> &warnings) {
  if (std::holds_alternative<std::vector<std::complex<float>>>(trace.channel->data)) {
    warnings.emplace_back("not a real channel");
    return std::nullopt;
  }
  if (trace.scale == Scale::plain) {
    warnings.emplace_back("not a power unit");
    return std::nullopt;
  }
  if (!prov.rbw.has_value()) {
    warnings.emplace_back("no RBW in the provenance");
    return std::nullopt;
  }
  bool const held = trace_mode == TraceMode::max_hold || trace_mode == TraceMode::min_hold ||
                    prov.device_trace_mode == "max_hold" || prov.device_trace_mode == "min_hold";
  if (held) {
    warnings.emplace_back("held trace");
    return std::nullopt;
  }
  if (prov.detector != "sample" && prov.detector != "rms") {
    warnings.emplace_back("detector " + (prov.detector.empty() ? std::string{"unknown"} : prov.detector) + " has no noise correction");
    return std::nullopt;
  }
  double correction = 0;
  if (prov.device_trace_mode == "average") {
    if (prov.average_domain == "power") {
      correction = 0;
    } else if (prov.average_domain == "log") {
      correction = log_average_correction;
    } else if (prov.average_domain.empty()) {
      warnings.emplace_back("the device average has no averaging domain in the provenance");
      return std::nullopt;
    } else {
      warnings.emplace_back("the device average's domain " + prov.average_domain + " has no noise correction");
      return std::nullopt;
    }
  } else if (trace_mode == TraceMode::average) {
    correction = 0; // layer 2 averages in power
  } else {
    correction = prov.detector == "sample" ? log_average_correction : 0;
  }
  double enbw = 1;
  if (prov.enbw_ratio.has_value()) {
    enbw = *prov.enbw_ratio;
  } else {
    warnings.emplace_back("no ENBW ratio, using 1");
  }
  return trace.level[index] - (10.0 * std::log10(*prov.rbw * enbw)) + correction;
}

/**
 * Places a fixed marker at an x: the nearest point of the trace, or not found with the window warning when the x lies
 * outside the trace's window.
 *
 * @param trace the trace
 * @param at_x the marker's x, in the frame's x unit
 * @param readout the readout to fill
 *
 * @return where it is
 */
Placed place_at_x(Trace const &trace, double at_x, Readout &readout) {
  auto const [low, high] = std::ranges::minmax(trace.x);
  if (at_x < low || at_x > high) {
    readout.warnings.emplace_back(window_warning);
    return {};
  }
  auto const nearest = std::ranges::min_element(trace.x, {}, [at_x](double point) { return std::abs(point - at_x); });
  auto const index = static_cast<std::size_t>(nearest - trace.x.begin());
  Placed const placed{.found = true, .index = index, .x = trace.x[index], .level = trace.level[index], .channel = trace.channel};
  fill_value(readout, trace, placed);
  return placed;
}

/**
 * The next peak after a marker, placed: the first peak beyond the run that holds it (or below its level) that stands
 * out by the excursion, or nullopt when there is none.
 *
 * @param trace the trace
 * @param relative the marker the search starts from
 * @param excursion the peak excursion, dB
 *
 * @return where the next peak is, or nullopt
 */
std::optional<Placed> next_peak_place(Trace const &trace, Placed const &relative, double excursion) {
  auto const peaks = peaks_of(trace);
  auto const holder = std::ranges::find_if(peaks, [relative](Peak const &peak) { return peak.first <= relative.index && relative.index <= peak.last; });
  // The peaks below: after the run that holds `of`, or those below its level.
  auto below = holder;
  if (holder != peaks.end()) {
    below = std::next(holder);
  } else {
    double const level = trace.level[relative.index];
    below = std::ranges::find_if(peaks, [level](Peak const &peak) { return peak.level < level; });
  }
  auto const next = std::find_if(below, peaks.end(), [&trace, excursion](Peak const &peak) { return stands_out(trace, peak, excursion); });
  if (next == peaks.end()) {
    return std::nullopt;
  }
  return place_extremum(trace, *next, false);
}

/**
 * Places one marker.
 *
 * @param spec the marker
 * @param trace its channel
 * @param relative the marker it is relative to (next_peak, peak_left, peak_right, ndb), or nullptr
 * @param excursion the peak excursion of next_peak, peak_left and peak_right, dB
 * @param readout the readout to fill
 *
 * @return where it is
 */
Placed place(MarkerSpec const &spec, Trace const &trace, Placed const *relative, double excursion, Readout &readout) {
  std::size_t const count = trace.level.size();
  if (count == 0) {
    return {};
  }
  switch (spec.kind) {
  case MarkerKind::x:
    return place_at_x(trace, spec.x, readout);
  case MarkerKind::peak: {
    auto const peaks = peaks_of(trace);
    if (peaks.empty()) {
      return {};
    }
    // The highest level's first run: peaks_of sorts stably, so equal levels keep their x order.
    Placed const placed = place_extremum(trace, peaks.front(), false);
    fill_value(readout, trace, placed);
    return placed;
  }
  case MarkerKind::min: {
    Placed const placed = place_extremum(trace, lowest_run(trace), true);
    fill_value(readout, trace, placed);
    return placed;
  }
  case MarkerKind::next_peak: {
    if (relative == nullptr || !relative->found || relative->channel != trace.channel) {
      return {};
    }
    auto const placed = next_peak_place(trace, *relative, excursion);
    if (!placed.has_value()) {
      return {};
    }
    fill_value(readout, trace, placed.value());
    return placed.value();
  }
  case MarkerKind::peak_left:
  case MarkerKind::peak_right: {
    if (relative == nullptr || !relative->found || relative->channel != trace.channel) {
      return {};
    }
    Placed const placed = place_directional(trace, *relative, excursion, spec.kind == MarkerKind::peak_left);
    if (!placed.found) {
      return {};
    }
    fill_value(readout, trace, placed);
    return placed;
  }
  case MarkerKind::noise:
    return place_at_x(trace, spec.x, readout);
  case MarkerKind::ndb: {
    if (relative == nullptr || !relative->found || relative->channel != trace.channel) {
      return {};
    }
    double const threshold = relative->level - spec.db;
    std::size_t left = relative->index;
    while (left > 0 && !(trace.level[left - 1] <= threshold)) {
      --left;
    }
    std::size_t right = relative->index;
    while (right + 1 < count && !(trace.level[right + 1] <= threshold)) {
      ++right;
    }
    if (left == 0 || right + 1 == count) {
      return {};
    }
    double const left_x = crossing(trace, left, left - 1, threshold);
    double const right_x = crossing(trace, right, right + 1, threshold);
    readout.found = true;
    readout.left = left_x;
    readout.right = right_x;
    readout.x = (left_x + right_x) / 2;
    if (std::holds_alternative<std::vector<float>>(trace.channel->data)) {
      readout.y = from_db(threshold, trace.scale);
    }
    return Placed{.found = true, .index = relative->index, .x = readout.x, .level = threshold, .channel = trace.channel};
  }
  }
  return {};
}

} // namespace

std::vector<Readout> evaluate_markers(device::Frame const &frame, device::Schema const &schema,
                                      std::vector<MarkerSpec> const &markers, std::vector<MarkerPlace> const &places,
                                      double excursion) {
  std::vector<Readout> readouts;
  std::vector<Placed> placed;
  std::vector<std::optional<Trace>> traces(frame.channels.size()); // prepared on first use
  readouts.reserve(markers.size());
  placed.reserve(markers.size());
  // The point-spacing warning compares an x spacing to the RBW, so it only means something on a frequency axis.
  bool const hz_axis = frame.x.unit == "Hz";
  Provenance prov = provenance_inputs(frame, schema);
  auto const placed_of = [&markers, &placed](std::string const &id) -> Placed const * {
    for (auto [index, marker] : enumerate(markers | std::views::take(placed.size()))) {
      if (marker.id == id) {
        return &placed[static_cast<std::size_t>(index)];
      }
    }
    return nullptr;
  };
  for (auto [position, spec] : enumerate(markers)) {
    Readout readout{.id = spec.id, .channel = spec.channel, .trace = spec.trace, .unit = {}, .found = false, .x = 0,
                    .y = {}, .value = {}, .dx = {}, .dy = {}, .left = {}, .right = {}, .noise = {}, .warnings = {}};
    MarkerPlace const &spot = places[static_cast<std::size_t>(position)];
    if (!spot.channel.has_value()) {
      readouts.push_back(std::move(readout));
      placed.emplace_back();
      continue;
    }
    auto const channel_index = spot.channel.value();
    device::Channel const &channel = frame.channels[channel_index];
    std::optional<Trace> &slot = traces[channel_index];
    if (!slot.has_value()) {
      slot = prepare(frame, channel);
    }
    Trace const &trace = *slot;
    readout.channel = channel.id;
    readout.unit = channel.unit;
    // The noise density reads the detector of the channel the marker reads (doc/measurement.md#noise-marker).
    prov.detector = detector_of(frame, schema, channel.id);
    Placed const where = place(spec, trace, placed_of(spec.of), excursion, readout);
    if (where.found && spec.kind != MarkerKind::x && spec.kind != MarkerKind::noise && hz_axis && prov.rbw.has_value() &&
        spacing_at(trace, where.index) > *prov.rbw / 2) {
      readout.warnings.emplace_back(spacing_warning);
    }
    if (where.found && spec.kind == MarkerKind::noise) {
      readout.noise = noise_density(trace, where.index, prov, spot.mode, readout.warnings);
    }
    // A reference on another channel is found, without dx and dy (doc/measurement.md#markers).
    if (Placed const *reference = placed_of(spec.reference);
        where.found && reference != nullptr && reference->found && reference->channel == where.channel) {
      readout.dx = where.x - reference->x;
      readout.dy = where.level - reference->level;
    }
    readouts.push_back(std::move(readout));
    placed.push_back(where);
  }
  return readouts;
}

} // namespace rfbench::measure
