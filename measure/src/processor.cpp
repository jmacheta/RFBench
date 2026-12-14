// Trace processing of doc/measurement.md#trace-processing: the settings check, the restart rules, the sweep counter, the
// power average, the max/min hold, the places of markers that do not track, the memory slots and the trace math.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/device/json.hpp"
#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr std::uint32_t min_average_count = 2;
constexpr std::uint32_t max_average_count = 10000;

/**
 * Whether two x axes are the same: unit, and grid or points.
 *
 * @param held one axis
 * @param other the other
 *
 * @return true when equal
 */
bool same_axis(device::Axis const &held, device::Axis const &other) {
  if (held.unit != other.unit || held.points.index() != other.points.index()) {
    return false;
  }
  if (auto const *grid = std::get_if<device::Grid>(&held.points); grid != nullptr) {
    auto const &next = std::get<device::Grid>(other.points);
    return grid->start == next.start && grid->stop == next.stop && grid->count == next.count;
  }
  return std::get<std::vector<double>>(held.points) == std::get<std::vector<double>>(other.points);
}

/**
 * The channel set of a frame as one text: id, unit and complex or not of each channel.
 *
 * @param frame the frame
 *
 * @return the text
 */
std::string channel_signature(device::Frame const &frame) {
  std::string text;
  for (auto const &channel : frame.channels) {
    bool const complex = std::holds_alternative<std::vector<std::complex<float>>>(channel.data);
    text += channel.id + '\x1f' + channel.unit + (complex ? "\x1f" "c\x1e" : "\x1f" "r\x1e");
  }
  return text;
}

/**
 * The parameter of a schema that carries a tag.
 *
 * @param schema the schema
 * @param tag the tag
 *
 * @return the parameter, or nullptr
 */
device::Parameter const *tagged(device::Schema const &schema, std::string_view tag) {
  auto const found = std::ranges::find(schema.parameters, tag, &device::Parameter::tag);
  return found == schema.parameters.end() ? nullptr : &*found;
}

/**
 * The provenance value of a parameter.
 *
 * @param frame the frame
 * @param id the parameter id
 *
 * @return the value, or nullptr when the provenance has none
 */
device::Value const *provenance_of(device::Frame const &frame, device::Id const &id) {
  auto const found = std::ranges::find(frame.provenance, id, &std::pair<device::Id, device::Value>::first);
  return found == frame.provenance.end() ? nullptr : &found->second;
}

/**
 * The tag_value of the option of the parameter tagged `tag` whose id a frame's provenance carries.
 *
 * @param frame the frame
 * @param schema the schema
 * @param tag the semantic tag
 *
 * @return the tag_value, "" when the device has no such parameter or the provenance none of its choices
 */
std::string tag_value_of(device::Frame const &frame, device::Schema const &schema, std::string_view tag) {
  auto const *const parameter = tagged(schema, tag);
  if (parameter == nullptr) {
    return {};
  }
  auto const *const value = provenance_of(frame, parameter->id);
  if (value == nullptr || !std::holds_alternative<std::string>(*value)) {
    return {};
  }
  auto const choice = std::ranges::find(parameter->choices, std::get<std::string>(*value), &device::Choice::id);
  return choice == parameter->choices.end() ? std::string{} : choice->tag_value;
}

/**
 * The number a frame's provenance carries for the parameter tagged `tag`.
 *
 * @param frame the frame
 * @param schema the schema
 * @param tag the semantic tag
 *
 * @return the number, or nullopt when the device has no such parameter or the provenance none
 */
std::optional<double> number_of(device::Frame const &frame, device::Schema const &schema, std::string_view tag) {
  auto const *const parameter = tagged(schema, tag);
  if (parameter == nullptr) {
    return std::nullopt;
  }
  auto const *const value = provenance_of(frame, parameter->id);
  if (value == nullptr) {
    return std::nullopt;
  }
  if (auto const *real = std::get_if<double>(value); real != nullptr) {
    return *real;
  }
  if (auto const *integer = std::get_if<std::int64_t>(value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

/**
 * What the noise density reads from a frame's provenance (doc/measurement.md#noise-marker): the RBW, the ENBW ratio,
 * the detector, the device trace mode and the averaging domain, by their tags.
 *
 * @param frame the frame
 * @param schema the schema
 *
 * @return the inputs
 */
Provenance provenance_inputs(device::Frame const &frame, device::Schema const &schema) {
  return Provenance{.rbw = number_of(frame, schema, "spectrum.rbw"),
                    .enbw_ratio = number_of(frame, schema, "spectrum.enbw_ratio"),
                    .detector = tag_value_of(frame, schema, "spectrum.detector"),
                    .device_trace_mode = tag_value_of(frame, schema, "spectrum.trace_mode"),
                    .average_domain = tag_value_of(frame, schema, "spectrum.average_domain")};
}

/**
 * The sweeps between two used frames: the rise of the device's sweep counter when both carry it, else of the sequence.
 *
 * @param frame the new frame
 * @param last_sequence the sequence of the previous used frame
 * @param last_sweep_count its device sweep count
 *
 * @return at least 1
 */
std::uint64_t sweeps_between(device::Frame const &frame, std::uint64_t last_sequence,
                             std::optional<std::uint64_t> last_sweep_count) {
  if (frame.device_sweep_count.has_value() && last_sweep_count.has_value() &&
      *frame.device_sweep_count > *last_sweep_count) {
    return *frame.device_sweep_count - *last_sweep_count;
  }
  return frame.sequence > last_sequence ? frame.sequence - last_sequence : 1;
}

/**
 * Whether a marker id names a marker before position `index`.
 *
 * @param markers the markers
 * @param index the position of the marker that refers
 * @param id the id it refers to
 *
 * @return true when an earlier marker has that id
 */
bool earlier(std::vector<MarkerSpec> const &markers, std::size_t index, std::string const &id) {
  return std::ranges::any_of(markers | std::views::take(index), [&id](MarkerSpec const &marker) { return marker.id == id; });
}

/**
 * Checks one marker against the rules of doc/protocol.md#layer-2.
 *
 * @param markers every marker
 * @param index the position of the marker
 * @param channels the stream's channels
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_marker(std::vector<MarkerSpec> const &markers, std::size_t index,
                                        std::vector<device::Id> const &channels) {
  MarkerSpec const &marker = markers[index];
  if (!marker.channel.empty() && std::ranges::find(channels, marker.channel) == channels.end()) {
    return "marker " + marker.id + ": the stream has no channel " + marker.channel;
  }
  if ((marker.kind == MarkerKind::x || marker.kind == MarkerKind::noise) && !std::isfinite(marker.x)) {
    return "marker " + marker.id + ": x is not a finite number";
  }
  bool const relative = marker.kind == MarkerKind::next_peak || marker.kind == MarkerKind::peak_left ||
                        marker.kind == MarkerKind::peak_right || marker.kind == MarkerKind::ndb;
  if (relative && !earlier(markers, index, marker.of)) {
    return "marker " + marker.id + ": of names no earlier marker";
  }
  if (marker.kind == MarkerKind::ndb && (!std::isfinite(marker.db) || marker.db <= 0)) {
    return "marker " + marker.id + ": db is not a number above 0";
  }
  if (!marker.reference.empty() && !earlier(markers, index, marker.reference)) {
    return "marker " + marker.id + ": reference names no earlier marker";
  }
  return std::nullopt;
}

/**
 * Adds one frame's channel to its average or hold and writes the result into the channel; a complex channel passes
 * through (doc/measurement.md#trace-processing).
 *
 * @param settings the trace mode and average count
 * @param count the frame's number since the restart, from 1
 * @param state the channel's power average or hold, sized on the first frame
 * @param channel the channel of the processed frame
 */
void apply(Settings const &settings, std::uint64_t count, std::vector<double> &state, device::Channel &channel) {
  auto *const values = std::get_if<std::vector<float>>(&channel.data);
  if (values == nullptr) {
    return;
  }
  Scale const scale = scale_of(channel.unit);
  if (count == 1 || state.size() != values->size()) {
    state.assign(values->size(), 0.0);
  }
  double const weight = 1.0 / static_cast<double>(std::min<std::uint64_t>(count, settings.average_count));
  for (auto [point, value] : enumerate(*values)) {
    double &acc = state[static_cast<std::size_t>(point)];
    switch (settings.trace_mode) {
    case TraceMode::average:
      acc += (to_power(value, scale) - acc) * weight;
      value = static_cast<float>(from_power(acc, scale));
      break;
    case TraceMode::max_hold:
      acc = count == 1 ? value : std::max<double>(acc, value);
      value = static_cast<float>(acc);
      break;
    case TraceMode::min_hold:
      acc = count == 1 ? value : std::min<double>(acc, value);
      value = static_cast<float>(acc);
      break;
    case TraceMode::clear_write:
      break;
    }
  }
}

/**
 * Applies the trace math to one channel: data − memory in dB on a real channel, data / memory on a complex one
 * (doc/measurement.md#trace-math).
 *
 * @param channel the channel of the processed frame, replaced by the result
 * @param memory the memory's channel with the same id, unit and complex flag
 */
void apply_math(device::Channel &channel, device::Channel const &memory) {
  // The caller compared the channel signatures, so both channels hold the same variant.
  if (auto *values = std::get_if<std::vector<std::complex<float>>>(&channel.data); values != nullptr) {
    const auto *const memory_values = std::get_if<std::vector<std::complex<float>>>(&memory.data);
    if (memory_values == nullptr) {
      return;
    }
    std::vector<std::complex<float>> result(values->size());
    for (auto [point, value] : enumerate(*values)) {
      result[static_cast<std::size_t>(point)] = value / (*memory_values)[static_cast<std::size_t>(point)];
    }
    channel.data = std::move(result);
    channel.unit = "";
    return;
  }
  auto *const values = std::get_if<std::vector<float>>(&channel.data);
  const auto *const memory_values = std::get_if<std::vector<float>>(&memory.data);
  if (values == nullptr || memory_values == nullptr) {
    return;
  }
  Scale const scale = scale_of(channel.unit);
  std::vector<float> result(values->size());
  for (auto [point, value] : enumerate(*values)) {
    result[static_cast<std::size_t>(point)] =
        static_cast<float>(to_db(value, scale) - to_db((*memory_values)[static_cast<std::size_t>(point)], scale));
  }
  channel.data = std::move(result);
  if (scale != Scale::plain) {
    channel.unit = "dB";
  }
}

/**
 * The marker readouts: the markers on the live trace evaluate on the result frame, the ones on a memory on its slot
 * (doc/measurement.md#markers-on-a-memory).
 *
 * @param result the result whose frame the live markers read
 * @param rules the marker rules, already pinned
 * @param schema the device's schema, for the tags of the provenance
 * @param memory the client's memory of the stream, or nullptr
 * @param excursion the peak excursion, dB
 * @param trace_mode the layer-2 trace mode of the live frame
 *
 * @return one readout per marker, in order
 */
std::vector<Readout> evaluate_on_traces(Result const &result, std::vector<MarkerSpec> const &rules,
                                        device::Schema const &schema, Memory const *memory, double excursion,
                                        TraceMode trace_mode) {
  std::vector<Readout> readouts(rules.size());
  std::array<std::vector<std::size_t>, Memory::slot_count + 1> groups; // 0: the live trace, 1..4: the slots
  for (auto [index, marker] : enumerate(rules)) {
    std::size_t group = 0;
    if (!marker.trace.empty()) {
      group = Memory::slot_of(marker.trace).value_or(0) + 1; // check() refuses a name that is not a slot
    }
    groups[group].push_back(static_cast<std::size_t>(index));
  }
  for (auto [group, indices] : enumerate(groups)) {
    if (indices.empty()) {
      continue;
    }
    device::Frame const *target = result.frame.get();
    Provenance prov;
    TraceMode mode = trace_mode;
    if (group > 0) {
      Memory::Slot const &stored =
          memory != nullptr ? memory->slots[static_cast<std::size_t>(group - 1)] : Memory::Slot{};
      if (stored.frame == nullptr) {
        for (auto index : indices) {
          Readout readout;
          readout.id = rules[index].id;
          readout.channel = rules[index].channel;
          readout.trace = rules[index].trace;
          readout.warnings = {"memory " + rules[index].trace + " holds no trace"};
          readouts[index] = std::move(readout);
        }
        continue;
      }
      target = stored.frame.get();
      prov = provenance_inputs(*target, schema);
      mode = stored.mode;
    } else {
      prov = provenance_inputs(*result.frame, schema);
    }
    std::vector<MarkerSpec> subset;
    subset.reserve(indices.size());
    for (auto index : indices) {
      subset.push_back(rules[index]);
    }
    auto const evaluated = evaluate_markers(*target, subset, prov, excursion, mode);
    for (auto [position, index] : enumerate(indices)) {
      readouts[index] = evaluated[static_cast<std::size_t>(position)];
    }
  }
  return readouts;
}

} // namespace

std::optional<std::string> check(Settings const &settings, std::vector<device::Id> const &channels) {
  if (settings.average_count < min_average_count || settings.average_count > max_average_count) {
    return "average_count is not within 2-10000";
  }
  if (!std::isfinite(settings.excursion) || settings.excursion < 0) {
    return "excursion is not a number of at least 0";
  }
  if (!settings.memory_math.empty() && !Memory::slot_of(settings.memory_math).has_value()) {
    return "memory_math is not MEM1, MEM2, MEM3, MEM4 or none";
  }
  std::set<std::string> ids;
  for (auto const index : iota(std::size_t{0}, settings.markers.size())) {
    MarkerSpec const &marker = settings.markers[index];
    if (marker.id.empty() || !ids.insert(marker.id).second) {
      return "a marker id is empty or used twice";
    }
    if (!marker.trace.empty() && !Memory::slot_of(marker.trace).has_value()) {
      return "marker " + marker.id + ": trace is not a memory slot";
    }
    if (auto why = check_marker(settings.markers, index, channels); why.has_value()) {
      return why;
    }
  }
  return std::nullopt;
}

bool active(Settings const &settings) {
  return settings.trace_mode != TraceMode::clear_write || !settings.markers.empty() || !settings.memory_math.empty();
}

std::optional<std::size_t> Memory::slot_of(std::string const &name) {
  if (name.size() == 4 && name.starts_with("MEM")) {
    auto const index = static_cast<std::size_t>(name[3] - '1');
    if (index < slot_count) {
      return index;
    }
  }
  return std::nullopt;
}

Processor::Processor(Settings settings) : current(std::move(settings)), pinned(current.markers.size()) {}

void Processor::configure(Settings settings) {
  bool const restart =
      settings.trace_mode != current.trace_mode || settings.average_count != current.average_count;
  std::vector<std::optional<double>> kept(settings.markers.size());
  for (auto [index, marker] : enumerate(settings.markers)) {
    if (auto const old = std::ranges::find(current.markers, marker); old != current.markers.end()) {
      kept[static_cast<std::size_t>(index)] = pinned[static_cast<std::size_t>(old - current.markers.begin())];
    }
  }
  current = std::move(settings);
  pinned = std::move(kept);
  if (restart) {
    reset();
  }
}

void Processor::reset() {
  count = 0;
  sweeps = 0;
  held.clear();
}

void Processor::advance(device::Frame const &frame) {
  std::string signature = channel_signature(frame);
  std::string provenance = device::to_json(frame.provenance).dump();
  if (count == 0 || !same_axis(held_x, frame.x) || signature != held_channels || provenance != held_provenance) {
    reset();
    held_x = frame.x;
    held_channels = std::move(signature);
    held_provenance = std::move(provenance);
  }
  if (count == 0) {
    count = 1;
    sweeps = 1;
  } else {
    count += 1;
    sweeps += sweeps_between(frame, last_sequence, last_sweep_count);
  }
  last_sequence = frame.sequence;
  last_sweep_count = frame.device_sweep_count;
}

std::optional<Result> Processor::process(std::shared_ptr<device::Frame const> const &frame,
                                         device::Schema const &schema, std::uint64_t settings_sequence,
                                         Memory const *memory) {
  if (frame == nullptr || !frame->complete || frame->y.has_value() || frame->settings_sequence < settings_sequence) {
    return std::nullopt;
  }
  Result result;
  result.frame = frame;
  if (current.trace_mode != TraceMode::clear_write) {
    advance(*frame);
    held.resize(frame->channels.size());
    auto processed = std::make_shared<device::Frame>(*frame);
    for (auto [index, channel] : enumerate(processed->channels)) {
      apply(current, count, held[static_cast<std::size_t>(index)], channel);
    }
    result.frame = std::move(processed);
    result.count = count;
    result.sweeps = sweeps;
    std::string device_mode = tag_value_of(*frame, schema, "spectrum.trace_mode");
    if (!device_mode.empty() && device_mode != "clear_write") {
      result.device_trace_mode = std::move(device_mode);
    }
  }
  // The last frame layer 2 processed for the client, before the trace math, and the mode it ran under.
  processed = Memory::Slot{.frame = result.frame, .mode = current.trace_mode};
  // The trace math replaces the processed frame's channels with the difference or the ratio to a memory.
  if (!current.memory_math.empty()) {
    result.memory_math = current.memory_math;
    auto const slot = Memory::slot_of(current.memory_math).value_or(0); // check() refuses a name that is not a slot
    Memory::Slot const &stored = memory != nullptr ? memory->slots[slot] : Memory::Slot{};
    if (stored.frame == nullptr) {
      result.memory_math_reason = "memory " + current.memory_math + " holds no trace";
    } else if (!same_axis(stored.frame->x, result.frame->x)) {
      result.memory_math_reason = "the memory's x axis does not match the frame's";
    } else if (channel_signature(*stored.frame) != channel_signature(*result.frame)) {
      result.memory_math_reason = "the memory's channels do not match the frame's";
    } else {
      auto mathed = std::make_shared<device::Frame>(*result.frame);
      for (auto [index, channel] : enumerate(mathed->channels)) {
        apply_math(channel, stored.frame->channels[static_cast<std::size_t>(index)]);
      }
      result.frame = std::move(mathed);
    }
  }
  // A marker that does not track is an x marker at its pin once its search found it.
  std::vector<MarkerSpec> rules = current.markers;
  for (auto [index, rule] : enumerate(rules)) {
    if (auto const &pin = pinned[static_cast<std::size_t>(index)]; pin.has_value()) {
      rule.kind = MarkerKind::x;
      rule.x = pin.value();
    }
  }
  result.markers = evaluate_on_traces(result, rules, schema, memory, current.excursion, current.trace_mode);
  for (auto [index, rule] : enumerate(rules)) {
    auto const position = static_cast<std::size_t>(index);
    bool const searched = rule.kind == MarkerKind::peak || rule.kind == MarkerKind::min || rule.kind == MarkerKind::next_peak ||
                          rule.kind == MarkerKind::peak_left || rule.kind == MarkerKind::peak_right;
    if (!rule.track && searched && result.markers[position].found) {
      pinned[position] = result.markers[position].x;
    }
  }
  return result;
}

} // namespace rfbench::measure
