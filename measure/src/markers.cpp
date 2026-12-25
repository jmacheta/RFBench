// Markers: x, peak, next peak and N dB down on one channel, with the delta to a reference.

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <variant>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

// The point spacing warning.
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

// What a later marker needs of an earlier one.
struct Placed {
  bool found = false;
  std::size_t index = 0;
  double x = 0;
  double level = 0; // dB
  device::Channel const *channel = nullptr;
};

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
  if(auto const *values = std::get_if<std::vector<float>>(&channel.data); values != nullptr) {
    trace.level.reserve(values->size());
    for(float const value : *values) {
      // A point without a value never wins a search: it reads as -inf.
      trace.level.push_back(std::isnan(value) ? -std::numeric_limits<double>::infinity() : to_db(value, trace.scale));
    }
  } else {
    auto const &complex = std::get<std::vector<std::complex<float>>>(channel.data);
    trace.level.reserve(complex.size());
    for(auto const &value : complex) {
      trace.level.push_back(10.0 * std::log10(std::norm(std::complex<double>(value))));
    }
  }
  trace.x = x_values(frame.x, trace.level.size());
  return trace;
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
  if(index > 0) {
    spacing = std::abs(trace.x[index] - trace.x[index - 1]);
  }
  if(index + 1 < trace.x.size()) {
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
  bool const complex = is_complex(*trace.channel);
  if(complex || peak.first != peak.last || index == 0 || index + 1 >= trace.level.size()) {
    return placed;
  }
  double const left = trace.level[index - 1];
  double const middle = trace.level[index];
  double const right = trace.level[index + 1];
  double const curvature = left - (2 * middle) + right;
  bool const proper = is_min ? curvature > 0 : curvature < 0;
  if(!proper || !std::isfinite(curvature)) {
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
  for(auto [index, value] : enumerate(trace.level)) {
    if(std::isfinite(value) && (!std::isfinite(trace.level[best]) || value < trace.level[best])) {
      best = static_cast<std::size_t>(index);
    }
  }
  std::size_t first = best;
  while(first > 0 && trace.level[first - 1] == trace.level[best]) {
    --first;
  }
  std::size_t last = best;
  while(last + 1 < trace.level.size() && trace.level[last + 1] == trace.level[best]) {
    ++last;
  }
  return Peak{.first = first, .last = last, .level = trace.level[best]};
}

/**
 * The next peak to the left (`to_left`) or right of a placed marker that stands out by the excursion: the local maxima
 * on that side of its x, nearest first, the first that stands out.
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
  for(Peak const &peak : peaks_of(trace.level)) {
    double const peak_x = trace.x[(peak.first + peak.last) / 2];
    if((to_left ? peak_x < relative.x : peak_x > relative.x)) {
      on_side.push_back(Side{.peak = peak, .x = peak_x});
    }
  }
  std::ranges::stable_sort(
      on_side, [to_left](Side const &first_side, Side const &second) { return to_left ? first_side.x > second.x : first_side.x < second.x; });
  for(Side const &side : on_side) {
    if(stands_out(trace.level, side.peak, excursion)) {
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
  if(!(high > threshold) || high == low) {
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
  if(auto const *values = std::get_if<std::vector<std::complex<float>>>(&trace.channel->data); values != nullptr) {
    readout.value = std::complex<double>((*values)[placed.index]);
  } else {
    readout.y = from_db(placed.level, trace.scale);
  }
}

/**
 * The noise power density at a point of a trace: N = P − 10·log10(RBW · ENBW ratio) + C, P the level in the channel's
 * dB scale. Where the provenance lacks a term the rule fixes, it returns nullopt and names the reason in `warnings`;
 * the ENBW ratio falls back to 1 with a warning.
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
  if(is_complex(*trace.channel)) {
    warnings.emplace_back("not a real channel");
    return std::nullopt;
  }
  if(trace.scale == Scale::plain) {
    warnings.emplace_back("not a power unit");
    return std::nullopt;
  }
  if(!prov.rbw.has_value()) {
    warnings.emplace_back("no RBW in the provenance");
    return std::nullopt;
  }
  auto const correction = noise_correction(prov, trace_mode, warnings);
  if(!correction.has_value()) {
    return std::nullopt;
  }
  double enbw = 1;
  if(prov.enbw_ratio.has_value()) {
    enbw = *prov.enbw_ratio;
  } else {
    warnings.emplace_back("no ENBW ratio, using 1");
  }
  return trace.level[index] - (10.0 * std::log10(*prov.rbw * enbw)) + correction.value();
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
  if(at_x < low || at_x > high) {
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
  auto const peaks = peaks_of(trace.level);
  auto const holder =
      std::ranges::find_if(peaks, [relative](Peak const &peak) { return peak.first <= relative.index && relative.index <= peak.last; });
  // The peaks below: after the run that holds `of`, or those below its level.
  auto below = holder;
  if(holder != peaks.end()) {
    below = std::next(holder);
  } else {
    double const level = trace.level[relative.index];
    below = std::ranges::find_if(peaks, [level](Peak const &peak) { return peak.level < level; });
  }
  auto const next = std::find_if(below, peaks.end(), [&trace, excursion](Peak const &peak) { return stands_out(trace.level, peak, excursion); });
  if(next == peaks.end()) {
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
  if(count == 0) {
    return {};
  }
  switch(spec.kind) {
  case MarkerKind::x:
    return place_at_x(trace, spec.x, readout);
  case MarkerKind::peak: {
    auto const peaks = peaks_of(trace.level);
    if(peaks.empty()) {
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
    if(relative == nullptr || !relative->found || relative->channel != trace.channel) {
      return {};
    }
    auto const placed = next_peak_place(trace, *relative, excursion);
    if(!placed.has_value()) {
      return {};
    }
    fill_value(readout, trace, placed.value());
    return placed.value();
  }
  case MarkerKind::peak_left:
  case MarkerKind::peak_right: {
    if(relative == nullptr || !relative->found || relative->channel != trace.channel) {
      return {};
    }
    Placed const placed = place_directional(trace, *relative, excursion, spec.kind == MarkerKind::peak_left);
    if(!placed.found) {
      return {};
    }
    fill_value(readout, trace, placed);
    return placed;
  }
  case MarkerKind::noise:
    return place_at_x(trace, spec.x, readout);
  case MarkerKind::ndb: {
    if(relative == nullptr || !relative->found || relative->channel != trace.channel) {
      return {};
    }
    double const threshold = relative->level - spec.db;
    std::size_t left = relative->index;
    while(left > 0 && !(trace.level[left - 1] <= threshold)) {
      --left;
    }
    std::size_t right = relative->index;
    while(right + 1 < count && !(trace.level[right + 1] <= threshold)) {
      ++right;
    }
    // Neither an end of the trace nor a gap is a crossing.
    if(left == 0 || right + 1 == count || trace.level[left - 1] == -std::numeric_limits<double>::infinity() ||
       trace.level[right + 1] == -std::numeric_limits<double>::infinity()) {
      return {};
    }
    double const left_x = crossing(trace, left, left - 1, threshold);
    double const right_x = crossing(trace, right, right + 1, threshold);
    readout.found = true;
    readout.left = left_x;
    readout.right = right_x;
    readout.x = (left_x + right_x) / 2;
    if(std::holds_alternative<std::vector<float>>(trace.channel->data)) {
      readout.y = from_db(threshold, trace.scale);
    }
    return Placed{.found = true, .index = relative->index, .x = readout.x, .level = threshold, .channel = trace.channel};
  }
  }
  return {};
}

} // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one pass places each marker and fills its readout's fields in order
std::vector<Readout> evaluate_markers(device::Frame const &frame, device::Schema const &schema, std::vector<MarkerSpec> const &markers,
                                      std::vector<MarkerPlace> const &places, double excursion, DelayAperture const &aperture) {
  std::vector<Readout> readouts;
  std::vector<Placed> placed;
  std::vector<std::optional<Trace>> traces(frame.channels.size());                // prepared on first use
  std::vector<std::optional<std::vector<double>>> delays(frame.channels.size());  // the group delay, on first use
  std::vector<std::optional<std::vector<double>>> unwraps(frame.channels.size()); // the unwrapped phase, on first use
  double const reference_ohm = 50.0;                                              // the S-parameters of every device are normalised to 50 Ω
  readouts.reserve(markers.size());
  placed.reserve(markers.size());
  // The point-spacing warning compares an x spacing to the RBW, so it only means something on a frequency axis.
  bool const hz_axis = frame.x.unit == "Hz";
  Provenance prov = provenance_inputs(frame, schema);
  auto const placed_of = [&markers, &placed](std::string const &id) -> Placed const * {
    for(auto [index, marker] : enumerate(markers | std::views::take(placed.size()))) {
      if(marker.id == id) {
        return &placed[static_cast<std::size_t>(index)];
      }
    }
    return nullptr;
  };
  for(auto [position, spec] : enumerate(markers)) {
    Readout readout{.id = spec.id,
                    .channel = spec.channel,
                    .trace = spec.trace,
                    .unit = {},
                    .found = false,
                    .x = 0,
                    .y = {},
                    .value = {},
                    .formats = {},
                    .dx = {},
                    .dy = {},
                    .left = {},
                    .right = {},
                    .noise = {},
                    .warnings = {}};
    MarkerPlace const &spot = places[static_cast<std::size_t>(position)];
    if(!spot.channel.has_value()) {
      readouts.push_back(std::move(readout));
      placed.emplace_back();
      continue;
    }
    auto const channel_index = spot.channel.value();
    device::Channel const &channel = frame.channels[channel_index];
    std::optional<Trace> &slot = traces[channel_index];
    if(!slot.has_value()) {
      slot = prepare(frame, channel);
    }
    Trace const &trace = *slot;
    readout.channel = channel.id;
    readout.unit = channel.unit;
    // The noise density reads the detector and the device trace mode of the channel the marker reads.
    prov.detector = detector_of(frame, schema, channel.id);
    prov.device_trace_mode = device_mode_of(frame, schema, channel.id);
    Placed where = place(spec, trace, placed_of(spec.of), excursion, readout);
    if(auto const *values = std::get_if<std::vector<float>>(&channel.data);
       where.found && values != nullptr && spec.kind != MarkerKind::ndb && std::isnan((*values)[where.index])) {
      where = {};
      readout.found = false;
      readout.y.reset();
      readout.warnings.emplace_back("the trace has no value here");
    }
    // A peak detector holds the highest level between the points: a peak is not missed there, only a width is still coarse.
    bool const spacing_matters = spec.kind == MarkerKind::ndb || prov.detector != "peak";
    if(where.found && spec.kind != MarkerKind::x && spec.kind != MarkerKind::noise && spacing_matters && hz_axis && prov.rbw.has_value() &&
       spacing_at(trace, where.index) > *prov.rbw / 2) {
      readout.warnings.emplace_back(spacing_warning);
    }
    if(where.found && spec.kind == MarkerKind::noise) {
      readout.noise = noise_density(trace, where.index, prov, spot.mode, readout.warnings);
    }
    // A reference on another channel is found, without dx and dy.
    if(Placed const *reference = placed_of(spec.reference);
       where.found && reference != nullptr && reference->found && reference->channel == where.channel) {
      readout.dx = where.x - reference->x;
      readout.dy = where.level - reference->level;
    }
    // A complex readout carries every format of its point.
    if(where.found && readout.value.has_value()) {
      auto &delayed = delays[static_cast<std::size_t>(channel_index)];
      if(!delayed.has_value()) {
        delayed = group_delay(channel, trace.x, aperture);
      }
      auto &unwrapped = unwraps[static_cast<std::size_t>(channel_index)];
      if(!unwrapped.has_value()) {
        unwrapped = unwrapped_phase(channel);
      }
      auto const delay = where.index < delayed.value().size() ? std::optional<double>{delayed.value()[where.index]} : std::nullopt;
      auto const phase = where.index < unwrapped.value().size() ? std::optional<double>{unwrapped.value()[where.index]} : std::nullopt;
      readout.formats = point_formats(readout.value.value(), reference_ohm, delay.value_or(NAN), phase.value_or(NAN));
    }
    readouts.push_back(std::move(readout));
    placed.push_back(where);
  }
  return readouts;
}

/**
 * The marker readouts: the markers on the live trace evaluate on the result frame at their places, the ones on a memory
 * on their slot's frame.
 *
 * @param result the result whose frame the live markers read
 * @param rules the marker rules, already pinned
 * @param schema the device's schema, for the tags of the provenance
 * @param memory the client's memory of the stream, or nullptr
 * @param excursion the peak excursion, dB
 * @param live_places where each live marker evaluates on the result frame
 * @param aperture the group delay aperture, for the complex readouts' `delay` format
 *
 * @return one readout per marker, in order
 */
// NOLINTNEXTLINE(readability-function-cognitive-complexity): the grouping of live and memory markers stays beside the evaluation that reads the groups
std::vector<Readout> evaluate_on_traces(Result const &result, std::vector<MarkerSpec> const &rules, device::Schema const &schema,
                                        Memory const *memory, double excursion, std::vector<MarkerPlace> const &live_places,
                                        DelayAperture const &aperture) {
  // An off marker carries no readout, but one an on marker places relative to still joins its group.
  std::vector<std::size_t> slot_of(rules.size()); // rule position → its readout's slot; read for the enabled ones only
  std::vector<std::size_t> enabled;
  for(auto [index, marker] : enumerate(rules)) {
    if(marker.enabled) {
      slot_of[static_cast<std::size_t>(index)] = enabled.size();
      enabled.push_back(static_cast<std::size_t>(index));
    }
  }
  std::vector<Readout> readouts(enabled.size());
  std::array<std::vector<std::size_t>, Memory::slot_count + 1> groups; // 0: the live trace, 1..4: the slots
  auto const group_of = [&rules](std::size_t position) {
    auto const slot = Memory::slot_of(rules[position].trace);    // check() refuses a name that is not a slot
    return slot.has_value() ? slot.value() + 1 : std::size_t{0}; // 0: the live trace, 1..4: the slots
  };
  for(auto position : enabled) {
    // An off marker an enabled one places relative to evaluates beside it, before it, on the same frame, without a
    // readout; a marker it references twice joins the group once.
    for(auto [index, marker] : enumerate(rules)) {
      auto &group = groups[group_of(position)];
      if(!marker.enabled && (marker.id == rules[position].of || marker.id == rules[position].reference) &&
         std::ranges::find(group, static_cast<std::size_t>(index)) == group.end()) {
        group.push_back(static_cast<std::size_t>(index));
      }
    }
    groups[group_of(position)].push_back(position);
  }
  for(auto [group, indices] : enumerate(groups)) {
    if(indices.empty()) {
      continue;
    }
    std::vector<MarkerSpec> subset;
    std::vector<MarkerPlace> places;
    subset.reserve(indices.size());
    places.reserve(indices.size());
    device::Frame const *target = result.frame.get();
    if(group > 0) {
      Memory::Slot const &stored = memory != nullptr ? memory->slots[static_cast<std::size_t>(group - 1)] : Memory::Slot{};
      if(stored.frame == nullptr) {
        for(auto index : indices) {
          if(!rules[index].enabled) { // an off marker only joins the group to be placed relative to
            continue;
          }
          Readout readout;
          readout.id = rules[index].id;
          readout.channel = rules[index].channel;
          readout.trace = rules[index].trace;
          readout.warnings = {"memory " + rules[index].trace + " holds no trace"};
          readouts[slot_of[static_cast<std::size_t>(index)]] = std::move(readout);
        }
        continue;
      }
      target = stored.frame.get();
      // A marker on a memory reads its `channel` on a complex memory's frame, the memory's first channel otherwise,
      // under the mode the memory was stored under.
      for(auto index : indices) {
        std::optional<std::size_t> channel;
        // A real memory holds one channel, which its markers read whatever channel they name.
        if(!rules[index].channel.empty() && !target->channels.empty() && is_complex(target->channels.front())) {
          channel = first_channel(*target, rules[index].channel);
        } else if(!target->channels.empty()) {
          channel = 0;
        }
        places.push_back(MarkerPlace{.channel = channel, .mode = stored.mode});
        subset.push_back(rules[index]);
      }
    } else {
      for(auto index : indices) {
        places.push_back(live_places[static_cast<std::size_t>(index)]);
        subset.push_back(rules[index]);
      }
    }
    auto const evaluated = evaluate_markers(*target, schema, subset, places, excursion, aperture);
    for(auto [position, index] : enumerate(indices)) {
      if(rules[index].enabled) {
        readouts[slot_of[static_cast<std::size_t>(index)]] = evaluated[static_cast<std::size_t>(position)];
      }
    }
  }
  return readouts;
}

} // namespace rfbench::measure
