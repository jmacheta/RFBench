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

#include "rfbench/measure/levels.hpp"
#include "rfbench/measure/measure.hpp"
#include "rfbench/transport/contract.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr std::string_view spacing_warning = "point spacing above RBW / 2";
constexpr std::string_view window_warning = "out of window";
// The vertex of the parabola through three points lies at middle − (left − right) · offset / 4.
constexpr double vertex_factor = 0.25;

struct Trace {
  device::Channel const *channel = nullptr;
  Scale scale = Scale::plain;
  std::vector<double> x;
  std::vector<double> level;
  std::size_t line = 0; // the points of the line at 0 Hz
};

struct Placed {
  bool found = false;
  std::size_t index = 0;
  double x = 0;
  double level = 0; // dB
  device::Channel const *channel = nullptr;
};

Trace prepare(device::Frame const &frame, device::Channel const &channel) {
  Trace trace{.channel = &channel, .scale = scale_of(channel.unit), .x = {}, .level = {}, .line = 0};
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
      double const level = 10.0 * std::log10(std::norm(std::complex<double>(value)));
      trace.level.push_back(std::isnan(level) ? -std::numeric_limits<double>::infinity() : level);
    }
  }
  trace.x = x_values(frame.x, trace.level.size());
  RFBENCH_ASSERT(trace.x.size() == trace.level.size());
  if(LevelUnit::of(channel.unit) && frame.x.unit == "Hz") {
    trace.line = zero_line(trace.x, trace.level);
  }
  return trace;
}

/** The peaks a search may find: not the line at 0 Hz of a spectrum. */
std::vector<Peak> peaks_of(Trace const &trace) {
  auto peaks = measure::peaks_of(trace.level);
  std::erase_if(peaks, [&trace](Peak const &peak) { return peak.first < trace.line; });
  return peaks;
}

/** The larger distance to a neighbour, 0 for a single point. */
double spacing_at(Trace const &trace, std::size_t index) RFBENCH_PRE(index < trace.x.size()) {
  double spacing = 0;
  if(index > 0) {
    spacing = std::abs(trace.x[index] - trace.x[index - 1]);
  }
  if(index + 1 < trace.x.size()) {
    spacing = std::max(spacing, std::abs(trace.x[index + 1] - trace.x[index]));
  }
  return spacing;
}

/** In the middle of the run, refined by a parabola through the dB levels, except at an edge, on a plateau or on a complex channel. */
Placed place_extremum(Trace const &trace, Peak const &peak, bool is_min)
    RFBENCH_PRE(trace.channel != nullptr && peak.first <= peak.last && peak.last < trace.level.size()) {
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
  double const offset = 0.5 * (left - right) / curvature; // in points
  double const step = offset >= 0 ? trace.x[index + 1] - trace.x[index] : trace.x[index] - trace.x[index - 1];
  RFBENCH_ASSERT(std::abs(offset) <= 0.5);
  placed.x = trace.x[index] + (offset * step);
  placed.level = middle - (vertex_factor * (left - right) * offset);
  return placed;
}

/** The first run when the value repeats. */
Peak lowest_run(Trace const &trace) RFBENCH_PRE(!trace.level.empty()) {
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

/** The nearest maximum on that side that stands out by the excursion. */
Placed place_directional(Trace const &trace, Placed const &relative, double excursion, bool to_left) {
  struct Side {
    Peak peak;
    double x;
  };
  std::vector<Side> on_side;
  for(Peak const &peak : peaks_of(trace)) {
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

/** Linear between the two points. */
double crossing(Trace const &trace, std::size_t above, std::size_t below, double threshold) {
  double const high = trace.level[above];
  double const low = trace.level[below];
  if(!(high > threshold) || high == low) {
    return trace.x[above];
  }
  return trace.x[above] + ((high - threshold) / (high - low) * (trace.x[below] - trace.x[above]));
}

/** In the unit for a real channel, the point itself for a complex one. */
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
 * N = P − 10·log10(RBW · ENBW ratio) + C; nullopt with the reason in `warnings` where the provenance lacks a term.
 * The ENBW ratio falls back to 1 with a warning.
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

/** The nearest point of the trace. */
Placed place_at_x(Trace const &trace, double at_x, Readout &readout) RFBENCH_PRE(!trace.x.empty()) {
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

/** The first peak beyond the run that holds the marker (or below its level) that stands out by the excursion. */
std::optional<Placed> next_peak_place(Trace const &trace, Placed const &relative, double excursion) {
  auto const peaks = peaks_of(trace);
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

/** `relative` is for next_peak, peak_left, peak_right and ndb, else nullptr. */
Placed place(MarkerSpec const &spec, Trace const &trace, Placed const *relative, double excursion, Readout &readout) {
  std::size_t const count = trace.level.size();
  if(count == 0) {
    return {};
  }
  switch(spec.kind) {
  case MarkerKind::x:
    return place_at_x(trace, spec.x, readout);
  case MarkerKind::peak: {
    auto const peaks = peaks_of(trace);
    if(peaks.empty()) {
      return {};
    }
    // peaks_of sorts stably, so equal levels keep their x order.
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
  // Of each channel, on first use.
  std::vector<std::optional<Trace>> traces(frame.channels.size());
  std::vector<std::vector<double>> unwraps(frame.channels.size());
  std::vector<std::vector<double>> delays(frame.channels.size());
  auto const *const normalised = device::find_value(frame.provenance, "reference_ohm");
  double const reference_ohm = normalised == nullptr ? device_ohm : device::as_number(*normalised).value_or(device_ohm);
  readouts.reserve(markers.size());
  placed.reserve(markers.size());
  // The point spacing compares to the RBW only on a frequency axis.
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
                    .memory = spec.memory,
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
                    .noise_unit = {},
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
      readout.noise_unit = readout.noise.has_value() ? density_unit(readout.unit) : "";
    }
    // A reference on another channel is found, without dx and dy.
    if(Placed const *reference = placed_of(spec.reference);
       where.found && reference != nullptr && reference->found && reference->channel == where.channel) {
      readout.dx = where.x - reference->x;
      readout.dy = where.level - reference->level;
    }
    if(where.found && readout.value.has_value()) {
      auto &unwrapped = unwraps[channel_index];
      auto &delayed = delays[channel_index];
      if(unwrapped.empty()) {
        unwrapped = unwrapped_phase(channel);
        delayed = delay_of(unwrapped, trace.x, aperture);
      }
      bool const inside = where.index < unwrapped.size();
      readout.formats =
          point_formats(readout.value.value(), reference_ohm, inside ? delayed[where.index] : NAN, inside ? unwrapped[where.index] : NAN);
    }
    readouts.push_back(std::move(readout));
    placed.push_back(where);
  }
  RFBENCH_ASSERT(readouts.size() == markers.size());
  return readouts;
}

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
  std::array<std::vector<std::size_t>, (trace_limit * memory_limit) + 1> groups; // 0: the live traces, then each memory
  auto const group_of = [&rules](std::size_t position) -> std::size_t {
    auto const &rule = rules[position];
    return rule.memory == 0 ? 0 : ((rule.trace_no - 1U) * memory_limit) + rule.memory;
  };
  for(auto position : enabled) {
    // An off marker is placed before the enabled one that needs it, on the same frame, and joins the group once.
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
      auto const place = static_cast<std::size_t>(group - 1);
      Memory::Slot const &stored = memory != nullptr ? memory->slots[place / memory_limit][place % memory_limit] : Memory::Slot{};
      if(stored.frame == nullptr) {
        for(auto index : indices) {
          if(!rules[index].enabled) {
            continue;
          }
          Readout readout;
          readout.id = rules[index].id;
          readout.channel = rules[index].channel;
          readout.memory = rules[index].memory;
          readout.warnings = {"trace " + std::to_string(rules[index].trace_no) + " has no memory " + std::to_string(rules[index].memory)};
          readouts[slot_of[static_cast<std::size_t>(index)]] = std::move(readout);
        }
        continue;
      }
      target = stored.frame.get();
      for(auto index : indices) {
        places.push_back(MarkerPlace{.channel = 0, .mode = stored.mode});
        subset.push_back(rules[index]);
      }
    } else {
      for(auto index : indices) {
        places.push_back(live_places[static_cast<std::size_t>(index)]);
        subset.push_back(rules[index]);
      }
    }
    auto evaluated = evaluate_markers(*target, schema, subset, places, excursion, aperture);
    for(auto [position, index] : enumerate(indices)) {
      if(rules[index].enabled) {
        readouts[slot_of[static_cast<std::size_t>(index)]] = std::move(evaluated[static_cast<std::size_t>(position)]);
      }
    }
  }
  return readouts;
}

} // namespace rfbench::measure
