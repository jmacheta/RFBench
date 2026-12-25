// Trace processing: the per-trace restart rules, the sweep counter, the power average, the max/min
// hold, the view freeze, the places of markers that do not track, the memory slots and the trace math.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

/**
 * Whether two x axes are the same: unit, and grid or points.
 *
 * @param held one axis
 * @param other the other
 *
 * @return true when equal
 */
bool same_axis(device::Axis const &held, device::Axis const &other) {
  if(held.unit != other.unit || held.points.index() != other.points.index()) {
    return false;
  }
  if(auto const *grid = std::get_if<device::Grid>(&held.points); grid != nullptr) {
    auto const &next = std::get<device::Grid>(other.points);
    return grid->start == next.start && grid->stop == next.stop && grid->count == next.count;
  }
  return std::get<std::vector<double>>(held.points) == std::get<std::vector<double>>(other.points);
}

/**
 * One channel as one text: id, unit and complex or not.
 *
 * @param channel the channel
 *
 * @return the text
 */
std::string source_signature(device::Channel const &channel) {
  return channel.id + '\x1f' + channel.unit +
         (is_complex(channel) ? "\x1f"
                                "c\x1e"
                              : "\x1f"
                                "r\x1e");
}

/**
 * The channel set as one text.
 *
 * @param channels the channels
 *
 * @return the text
 */
std::string channels_signature(std::vector<device::Channel> const &channels) {
  std::string text;
  for(auto const &channel : channels) {
    text += source_signature(channel);
  }
  return text;
}

/**
 * The frame channel a rule reads: its channel by id, else its trace's delivered channel, else the first delivered
 * channel with the trace's source id.
 *
 * @param frame the frame
 * @param channel the rule's channel id, "" for none
 * @param delivered the trace's delivered channel index, nullopt when it delivers none
 * @param source the trace's source channel id
 *
 * @return the index, or nullopt
 */
std::optional<std::size_t> read_channel(device::Frame const &frame, device::Id const &channel, std::optional<std::size_t> delivered,
                                        device::Id const &source) {
  if(!channel.empty()) {
    return first_channel(frame, channel);
  }
  if(delivered.has_value()) {
    return delivered;
  }
  device::Id const origin = source.empty() && !frame.channels.empty() ? frame.channels.front().id : source;
  return origin.empty() ? std::nullopt : first_channel(frame, origin);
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
std::uint64_t sweeps_between(device::Frame const &frame, std::uint64_t last_sequence, std::optional<std::uint64_t> last_sweep_count) {
  if(frame.device_sweep_count.has_value() && last_sweep_count.has_value() && *frame.device_sweep_count > *last_sweep_count) {
    return *frame.device_sweep_count - *last_sweep_count;
  }
  return frame.sequence > last_sequence ? frame.sequence - last_sequence : 1;
}

/**
 * Adds one frame's source channel to its trace's average or hold and writes the result into the channel; a complex
 * channel passes through.
 *
 * @param spec the trace
 * @param count the frame's number since the restart, from 1
 * @param state the trace's power average or hold, sized on the first frame
 * @param channel the channel of the processed frame
 */
void apply(TraceSpec const &spec, std::uint64_t count, std::vector<double> &state, device::Channel &channel) {
  auto *const values = std::get_if<std::vector<float>>(&channel.data);
  if(values == nullptr) {
    return;
  }
  Scale const scale = scale_of(channel.unit);
  if(count == 1 || state.size() != values->size()) {
    state.assign(values->size(), 0.0);
  }
  double const weight = 1.0 / static_cast<double>(std::min<std::uint64_t>(count, spec.count));
  for(auto [point, value] : enumerate(*values)) {
    double &acc = state[static_cast<std::size_t>(point)];
    switch(spec.mode) {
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
    case TraceMode::view:
    case TraceMode::blank:
      break;
    }
  }
}

/**
 * Applies a trace's math to one real channel: the difference or the power sum against its target.
 *
 * @param channel the channel of the processed frame, replaced by the result
 * @param target the target channel, with the same point count
 * @param sum true for the power sum (`+T<n>`), false for the difference (`T<n>`, `MEM<n>`)
 */
void math_channel(device::Channel &channel, device::Channel const &target, bool sum) {
  auto *const values = std::get_if<std::vector<float>>(&channel.data);
  auto const *const target_values = std::get_if<std::vector<float>>(&target.data);
  if(values == nullptr || target_values == nullptr || values->size() != target_values->size()) {
    return;
  }
  Scale const scale = scale_of(channel.unit);
  std::vector<float> result(values->size());
  for(auto [point, value] : enumerate(*values)) {
    auto const index = static_cast<std::size_t>(point);
    double const target_level = to_db((*target_values)[index], scale);
    result[index] = static_cast<float>(sum ? from_power(to_power(value, scale) + to_power((*target_values)[index], scale), scale)
                                           : to_db(value, scale) - target_level);
  }
  channel.data = std::move(result);
  if(!sum && scale != Scale::plain) { // a sum of two levels is a level in the same unit
    channel.unit = "dB";
  }
}

/**
 * Applies the memory math to one channel: data − memory in dB on a real channel, data / memory on a complex one.
 *
 * @param channel the channel of the processed frame, replaced by the result
 * @param memory the memory's channel with the same id, unit, complex flag and point count
 */
void apply_memory(device::Channel &channel, device::Channel const &memory) {
  auto *const values = std::get_if<std::vector<std::complex<float>>>(&channel.data);
  if(values == nullptr) {
    math_channel(channel, memory, false);
    return;
  }
  auto const &divisors = std::get<std::vector<std::complex<float>>>(memory.data); // the caller compared the signatures
  std::vector<std::complex<float>> result(values->size());
  for(auto [point, value] : enumerate(*values)) {
    result[static_cast<std::size_t>(point)] = value / divisors[static_cast<std::size_t>(point)];
  }
  channel.data = std::move(result);
  channel.unit = "";
}

/**
 * Whether a memory is a tracking generator's reference and the settings moved since: it was stored with the output on,
 * and a setting both frames carry differs.
 */
bool reference_outdated(device::Values const &stored, device::Values const &live) {
  auto const *const output = device::find_value(stored, "generator.output");
  if(output == nullptr || !device::same_value(*output, device::Value{true})) {
    return false;
  }
  return std::ranges::any_of(stored, [&live](auto const &entry) {
    auto const *const now = device::find_value(live, entry.first);
    return now != nullptr && !device::same_value(*now, entry.second);
  });
}

/**
 * The frame of a memory slot, when a math can run on it against this frame.
 *
 * @param memory the client's memory of the stream, or nullptr
 * @param name the slot's name, already checked
 * @param frame the processed frame
 *
 * @return the stored frame, or why the math does not apply
 */
std::expected<device::Frame const *, std::string> memory_frame(Memory const *memory, std::string const &name, device::Frame const &frame) {
  auto const slot = Memory::slot_of(name).value_or(0); // check() refuses a name that is not a slot
  device::Frame const *const stored = memory != nullptr ? memory->slots[slot].frame.get() : nullptr;
  if(stored == nullptr) {
    return std::unexpected("memory " + name + " holds no trace");
  }
  if(!same_axis(stored->x, frame.x)) {
    return std::unexpected("the memory's x axis does not match the frame's");
  }
  if(reference_outdated(stored->provenance, frame.provenance)) {
    return std::unexpected("the settings changed since the reference was stored with the output on");
  }
  return stored;
}

/**
 * The channel a trace's math reads: the other trace's delivered channel, or the memory's (first) channel.
 *
 * @param math the trace's math, not empty and already checked
 * @param frame the processed frame, before the trace math
 * @param positions the delivered channel index of each trace
 * @param memory the client's memory of the stream, or nullptr
 *
 * @return the channel, or why the math does not apply
 */
std::expected<device::Channel const *, std::string> math_target(std::string const &math, device::Frame const &frame,
                                                                std::array<std::optional<std::size_t>, trace_count> const &positions,
                                                                Memory const *memory) {
  if(math.starts_with("MEM")) {
    return memory_frame(memory, math, frame).transform([](device::Frame const *stored) { return &stored->channels.front(); });
  }
  auto const other = static_cast<std::size_t>(math.back() - '1');
  auto const delivered = positions[other];
  if(!delivered.has_value()) {
    return std::unexpected("trace " + std::to_string(other + 1) + " delivers no channel");
  }
  return &frame.channels[delivered.value()];
}

/**
 * The moving average: it rewrites a complex channel's points as the mean of the `h` points either side of it, clipped
 * to the trace, with h = round(percent / 100 · (count − 1) / 2); a window of no width changes nothing. A running sum
 * slides the window over the trace, so one pass does the work (O(n)).
 *
 * @param channel the channel of the processed frame
 * @param percent the aperture in % of the span, above 0
 */
void smooth_channel(device::Channel &channel, double percent) {
  auto *const values = std::get_if<std::vector<std::complex<float>>>(&channel.data);
  if(values == nullptr || percent <= 0 || values->size() < 2) {
    return;
  }
  auto const half = static_cast<std::size_t>(std::lround(percent / 100.0 * static_cast<double>(values->size() - 1) / 2.0));
  if(half == 0) {
    return;
  }
  std::vector<std::complex<float>> out(values->size());
  std::complex<double> sum{0, 0};
  std::size_t low = 0;
  std::size_t high = std::min(values->size() - 1, half);
  for(auto point : iota(low, high + 1)) {
    sum += static_cast<std::complex<double>>((*values)[point]);
  }
  for(auto index : iota(std::size_t{0}, values->size())) {
    auto const width = static_cast<double>(high - low + 1);
    out[index] = std::complex<float>{static_cast<float>(sum.real() / width), static_cast<float>(sum.imag() / width)};
    if(index + 1 < values->size()) {
      // The window slides one point: it drops the point that left it and takes the one that entered.
      std::size_t const next_low = index + 1 >= half ? index + 1 - half : 0;
      std::size_t const next_high = std::min(values->size() - 1, index + 1 + half);
      while(low < next_low) {
        sum -= static_cast<std::complex<double>>((*values)[low]);
        ++low;
      }
      while(high < next_high) {
        sum += static_cast<std::complex<double>>((*values)[++high]);
      }
    }
  }
  channel.data = std::move(out);
}

/**
 * Whether two settings correct a frame differently: the enabled transducers' kinds and points, the port extension while
 * on, or the enabled fixtures. A rename changes no value.
 *
 * @param held the settings in force
 * @param next the new ones
 *
 * @return true when the correction differs
 */
bool corrects_differently(Settings const &held, Settings const &next) {
  auto const factors = [](std::vector<TransducerSpec> const &chain) {
    std::vector<std::pair<TransducerKind, std::vector<TransducerPoint>>> out;
    for(auto const &factor : chain) {
      if(factor.enabled) {
        out.emplace_back(factor.kind, factor.points);
      }
    }
    return out;
  };
  auto const fixtures = [](std::vector<FixtureSpec> const &list) {
    std::vector<FixtureSpec> out;
    for(auto const &fixture : list) {
      if(fixture.enabled) {
        out.push_back(fixture);
        out.back().name.clear();
      }
    }
    return out;
  };
  auto const extension = [](ExtensionSpec const &spec) { return spec.on ? spec : ExtensionSpec{}; };
  return factors(held.transducers) != factors(next.transducers) || fixtures(held.fixtures) != fixtures(next.fixtures) ||
         extension(held.extension) != extension(next.extension);
}

} // namespace

std::optional<std::size_t> Memory::slot_of(std::string const &name) {
  if(name.size() == 4 && name.starts_with("MEM")) {
    auto const index = static_cast<std::size_t>(name[3] - '1');
    if(index < slot_count) {
      return index;
    }
  }
  return std::nullopt;
}

Processor::Processor(Settings settings) : current(std::move(settings)), pinned(current.markers.size()) {}

void Processor::configure(Settings settings) {
  for(auto [index, spec] : enumerate(settings.traces)) {
    TraceSpec const &old = current.traces[static_cast<std::size_t>(index)];
    TraceState &state = states[static_cast<std::size_t>(index)];
    if(spec.mode == TraceMode::view && old.mode != TraceMode::view) {
      // The switch to view freezes the last result instead of restarting it.
      state.frozen = state.last_delivered;
      state.frozen_count = state.count > 0 ? state.count : 1;
      state.frozen_sweeps = state.sweeps > 0 ? state.sweeps : 1;
      state.count = 0;
      state.sweeps = 0;
      state.held.clear();
      state.last_delivered.reset();
      state.last_sequence = 0;
      state.last_sweep_count.reset();
      state.held_x = device::Axis{};
      state.held_source.clear();
      state.held_provenance.clear();
    } else if(old.mode != spec.mode || old.source != spec.source || old.count != spec.count) {
      state = TraceState{};
    }
  }
  // A changed correction restarts the averages and holds like a changed device setting; a view stays frozen.
  if(corrects_differently(current, settings)) {
    transducer_sum = {};
    for(auto [index, spec] : enumerate(settings.traces)) {
      if(spec.mode != TraceMode::view) {
        states[static_cast<std::size_t>(index)] = TraceState{};
      }
    }
  }
  std::vector<std::optional<double>> kept(settings.markers.size());
  for(auto [index, marker] : enumerate(settings.markers)) {
    if(auto const old = std::ranges::find(current.markers, marker); old != current.markers.end()) {
      kept[static_cast<std::size_t>(index)] = pinned[static_cast<std::size_t>(old - current.markers.begin())];
    }
  }
  current = std::move(settings);
  pinned = std::move(kept);
}

void Processor::reset() { states = {}; }

void Processor::advance(TraceState &state, device::Frame const &frame, device::Channel const &source, std::string const &provenance) {
  std::string signature = source_signature(source);
  if(state.count == 0 || !same_axis(state.held_x, frame.x) || signature != state.held_source || provenance != state.held_provenance) {
    state.count = 0;
    state.sweeps = 0;
    state.held.clear();
    state.held_x = frame.x;
    state.held_source = std::move(signature);
    state.held_provenance = provenance;
  }
  if(state.count == 0) {
    state.count = 1;
    state.sweeps = 1;
  } else {
    state.count += 1;
    state.sweeps += sweeps_between(frame, state.last_sequence, state.last_sweep_count);
  }
  state.last_sequence = frame.sequence;
  state.last_sweep_count = frame.device_sweep_count;
}

std::optional<Result> Processor::process(std::shared_ptr<device::Frame const> const &raw, device::Schema const &schema,
                                         std::uint64_t settings_sequence, Memory const *memory) {
  if(raw == nullptr || !raw->complete || raw->y.has_value() || raw->settings_sequence < settings_sequence) {
    return std::nullopt;
  }
  // The transducer chain, or the port extension and the fixtures, correct the device's trace before anything else reads it.
  CorrectedFrame const corrected = correct(raw, schema);
  Result result;
  result.frame = corrected.frame;
  result.corrected = corrected.applied;
  result.correction_warnings = corrected.warnings;
  // The device's own provenance restarts holds: the chain's entry carries factor names, and a rename changes no value.
  Positions positions;
  bool const processing = deliver_traces(result, positions, device::to_json(raw->provenance).dump());
  // The gate and then the smoothing rewrite the complex channels before anything below reads them, as the ZNB's gate does.
  transform_time_domain(result);
  smooth(result);
  if(processing) {
    std::string const device_mode = tag_value_of(*corrected.frame, schema, "spectrum.trace_mode");
    if(!device_mode.empty() && device_mode != "clear_write") {
      result.device_trace_mode = device_mode;
    }
  }
  // The last frame layer 2 delivered for the client, before the trace math.
  processed = result.frame;
  processed_places = positions;
  measure_frame(result, schema);
  apply_trace_math(result, positions, memory);
  apply_memory_math(result, memory);
  place_markers(result, positions, schema, memory);
  // The limit lines evaluate after the markers: a relative line may reference a marker's readout of this frame.
  check_limit_lines(result, positions, schema);
  check_ripple_tables(result, positions);
  add_delays(result);
  return result;
}

device::Channel Processor::run_trace(TraceSpec const &spec, TraceState &state, device::Frame const &frame, device::Channel const &source,
                                     std::string const &provenance, TraceResult &entry) {
  device::Channel channel = source;
  switch(spec.mode) {
  case TraceMode::view:
    if(!state.frozen.has_value()) {
      state.frozen = channel;
      state.frozen_count = 1;
      state.frozen_sweeps = 1;
    }
    channel = *state.frozen;
    entry.count = state.frozen_count;
    entry.sweeps = state.frozen_sweeps;
    break;
  case TraceMode::average:
  case TraceMode::max_hold:
  case TraceMode::min_hold:
    advance(state, frame, source, provenance);
    apply(spec, state.count, state.held, channel);
    entry.count = state.count;
    entry.sweeps = state.sweeps;
    break;
  case TraceMode::clear_write:
  case TraceMode::blank:
    break;
  }
  return channel;
}

bool Processor::deliver_traces(Result &result, Positions &positions, std::string const &provenance) {
  device::Frame const &frame = *result.frame;
  // One channel per non-blank trace whose source the frame carries, in trace-number order, then the raw channels no
  // non-blank trace sources.
  std::vector<device::Channel> delivered;
  std::vector<bool> sourced(frame.channels.size(), false);
  bool processing = false;
  for(auto [index, spec] : enumerate(current.traces)) {
    TraceState &state = states[static_cast<std::size_t>(index)];
    if(spec.mode == TraceMode::blank) {
      state = TraceState{};
      continue;
    }
    std::optional<std::size_t> found = first_channel(frame, spec.source);
    if(spec.source.empty() && !frame.channels.empty()) {
      found = 0; // the stream's first channel
    }
    if(!found.has_value()) {
      state = TraceState{}; // the source left the stream: no delivery, no entry, the state cleared
      continue;
    }
    sourced[found.value()] = true;
    device::Channel const &source = frame.channels[found.value()];
    TraceResult entry{.id = static_cast<std::uint32_t>(index + 1),
                      .source = source.id,
                      .mode = spec.mode,
                      .average_count = spec.count,
                      .count = 1,
                      .sweeps = 1,
                      .math_reason = {}};
    device::Channel channel = run_trace(spec, state, frame, source, provenance, entry);
    processing = processing || spec.mode != TraceMode::clear_write;
    if(spec.mode == TraceMode::view && data_points(channel) != axis_points(frame.x)) {
      // A frozen result of another point count cannot ride this frame, whose channels each hold x.count values; the
      // freeze keeps, and this frame delivers no channel and no entry.
      continue;
    }
    state.last_delivered = channel;
    positions[static_cast<std::size_t>(index)] = delivered.size();
    delivered.push_back(std::move(channel));
    result.traces.push_back(std::move(entry));
  }
  if(!delivered.empty()) {
    for(auto [index, channel] : enumerate(frame.channels)) {
      if(!sourced[static_cast<std::size_t>(index)]) {
        delivered.push_back(channel);
      }
    }
    auto assembled = std::make_shared<device::Frame>(frame);
    assembled->channels = std::move(delivered);
    result.frame = std::move(assembled);
  }
  return processing;
}

void Processor::transform_time_domain(Result &result) const {
  if(!current.time_domain.has_value() || current.time_domain->mode == "off") {
    return;
  }
  std::vector<std::optional<std::vector<std::complex<float>>>> gated;
  TimeDomainResult transformed = time_domain_of(*result.frame, *current.time_domain, gated);
  if(transformed.gate.has_value()) {
    auto gated_frame = std::make_shared<device::Frame>(*result.frame);
    std::size_t complex_index = 0;
    for(auto &channel : gated_frame->channels) {
      if(!is_complex(channel)) {
        continue;
      }
      if(complex_index < gated.size()) {
        if(auto const &response = gated[complex_index]; response.has_value()) {
          channel.data = response.value();
        }
      }
      ++complex_index;
    }
    // The frame's provenance says the gate is on: a `time_gate` entry carrying the gate's two edges in seconds.
    TimeGateSpec const &gate = transformed.gate.value();
    gated_frame->provenance.emplace_back("time_gate", device::Table{.columns = {"start", "stop"}, .rows = {{gate.start, gate.stop}}});
    result.frame = std::move(gated_frame);
  }
  result.time_domain = std::move(transformed);
}

void Processor::smooth(Result &result) const {
  if(current.smoothing <= 0 || !std::ranges::any_of(result.frame->channels, is_complex)) {
    return;
  }
  auto smoothed = std::make_shared<device::Frame>(*result.frame);
  for(auto &channel : smoothed->channels) {
    smooth_channel(channel, current.smoothing);
  }
  result.frame = std::move(smoothed);
}

void Processor::measure_frame(Result &result, device::Schema const &schema) const {
  // The measurement reads the processed frame's first channel, before the trace math.
  if(current.measurement.has_value()) {
    TraceMode const mode = result.traces.empty() ? TraceMode::clear_write : result.traces.front().mode;
    result.measurement = evaluate_measurement(*result.frame, schema, *current.measurement, mode, current.excursion);
  }
}

void Processor::apply_trace_math(Result &result, Positions const &positions, Memory const *memory) const {
  if(std::ranges::all_of(current.traces, [](TraceSpec const &spec) { return spec.math.empty(); })) {
    return;
  }
  auto mathed = std::make_shared<device::Frame>(*result.frame);
  for(auto [index, spec] : enumerate(current.traces)) {
    auto const delivered = positions[static_cast<std::size_t>(index)];
    if(spec.math.empty() || !delivered.has_value()) {
      continue;
    }
    std::size_t const position = delivered.value();
    TraceResult &entry = result.traces[position];
    device::Channel &channel = mathed->channels[position];
    // result.frame still holds the channels before the math.
    auto const target = math_target(spec.math, *result.frame, positions, memory);
    if(!target.has_value()) {
      entry.math_reason = target.error();
    } else if(is_complex(channel)) {
      entry.math_reason = "the trace math does not apply to a complex channel";
    } else if(target.value()->unit != channel.unit) {
      entry.math_reason = "the units of the two traces differ";
    } else {
      math_channel(channel, *target.value(), spec.math.starts_with("+"));
    }
  }
  result.frame = std::move(mathed);
}

void Processor::apply_memory_math(Result &result, Memory const *memory) const {
  if(current.memory_math.empty()) {
    return;
  }
  result.memory_math = current.memory_math;
  auto const stored = memory_frame(memory, current.memory_math, *result.frame);
  if(!stored.has_value()) {
    result.memory_math_reason = stored.error();
    return;
  }
  auto const &held = stored.value()->channels;
  auto mathed = std::make_shared<device::Frame>(*result.frame);
  if(!held.empty() && !is_complex(held.front())) {
    // A real memory holds one channel, which every real channel of its unit is compared against.
    bool applied = false;
    for(auto &channel : mathed->channels) {
      if(!is_complex(channel) && channel.unit == held.front().unit) {
        apply_memory(channel, held.front());
        applied = true;
      }
    }
    if(!applied) {
      result.memory_math_reason = "the memory's channels do not match the frame's";
      return;
    }
  } else {
    if(channels_signature(held) != channels_signature(mathed->channels)) {
      result.memory_math_reason = "the memory's channels do not match the frame's";
      return;
    }
    for(auto [index, channel] : enumerate(mathed->channels)) {
      apply_memory(channel, held[static_cast<std::size_t>(index)]);
    }
  }
  result.frame = std::move(mathed);
}

std::optional<std::size_t> Processor::place_of(device::Frame const &frame, device::Id const &channel, std::uint8_t trace_no,
                                               Positions const &positions) const {
  std::size_t const trace = trace_no - 1U; // check() refuses a trace_no outside 1-6
  return read_channel(frame, channel, positions[trace], current.traces[trace].source);
}

void Processor::place_markers(Result &result, Positions const &positions, device::Schema const &schema, Memory const *memory) {
  // A marker that does not track is an x marker at its pin once its search found it.
  std::vector<MarkerSpec> rules = current.markers;
  for(auto [index, rule] : enumerate(rules)) {
    if(auto const &pin = pinned[static_cast<std::size_t>(index)]; pin.has_value()) {
      rule.kind = MarkerKind::x;
      rule.x = pin.value();
    }
  }
  // A live marker sits on its trace's delivered channel; one whose trace is blank or whose source left reads the first
  // delivered channel with its source id.
  std::vector<MarkerPlace> places(rules.size());
  for(auto [index, rule] : enumerate(rules)) {
    places[static_cast<std::size_t>(index)] = {.channel = place_of(*result.frame, rule.channel, rule.trace_no, positions),
                                               .mode = current.traces[rule.trace_no - 1U].mode};
  }
  result.markers = evaluate_on_traces(result, rules, schema, memory, current.excursion, places, current.delay_aperture);
  for(auto [index, rule] : enumerate(rules)) {
    bool const searched = rule.kind == MarkerKind::peak || rule.kind == MarkerKind::min || rule.kind == MarkerKind::next_peak ||
                          rule.kind == MarkerKind::peak_left || rule.kind == MarkerKind::peak_right;
    if(rule.enabled && !rule.track && searched) {
      auto const found = std::ranges::find_if(result.markers, [&rule](Readout const &readout) { return readout.id == rule.id; });
      if(found != result.markers.end() && found->found) {
        pinned[static_cast<std::size_t>(index)] = found->x;
      }
    }
  }
}

void Processor::check_limit_lines(Result &result, Positions const &positions, device::Schema const &schema) const {
  if(current.limits.empty()) {
    return;
  }
  std::vector<std::optional<std::size_t>> places;
  places.reserve(current.limits.size());
  for(auto const &line : current.limits) {
    places.push_back(place_of(*result.frame, line.channel, line.trace_no, positions));
  }
  result.limits = evaluate_limits(*result.frame, schema, current.limits, places, result.markers, current.delay_aperture);
}

void Processor::check_ripple_tables(Result &result, Positions const &positions) const {
  if(current.ripple.empty()) {
    return;
  }
  std::vector<std::optional<std::size_t>> places;
  places.reserve(current.ripple.size());
  for(auto const &table : current.ripple) {
    places.push_back(place_of(*result.frame, "", table.trace_no, positions));
  }
  result.ripple = evaluate_ripple(*result.frame, current.ripple, places, current.delay_aperture);
}

void Processor::add_delays(Result &result) const {
  // The frequency axis gives the coords; a channel whose size differs from it gets no delay (group_delay refuses it).
  if(!std::ranges::any_of(result.frame->channels, is_complex)) {
    return;
  }
  auto const coords = x_values(result.frame->x, axis_points(result.frame->x));
  for(auto const &channel : result.frame->channels) {
    if(!is_complex(channel) || result.delay.contains(channel.id)) {
      continue;
    }
    result.delay.emplace(channel.id, group_delay(channel, coords, current.delay_aperture));
    result.unwrap.emplace(channel.id, unwrapped_phase(channel));
  }
}

} // namespace rfbench::measure
