#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"
#include "rfbench/measure/measure.hpp"
#include "rfbench/transport/contract.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

bool same_values(device::Values const &left, device::Values const &right) {
  return std::ranges::equal(
      left, right, [](auto const &one, auto const &other) { return one.first == other.first && device::same_value(one.second, other.second); });
}

/** Whether what was held from a frame on `axis` with `held` still belongs with this one. */
bool same_setup(device::Axis const &axis, device::Values const &held, device::Frame const &frame, device::Values const &provenance) {
  return axis == frame.x && same_values(provenance, held);
}

/** By `channel`, else the trace's delivered channel, else the first delivered one with the trace's source id. */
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

/** The source channel of each trace: none of a blank one or when the source left the stream. */
Positions sources_of(Traces const &traces, device::Frame const &frame) {
  Positions sources;
  for(auto const &[spec, source] : std::views::zip(traces, sources)) {
    if(spec.mode != TraceMode::blank) {
      source = spec.source.empty() && !frame.channels.empty() ? 0 : first_channel(frame, spec.source);
    }
  }
  return sources;
}

/** Moves the channels no trace sources behind the delivered ones. */
void append_unsourced(std::vector<device::Channel> &delivered, Positions const &sources, std::vector<device::Channel> channels) {
  for(auto [index, channel] : enumerate(channels)) {
    if(!std::ranges::contains(sources, std::optional{static_cast<std::size_t>(index)})) {
      delivered.push_back(std::move(channel));
    }
  }
}

/** By the device's sweep counter when both frames carry it, else by the sequence; at least 1. */
std::uint64_t sweeps_between(device::Frame const &frame, std::uint64_t last_sequence, std::optional<std::uint64_t> last_sweep_count) {
  if(frame.device_sweep_count.has_value() && last_sweep_count.has_value() && *frame.device_sweep_count > *last_sweep_count) {
    return *frame.device_sweep_count - *last_sweep_count;
  }
  return frame.sequence > last_sequence ? frame.sequence - last_sequence : 1;
}

/** `into` turns a value into what the average adds up, `back` the average into a value, `level` into what a hold compares. */
template <typename Held, typename Sample, typename Into, typename Back, typename Level>
void accumulate(TraceSpec const &spec, std::uint64_t count, std::vector<Held> &held, std::vector<std::uint64_t> &counts, std::vector<Sample> &values,
                std::size_t fresh, Into into, Back back, Level level) {
  bool const first = count == 1 || held.size() != values.size();
  if(first) {
    held.assign(values.size(), Held{});
    counts.assign(values.size(), 0);
  }
  for(auto [point, value] : enumerate(values)) {
    Held &acc = held[static_cast<std::size_t>(point)];
    if(!first && static_cast<std::size_t>(point) >= fresh) {
      value = static_cast<Sample>(spec.mode == TraceMode::average ? back(acc) : acc);
      continue;
    }
    Held const next = static_cast<Held>(value);
    // One point without a value must not stay: what is held is replaced, what arrives is left out.
    bool const take = first || std::isnan(level(acc));
    switch(spec.mode) {
    case TraceMode::average:
      if(take) {
        acc = into(next);
        counts[static_cast<std::size_t>(point)] = std::isnan(level(next)) ? 0 : 1;
      } else if(!std::isnan(level(next))) {
        auto const had = std::min<std::uint64_t>(++counts[static_cast<std::size_t>(point)], spec.count);
        acc += (into(next) - acc) * (1.0 / static_cast<double>(had));
      }
      value = static_cast<Sample>(back(acc));
      break;
    case TraceMode::max_hold:
      acc = take || level(next) > level(acc) ? next : acc;
      value = static_cast<Sample>(acc);
      break;
    case TraceMode::min_hold:
      acc = take || level(next) < level(acc) ? next : acc;
      value = static_cast<Sample>(acc);
      break;
    case TraceMode::clear_write:
    case TraceMode::view:
    case TraceMode::blank:
      break;
    }
  }
}

std::complex<float> combined(std::complex<float> value, std::complex<float> other, char operation) {
  switch(operation) {
  case '+':
    return value + other;
  case '*':
    return value * other;
  case '/':
    return value / other;
  default:
    return value - other;
  }
}

/** Levels: their difference in dB or their sum in power. */
void math_channel(device::Channel &channel, device::Channel const &target, char operation)
    RFBENCH_PRE(is_complex(channel) == is_complex(target) && (is_complex(channel) || operation == '-' || operation == '+')) {
  if(auto *const points = std::get_if<std::vector<std::complex<float>>>(&channel.data); points != nullptr) {
    auto const &others = std::get<std::vector<std::complex<float>>>(target.data);
    RFBENCH_ASSERT(others.size() == points->size());
    for(auto [point, value] : enumerate(*points)) {
      value = combined(value, others[static_cast<std::size_t>(point)], operation);
    }
    channel.unit = "";
    return;
  }
  auto *const values = std::get_if<std::vector<float>>(&channel.data);
  auto const *const target_values = std::get_if<std::vector<float>>(&target.data);
  if(values == nullptr || target_values == nullptr || values->size() != target_values->size()) {
    return;
  }
  bool const sum = operation == '+';
  Scale const scale = scale_of(channel.unit);
  for(auto const &[value, other] : std::views::zip(*values, *target_values)) {
    value = static_cast<float>(sum ? from_power(to_power(value, scale) + to_power(other, scale), scale) : to_db(value, scale) - to_db(other, scale));
  }
  if(!sum && scale != Scale::plain) { // a sum of two levels is a level in the same unit
    channel.unit = "dB";
  }
}

/** False for a unit without a level in dB. */
bool offset_channel(device::Channel &channel, double offset) RFBENCH_PRE(std::isfinite(offset)) {
  if(auto *const points = std::get_if<std::vector<std::complex<float>>>(&channel.data); points != nullptr) {
    auto const factor = static_cast<float>(std::pow(10.0, offset / 20));
    std::ranges::for_each(*points, [factor](auto &value) { value *= factor; });
    return true;
  }
  Scale const scale = scale_of(channel.unit);
  if(scale == Scale::plain) {
    return false;
  }
  for(float &value : std::get<std::vector<float>>(channel.data)) {
    value = static_cast<float>(scale == Scale::db ? value + offset : value * from_db(offset, scale));
  }
  return true;
}

/** A tracking generator's reference: stored with the output on, and a setting both frames carry differs. */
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

/** A file's points at the frame's frequencies, linear in real and imaginary part; NaN outside them. */
std::expected<device::Channel, std::string> resampled(device::Frame const &file, device::Axis const &axis) {
  device::Channel const &stored = file.channels.front();
  auto const *const values = std::get_if<std::vector<std::complex<float>>>(&stored.data);
  if(values == nullptr || file.x.unit != axis.unit) {
    return std::unexpected("the memory's x axis does not match the frame's");
  }
  auto const from = x_values(file.x, values->size());
  auto const wanted = x_values(axis, axis_points(axis));
  std::vector<std::complex<float>> moved(wanted.size(), {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::quiet_NaN()});
  constexpr double edge = 1e-9; // the text of a file rounds its frequencies
  for(auto [index, value] : enumerate(moved)) {
    double const freq = wanted[static_cast<std::size_t>(index)];
    if(freq < from.front() * (1 - edge) || freq > from.back() * (1 + edge)) {
      continue;
    }
    auto const above = static_cast<std::size_t>(std::ranges::lower_bound(from, freq) - from.begin());
    std::size_t const right = std::min(above, from.size() - 1);
    std::size_t const left = right == 0 ? 0 : right - 1;
    double const share = right == left ? 0 : std::min((freq - from[left]) / (from[right] - from[left]), 1.0);
    value = (*values)[left] + (((*values)[right] - (*values)[left]) * static_cast<float>(share));
  }
  return device::Channel{.id = stored.id, .unit = stored.unit, .data = std::move(moved)};
}

/** `frame` is the one before the trace math; the target lives as long as it and the memory. */
std::expected<std::shared_ptr<device::Channel const>, std::string> math_target(TraceMath const &math, device::Frame const &frame,
                                                                               Positions const &positions, Memory const *memory) {
  if(math.memory == 0) {
    auto const delivered = positions[math.trace];
    if(!delivered.has_value()) {
      return std::unexpected("trace " + std::to_string(math.trace + 1) + " delivers no channel");
    }
    return std::shared_ptr<device::Channel const>{std::shared_ptr<void>{}, &frame.channels[*delivered]};
  }
  device::Frame const *const stored = memory != nullptr ? memory->slots[math.trace][math.memory - 1U].frame.get() : nullptr;
  if(stored == nullptr) {
    return std::unexpected("trace " + std::to_string(math.trace + 1) + " has no memory " + std::to_string(math.memory));
  }
  if(device::find_value(stored->provenance, touchstone_file) != nullptr) {
    return resampled(*stored, frame.x).transform([](device::Channel channel) { return std::make_shared<device::Channel const>(std::move(channel)); });
  }
  if(stored->x != frame.x) {
    return std::unexpected("the memory's x axis does not match the frame's");
  }
  if(reference_outdated(stored->provenance, frame.provenance)) {
    return std::unexpected("the settings changed since the reference was stored with the output on");
  }
  return std::shared_ptr<device::Channel const>{std::shared_ptr<void>{}, &stored->channels.front()};
}

/**
 * The mean of the finite points of the h either side, clipped to the trace: h = round(percent / 100 · (count − 1) / 2). A point that
 * has no value keeps none.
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
  std::size_t finite = 0;
  auto const is_finite = [](std::complex<float> value) { return std::isfinite(value.real()) && std::isfinite(value.imag()); };
  // A point that is no number would stay in the running sum for good.
  auto const count_in = [&](std::size_t point, int sign) {
    if(is_finite((*values)[point])) {
      sum += static_cast<double>(sign) * static_cast<std::complex<double>>((*values)[point]);
      finite = sign > 0 ? finite + 1 : finite - 1;
    }
  };
  std::size_t low = 0;
  std::size_t high = std::min(values->size() - 1, half);
  for(auto point : iota(low, high + 1)) {
    count_in(point, 1);
  }
  for(auto index : iota(std::size_t{0}, values->size())) {
    RFBENCH_ASSERT(low <= index && index <= high && high < values->size());
    auto const width = static_cast<double>(finite);
    out[index] = is_finite((*values)[index]) ? std::complex<float>{static_cast<float>(sum.real() / width), static_cast<float>(sum.imag() / width)}
                                             : (*values)[index];
    if(index + 1 < values->size()) {
      std::size_t const next_low = index + 1 >= half ? index + 1 - half : 0;
      std::size_t const next_high = std::min(values->size() - 1, index + 1 + half);
      while(low < next_low) {
        count_in(low, -1);
        ++low;
      }
      while(high < next_high) {
        count_in(++high, 1);
      }
    }
  }
  channel.data = std::move(out);
}

/** A rename changes no value. */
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
  return held.level_offset != next.level_offset || factors(held.transducers) != factors(next.transducers) ||
         fixtures(held.fixtures) != fixtures(next.fixtures) || extension(held.extension) != extension(next.extension) ||
         held.reference_ohm != next.reference_ohm;
}

/** The transform, and with the gate on the gated response in place of each complex channel. */
void transform_time_domain(Result &result, Settings const &current) {
  if(!current.time_domain.has_value() || current.time_domain->mode == TimeMode::off) {
    return;
  }
  auto [transformed, gated] = time_domain_of(*result.frame, *current.time_domain);
  if(transformed.gate.has_value()) {
    auto gated_frame = std::make_shared<device::Frame>(*result.frame);
    for(auto [channel, response] : std::views::zip(gated_frame->channels, gated)) {
      if(response.has_value()) {
        channel.data = std::move(response.value());
      }
    }
    TimeGateSpec const &gate = transformed.gate.value();
    gated_frame->provenance.emplace_back("time_gate", device::Table{.columns = {"start", "stop"}, .rows = {{gate.start, gate.stop}}});
    result.frame = std::move(gated_frame);
  }
  result.time_domain = std::move(transformed);
}

void smooth(Result &result, Positions const &positions, Settings const &current) {
  if(std::ranges::all_of(current.traces, [](TraceSpec const &spec) { return spec.smoothing <= 0; })) {
    return;
  }
  auto smoothed = std::make_shared<device::Frame>(*result.frame);
  for(auto [index, spec] : enumerate(current.traces)) {
    if(auto const place = positions[static_cast<std::size_t>(index)]; place.has_value()) {
      smooth_channel(smoothed->channels[*place], spec.smoothing);
    }
  }
  result.frame = std::move(smoothed);
}

/** The frame channel a marker, a limit line or a ripple table of a trace reads. */
std::optional<std::size_t> place_of(device::Frame const &frame, device::Id const &channel, std::uint8_t trace_no, Settings const &current,
                                    Positions const &positions) {
  std::size_t const trace = trace_no - 1U;
  RFBENCH_ASSERT(trace < current.traces.size()); // check() refuses any other
  return read_channel(frame, channel, positions[trace], current.traces[trace].source);
}

/** Each trace's math against another trace or a memory, then its offset. */
void apply_trace_math(Result &result, Positions const &positions, Settings const &current, Memory const *memory) {
  auto const untouched = [](TraceSpec const &spec) { return spec.math.empty() && spec.offset == 0; };
  if(std::ranges::all_of(current.traces, untouched)) {
    return;
  }
  auto mathed = std::make_shared<device::Frame>(*result.frame);
  for(auto [index, spec] : enumerate(current.traces)) {
    auto const delivered = positions[static_cast<std::size_t>(index)];
    if(untouched(spec) || !delivered.has_value()) {
      continue;
    }
    std::size_t const position = delivered.value();
    RFBENCH_ASSERT(position < result.traces.size());
    TraceResult &entry = result.traces[position];
    device::Channel &channel = mathed->channels[position];
    // result.frame still holds the channels before the math.
    if(auto const math = parse_math(spec.math)) {
      auto const target = math_target(*math, *result.frame, positions, memory);
      if(!target.has_value()) {
        entry.math_reason = target.error();
      } else if(is_complex(channel) != is_complex(*target.value()) || target.value()->unit != channel.unit) {
        entry.math_reason = "the units of the two traces differ";
      } else if(!is_complex(channel) && (math->op == '*' || math->op == '/')) {
        entry.math_reason = "× and ÷ need a complex trace";
      } else {
        math_channel(channel, *target.value(), math->op);
      }
    }
    if(spec.offset != 0 && entry.math_reason.empty() && !offset_channel(channel, spec.offset)) {
      entry.math_reason = "an offset in dB needs a level";
    }
  }
  result.frame = std::move(mathed);
}

/** On the same delivered channels as the limit lines. */
void check_ripple_tables(Result &result, Positions const &positions, Settings const &current) {
  if(current.ripple.empty()) {
    return;
  }
  std::vector<std::optional<std::size_t>> places;
  places.reserve(current.ripple.size());
  for(auto const &table : current.ripple) {
    places.push_back(place_of(*result.frame, "", table.trace_no, current, positions));
  }
  result.ripple = evaluate_ripple(*result.frame, current.ripple, places, current.delay_aperture);
}

/** Group delay and unwrapped phase of every complex channel. */
void add_delays(Result &result, DelayAperture const &aperture) {
  if(!std::ranges::any_of(result.frame->channels, is_complex)) {
    return;
  }
  auto const coords = x_values(result.frame->x, axis_points(result.frame->x));
  for(auto const &channel : result.frame->channels) {
    auto const &phase = result.unwrap.emplace_back(unwrapped_phase(channel)); // empty for a real channel
    result.delay.push_back(phase.size() == coords.size() ? delay_of(phase, coords, aperture) : std::vector<double>{});
  }
}

} // namespace

std::optional<TraceMath> parse_math(std::string_view text) {
  if(text.empty() || !std::string_view{"-+*/"}.contains(text.front())) {
    return std::nullopt;
  }
  char const operation = text.front();
  text.remove_prefix(1);
  auto const number = [&text](char letter, std::size_t limit) -> std::size_t { // 0: none
    std::size_t value = 0;
    if(!text.starts_with(letter)) {
      return 0;
    }
    text.remove_prefix(1);
    auto const [stop, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    text.remove_prefix(static_cast<std::size_t>(stop - text.data()));
    return error == std::errc{} && value <= limit ? value : 0;
  };
  std::size_t const trace = number('T', trace_limit);
  bool const live = text.empty();
  std::size_t const memory = live ? 0 : number('M', memory_limit);
  if(trace == 0 || !text.empty() || (!live && memory == 0)) {
    return std::nullopt;
  }
  return TraceMath{.op = operation, .trace = trace - 1, .memory = static_cast<std::uint8_t>(memory)};
}

Processor::Processor(Settings settings)
    : current(std::move(settings)), history{.pinned = std::vector<std::optional<double>>(current.markers.size())} {}

void Processor::configure(Settings settings) {
  for(auto [index, spec] : enumerate(settings.traces)) {
    TraceSpec const &old = current.traces[static_cast<std::size_t>(index)];
    TraceState &state = history.states[static_cast<std::size_t>(index)];
    if(spec.mode == TraceMode::view && old.mode != TraceMode::view) {
      // The switch to view freezes the last result instead of restarting it.
      state = TraceState{.frozen = state.last_delivered,
                         .shown_x = state.shown_x,
                         .frozen_count = state.count > 0 ? state.count : 1,
                         .frozen_sweeps = state.sweeps > 0 ? state.sweeps : 1};
    } else if(old.mode != spec.mode || old.source != spec.source || old.count != spec.count) {
      state = TraceState{};
    }
  }
  // A changed correction restarts the averages and holds like a changed device setting; a view stays frozen.
  bool const corrections = corrects_differently(current, settings);
  if(corrections) {
    transducer_sum = {};
    for(auto [index, spec] : enumerate(settings.traces)) {
      if(spec.mode != TraceMode::view) {
        history.states[static_cast<std::size_t>(index)] = TraceState{};
      }
    }
  }
  if(settings.limits != current.limits || corrections) {
    history.limits_before.reset();
  }
  if(settings.measurement != current.measurement || settings.excursion != current.excursion || corrections) {
    history.measured.reset();
  }
  std::vector<std::optional<double>> kept(settings.markers.size());
  for(auto [index, marker] : enumerate(settings.markers)) {
    if(auto const old = std::ranges::find(current.markers, marker); old != current.markers.end()) {
      kept[static_cast<std::size_t>(index)] = history.pinned[static_cast<std::size_t>(old - current.markers.begin())];
    }
  }
  current = std::move(settings);
  history.pinned = std::move(kept);
}

void Processor::reset() {
  history.states = {};
  history.measured.reset();
  history.limits_before.reset();
}

bool Processor::advance(TraceState &state, device::Frame const &frame, device::Channel const &source, device::Values const &provenance) {
  if(state.count == 0 || !same_setup(state.held_x, state.held_provenance, frame, provenance) || source.id != state.held_source ||
     source.unit != state.held_unit || is_complex(source) != state.held_is_complex) {
    state.count = 0;
    state.sweeps = 0;
    state.held.clear();
    state.held_complex.clear();
    state.held_counts.clear();
    state.held_x = frame.x;
    state.held_source = source.id;
    state.held_unit = source.unit;
    state.held_is_complex = is_complex(source);
    state.held_provenance = provenance;
  }
  if(state.count > 0 && frame.sequence == state.last_sequence) {
    return false;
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
  return true;
}

std::optional<Result> Processor::process(std::shared_ptr<device::Frame const> const &raw, device::Schema const &schema,
                                         std::uint64_t settings_sequence, Memory const *memory) {
  if(raw == nullptr || (!raw->complete && !raw->swept.has_value()) || raw->y.has_value() || raw->settings_sequence < settings_sequence) {
    return std::nullopt;
  }
  if(raw->swept.has_value()) {
    // The averages and holds count only whole sweeps.
    auto kept = history;
    auto result = evaluate(raw, schema, memory);
    history = std::move(kept);
    return result;
  }
  return evaluate(raw, schema, memory);
}

Result Processor::evaluate(std::shared_ptr<device::Frame const> const &raw, device::Schema const &schema, Memory const *memory) {
  // The corrections apply to the device's trace before anything else reads it.
  CorrectedFrame corrected = correct(raw, schema);
  Result result;
  result.frame = corrected.frame;
  result.corrected = corrected.applied || !corrected.warnings.empty(); // why it does not apply, too
  result.correction_warnings = std::move(corrected.warnings);
  // The device's own provenance restarts holds: the chain's entry carries factor names, and a rename changes no value.
  if(!same_setup(history.axis, history.provenance, *raw, raw->provenance)) {
    history.measured.reset();
    history.limits_before.reset();
    history.axis = raw->x;
    history.provenance = raw->provenance;
  }
  Positions positions;
  bool const processing = deliver_traces(result, positions, raw->provenance);
  // The gate and then the smoothing rewrite the complex channels before anything below reads them, as the ZNB's gate does.
  transform_time_domain(result, current);
  smooth(result, positions, current);
  if(processing) {
    std::string const device_mode = tag_value_of(*corrected.frame, schema, "spectrum.trace_mode");
    if(!device_mode.empty() && device_mode != "clear_write") {
      result.device_trace_mode = device_mode;
    }
  }
  // Before the trace math.
  history.processed = result.frame;
  history.processed_places = positions;
  measure_frame(result, *corrected.frame, schema);
  apply_trace_math(result, positions, current, memory);
  place_markers(result, positions, schema, memory);
  // The limit lines evaluate after the markers: a relative line may reference a marker's readout of this frame.
  check_limit_lines(result, positions, schema);
  check_ripple_tables(result, positions, current);
  add_delays(result, current.delay_aperture);
  return result;
}

void Processor::run_trace(TraceSpec const &spec, TraceState &state, device::Frame const &frame, device::Channel &channel,
                          device::Values const &provenance, TraceResult &entry) {
  switch(spec.mode) {
  case TraceMode::view:
    if(state.frozen == nullptr) {
      state.frozen = std::make_shared<device::Channel const>(std::move(channel));
      state.frozen_count = 1;
      state.frozen_sweeps = 1;
      state.shown_x = frame.x;
    }
    channel = *state.frozen;
    entry.count = state.frozen_count;
    entry.sweeps = state.frozen_sweeps;
    break;
  case TraceMode::average:
  case TraceMode::max_hold:
  case TraceMode::min_hold: {
    std::size_t const fresh = advance(state, frame, channel, provenance) ? frame.swept.value_or(std::numeric_limits<std::uint32_t>::max()) : 0;
    if(auto *const points = std::get_if<std::vector<std::complex<float>>>(&channel.data); points != nullptr) {
      accumulate(spec, state.count, state.held_complex, state.held_counts, *points, fresh, std::identity{}, std::identity{},
                 [](auto const &value) { return std::norm(value); });
    } else if(auto *const values = std::get_if<std::vector<float>>(&channel.data); values != nullptr) {
      Scale const scale = scale_of(channel.unit);
      accumulate(
          spec, state.count, state.held, state.held_counts, *values, fresh, [scale](double value) { return to_power(value, scale); },
          [scale](double power) { return from_power(power, scale); }, std::identity{});
    }
    entry.count = state.count;
    entry.sweeps = state.sweeps;
    break;
  }
  case TraceMode::clear_write:
  case TraceMode::blank:
    break;
  }
}

bool Processor::deliver_traces(Result &result, Positions &positions, device::Values const &provenance) {
  std::shared_ptr<device::Frame const> const frame = result.frame;
  Positions const sources = sources_of(current.traces, *frame);
  std::vector<std::size_t> uses(frame->channels.size());
  bool processing = false;
  bool as_it_is = true; // every trace shows its channel unprocessed, in the frame's order
  std::size_t next = 0;
  for(auto const &[spec, state, source] : std::views::zip(current.traces, history.states, sources)) {
    if(!source.has_value()) {
      state = TraceState{};
      continue;
    }
    ++uses[*source];
    processing = processing || spec.mode != TraceMode::clear_write;
    as_it_is = as_it_is && spec.mode == TraceMode::clear_write && *source == next;
    ++next;
  }
  // One channel per trace that delivers, by trace number.
  std::vector<device::Channel> delivered;
  auto assembled = as_it_is ? nullptr : std::make_shared<device::Frame>(*frame);
  std::vector<device::Channel> channels = as_it_is ? std::vector<device::Channel>{} : std::move(assembled->channels);
  for(auto [index, source] : enumerate(sources)) {
    if(!source.has_value()) {
      continue;
    }
    TraceSpec const &spec = current.traces[static_cast<std::size_t>(index)];
    TraceResult entry{.id = static_cast<std::uint32_t>(index + 1),
                      .source = frame->channels[*source].id,
                      .mode = spec.mode,
                      .average_count = spec.count,
                      .count = 1,
                      .sweeps = 1,
                      .math_reason = {}};
    if(!as_it_is) {
      bool const last_use = --uses[*source] == 0;
      device::Channel channel = last_use ? std::move(channels[*source]) : channels[*source];
      run_trace(spec, history.states[static_cast<std::size_t>(index)], *frame, channel, provenance, entry);
      if(spec.mode == TraceMode::view && history.states[static_cast<std::size_t>(index)].shown_x != frame->x) {
        // A frozen result belongs to its own axis; it comes back with it.
        continue;
      }
      delivered.push_back(std::move(channel));
    }
    positions[static_cast<std::size_t>(index)] = result.traces.size();
    result.traces.push_back(std::move(entry));
  }
  if(!delivered.empty()) {
    RFBENCH_ASSERT(delivered.size() == result.traces.size());
    append_unsourced(delivered, sources, std::move(channels));
    assembled->channels = std::move(delivered);
    result.frame = std::move(assembled);
  }
  for(auto const &[state, position] : std::views::zip(history.states, positions)) {
    if(position.has_value()) {
      state.last_delivered = {result.frame, &result.frame->channels[*position]};
      state.shown_x = result.frame->x;
    }
  }
  return processing;
}

void Processor::measure_frame(Result &result, device::Frame const &corrected, device::Schema const &schema) {
  // The measurement reads the channels before the trace math.
  if(!current.measurement.has_value()) {
    return;
  }
  TraceMode mode = result.traces.empty() ? TraceMode::clear_write : result.traces.front().mode;
  std::shared_ptr<device::Frame const> frame = result.frame;
  Method const *method = method_of(current.measurement->id);
  bool const envelope = method != nullptr && method->data == "zero_span";
  if(envelope && (mode == TraceMode::average || mode == TraceMode::max_hold || mode == TraceMode::min_hold)) {
    // The sweeps start anywhere in the envelope: only one of them shows it.
    auto const source = std::ranges::find(corrected.channels, result.traces.front().source, &device::Channel::id);
    RFBENCH_ASSERT(source != corrected.channels.end());
    auto single = std::make_shared<device::Frame>(corrected);
    single->channels = {*source};
    frame = std::move(single);
    mode = TraceMode::clear_write;
  }
  result.measurement =
      evaluate_measurement(*frame, schema, *current.measurement, mode, current.excursion, history.measured ? &*history.measured : nullptr);
  std::string const device_mode = envelope ? tag_value_of(corrected, schema, "spectrum.trace_mode") : std::string{};
  if(!device_mode.empty() && device_mode != "clear_write") {
    result.measurement->warnings.emplace_back("the device averages or holds its sweeps: not the envelope of one");
  }
  history.measured = result.measurement;
}

void Processor::place_markers(Result &result, Positions const &positions, device::Schema const &schema, Memory const *memory) {
  // A marker that does not track is an x marker at its pin once its search found it.
  std::vector<MarkerSpec> rules = current.markers;
  RFBENCH_ASSERT(history.pinned.size() == rules.size());
  for(auto [index, rule] : enumerate(rules)) {
    if(auto const &pin = history.pinned[static_cast<std::size_t>(index)]; pin.has_value()) {
      rule.kind = MarkerKind::x;
      rule.x = pin.value();
    }
  }
  // Else the first delivered channel with the trace's source id.
  std::vector<MarkerPlace> places(rules.size());
  for(auto [index, rule] : enumerate(rules)) {
    places[static_cast<std::size_t>(index)] = {.channel = place_of(*result.frame, rule.channel, rule.trace_no, current, positions),
                                               .mode = current.traces[rule.trace_no - 1U].mode};
  }
  result.markers = evaluate_on_traces(result, rules, schema, memory, current.excursion, places, current.delay_aperture);
  for(auto [index, rule] : enumerate(rules)) {
    bool const searched = rule.kind == MarkerKind::peak || rule.kind == MarkerKind::min || rule.kind == MarkerKind::next_peak ||
                          rule.kind == MarkerKind::peak_left || rule.kind == MarkerKind::peak_right;
    if(rule.enabled && !rule.track && searched) {
      auto const found = std::ranges::find_if(result.markers, [&rule](Readout const &readout) { return readout.id == rule.id; });
      if(found != result.markers.end() && found->found) {
        history.pinned[static_cast<std::size_t>(index)] = found->x;
      }
    }
  }
}

void Processor::check_limit_lines(Result &result, Positions const &positions, device::Schema const &schema) {
  if(current.limits.empty()) {
    return;
  }
  std::vector<std::optional<std::size_t>> places;
  places.reserve(current.limits.size());
  for(auto const &line : current.limits) {
    places.push_back(place_of(*result.frame, line.channel, line.trace_no, current, positions));
  }
  result.limits = evaluate_limits(*result.frame, schema, current.limits, places, result.markers, current.delay_aperture,
                                  history.limits_before ? &*history.limits_before : nullptr);
  history.limits_before = result.limits;
}

} // namespace rfbench::measure
