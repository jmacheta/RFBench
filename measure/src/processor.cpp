// Trace processing: the settings check, the per-trace restart rules, the sweep counter, the power average, the max/min
// hold, the view freeze, the places of markers that do not track, the memory slots and the trace math.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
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
constexpr std::size_t trace_count = 6;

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
 * The channel set as one text: id, unit and complex or not of each channel.
 *
 * @param channels the channels
 *
 * @return the text
 */
std::string channels_signature(std::vector<device::Channel> const &channels) {
  std::string text;
  for (auto const &channel : channels) {
    bool const complex = std::holds_alternative<std::vector<std::complex<float>>>(channel.data);
    text += channel.id + '\x1f' + channel.unit + (complex ? "\x1f" "c\x1e" : "\x1f" "r\x1e");
  }
  return text;
}

/**
 * One channel as one text: id, unit and complex or not; what a processing trace's result depends on of its source.
 *
 * @param channel the channel
 *
 * @return the text
 */
std::string source_signature(device::Channel const &channel) {
  bool const complex = std::holds_alternative<std::vector<std::complex<float>>>(channel.data);
  return channel.id + '\x1f' + channel.unit + (complex ? "\x1f" "c\x1e" : "\x1f" "r\x1e");
}

/**
 * The index of the first channel of a frame with an id, or nullopt when it carries none.
 *
 * @param frame the frame
 * @param id the channel id
 *
 * @return the index, or nullopt
 */
std::optional<std::size_t> first_channel(device::Frame const &frame, device::Id const &id) {
  auto const found = std::ranges::find(frame.channels, id, &device::Channel::id);
  if (found == frame.channels.end()) {
    return std::nullopt;
  }
  return static_cast<std::size_t>(found - frame.channels.begin());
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
std::optional<std::size_t> read_channel(device::Frame const &frame, device::Id const &channel,
                                        std::optional<std::size_t> delivered, device::Id const &source) {
  if (!channel.empty()) {
    return first_channel(frame, channel);
  }
  if (delivered.has_value()) {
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
 * Checks one marker against the layer-2 rules.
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
 * Checks one trace's math against the layer-2 rules.
 *
 * @param math the trace's math field
 * @param number the trace's number, 1–6, for the refusals
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_math(std::string const &math, std::size_t number) {
  if (math.empty()) {
    return std::nullopt;
  }
  std::string const prefix = "trace " + std::to_string(number) + ": ";
  if (math.starts_with("MEM")) {
    return Memory::slot_of(math).has_value()
             ? std::nullopt
             : std::optional<std::string>{prefix + "math is not none, T1–T6, +T1–+T6 or MEM1–MEM4"};
  }
  bool const sum = math.starts_with("+");
  std::string_view const body = sum ? std::string_view{math}.substr(1) : std::string_view{math};
  if (body.size() != 2 || body[0] != 'T' || body[1] < '1' || body[1] > '6') {
    return prefix + "math is not none, T1–T6, +T1–+T6 or MEM1–MEM4";
  }
  if (static_cast<std::size_t>(body[1] - '1') == number - 1) {
    return prefix + "the math names its own trace";
  }
  return std::nullopt;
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
  if (values == nullptr) {
    return;
  }
  Scale const scale = scale_of(channel.unit);
  if (count == 1 || state.size() != values->size()) {
    state.assign(values->size(), 0.0);
  }
  double const weight = 1.0 / static_cast<double>(std::min<std::uint64_t>(count, spec.count));
  for (auto [point, value] : enumerate(*values)) {
    double &acc = state[static_cast<std::size_t>(point)];
    switch (spec.mode) {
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
 * Applies the trace math to one channel: data − memory in dB on a real channel, data / memory on a complex one.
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
 * Applies a trace's math to one real channel: the difference or the power sum against its target.
 *
 * @param channel the channel of the processed frame, replaced by the result
 * @param target the target channel, with the same point count
 * @param sum true for the power sum (`+T<n>`), false for the difference (`T<n>`, `MEM<n>`)
 */
void math_channel(device::Channel &channel, device::Channel const &target, bool sum) {
  auto *const values = std::get_if<std::vector<float>>(&channel.data);
  auto const *const target_values = std::get_if<std::vector<float>>(&target.data);
  if (values == nullptr || target_values == nullptr || values->size() != target_values->size()) {
    return;
  }
  Scale const scale = scale_of(channel.unit);
  std::vector<float> result(values->size());
  for (auto [point, value] : enumerate(*values)) {
    auto const index = static_cast<std::size_t>(point);
    double const target_level = to_db((*target_values)[index], scale);
    result[index] = static_cast<float>(sum ? from_power(to_power(value, scale) + to_power((*target_values)[index], scale), scale)
                                            : to_db(value, scale) - target_level);
  }
  channel.data = std::move(result);
  if (!sum && scale != Scale::plain) { // a sum of two levels is a level in the same unit
    channel.unit = "dB";
  }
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
  if (values == nullptr || percent <= 0 || values->size() < 2) {
    return;
  }
  auto const half = static_cast<std::size_t>(
      std::lround(percent / 100.0 * static_cast<double>(values->size() - 1) / 2.0));
  if (half == 0) {
    return;
  }
  std::vector<std::complex<float>> out(values->size());
  std::complex<double> sum{0, 0};
  std::size_t low = 0;
  std::size_t high = std::min(values->size() - 1, half);
  for (auto point : iota(low, high + 1)) {
    sum += static_cast<std::complex<double>>((*values)[point]);
  }
  for (auto index : iota(std::size_t{0}, values->size())) {
    auto const width = static_cast<double>(high - low + 1);
    out[index] = std::complex<float>{static_cast<float>(sum.real() / width), static_cast<float>(sum.imag() / width)};
    if (index + 1 < values->size()) {
      // The window slides one point: it drops the point that left it and takes the one that entered.
      std::size_t const next_low = index + 1 >= half ? index + 1 - half : 0;
      std::size_t const next_high = std::min(values->size() - 1, index + 1 + half);
      while (low < next_low) {
        sum -= static_cast<std::complex<double>>((*values)[low]);
        ++low;
      }
      while (high < next_high) {
        sum += static_cast<std::complex<double>>((*values)[++high]);
      }
    }
  }
  channel.data = std::move(out);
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
std::vector<Readout> evaluate_on_traces(Result const &result, std::vector<MarkerSpec> const &rules,
                                        device::Schema const &schema, Memory const *memory, double excursion,
                                        std::vector<MarkerPlace> const &live_places, DelayAperture const &aperture) {
  // An off marker carries no readout, but one an on marker places relative to still joins its group.
  std::vector<std::size_t> slot_of(rules.size()); // rule position → its readout's slot; read for the enabled ones only
  std::vector<std::size_t> enabled;
  for (auto [index, marker] : enumerate(rules)) {
    if (marker.enabled) {
      slot_of[static_cast<std::size_t>(index)] = enabled.size();
      enabled.push_back(static_cast<std::size_t>(index));
    }
  }
  std::vector<Readout> readouts(enabled.size());
  std::array<std::vector<std::size_t>, Memory::slot_count + 1> groups; // 0: the live trace, 1..4: the slots
  auto const group_of = [&rules](std::size_t position) {
    auto const slot = Memory::slot_of(rules[position].trace); // check() refuses a name that is not a slot
    return slot.has_value() ? slot.value() + 1 : std::size_t{0}; // 0: the live trace, 1..4: the slots
  };
  for (auto position : enabled) {
    // An off marker an enabled one places relative to evaluates beside it, before it, on the same frame, without a
    // readout; a marker it references twice joins the group once.
    for (auto [index, marker] : enumerate(rules)) {
      auto &group = groups[group_of(position)];
      if (!marker.enabled && (marker.id == rules[position].of || marker.id == rules[position].reference) &&
          std::ranges::find(group, static_cast<std::size_t>(index)) == group.end()) {
        group.push_back(static_cast<std::size_t>(index));
      }
    }
    groups[group_of(position)].push_back(position);
  }
  for (auto [group, indices] : enumerate(groups)) {
    if (indices.empty()) {
      continue;
    }
    std::vector<MarkerSpec> subset;
    std::vector<MarkerPlace> places;
    subset.reserve(indices.size());
    places.reserve(indices.size());
    device::Frame const *target = result.frame.get();
    if (group > 0) {
      Memory::Slot const &stored =
          memory != nullptr ? memory->slots[static_cast<std::size_t>(group - 1)] : Memory::Slot{};
      if (stored.frame == nullptr) {
        for (auto index : indices) {
          if (!rules[index].enabled) { // an off marker only joins the group to be placed relative to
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
      // A marker on a memory reads its `channel` on the memory's frame, the memory's first channel when none is given,
      // under the mode the memory was stored under.
      for (auto index : indices) {
        std::optional<std::size_t> channel;
        if (!rules[index].channel.empty()) {
          channel = first_channel(*target, rules[index].channel);
        } else if (!target->channels.empty()) {
          channel = 0;
        }
        places.push_back(MarkerPlace{.channel = channel, .mode = stored.mode});
        subset.push_back(rules[index]);
      }
    } else {
      for (auto index : indices) {
        places.push_back(live_places[static_cast<std::size_t>(index)]);
        subset.push_back(rules[index]);
      }
    }
    auto const evaluated = evaluate_markers(*target, schema, subset, places, excursion, aperture);
    for (auto [position, index] : enumerate(indices)) {
      if (rules[index].enabled) {
        readouts[slot_of[static_cast<std::size_t>(index)]] = evaluated[static_cast<std::size_t>(position)];
      }
    }
  }
  return readouts;
}

/**
 * The checks of the time domain settings: the mode, the window, the time grid's point count, the velocity factor and
 * the gate's shape and type. The harmonic grid and the alias-free range depend on the frame and the transform refuses
 * them per frame, not here.
 *
 * @param spec the time domain settings
 *
 * @return the first refusal, or nullopt
 */
std::optional<std::string> check_time_domain(TimeDomainSpec const &spec) {
  constexpr std::array modes{"off", "lowpass_impulse", "lowpass_step", "bandpass"};
  constexpr std::array windows{"rect", "hamming", "hann", "kaiser"};
  constexpr std::array shapes{"rect", "normal", "wide"};
  constexpr std::array types{"bandpass", "notch"};
  if (std::ranges::find(modes, std::string_view{spec.mode}) == modes.end()) {
    return "time_domain mode is not off, lowpass_impulse, lowpass_step or bandpass";
  }
  if (std::ranges::find(windows, std::string_view{spec.window}) == windows.end()) {
    return "time_domain window is not rect, hamming, hann or kaiser";
  }
  if (!std::isfinite(spec.kaiser_beta) || spec.kaiser_beta < 0) {
    return "time_domain kaiser_beta is not a number of at least 0";
  }
  if ((spec.start.has_value() && !std::isfinite(spec.start.value())) ||
      (spec.stop.has_value() && !std::isfinite(spec.stop.value()))) {
    return "time_domain start or stop is not a number";
  }
  if (spec.points < 2 || spec.points > max_time_domain_points) {
    return "time_domain points is not within 2-10001";
  }
  if (!std::isfinite(spec.velocity_factor) || spec.velocity_factor <= 0 || spec.velocity_factor > 1) {
    return "time_domain velocity_factor is not above 0 and at most 1";
  }
  if (!std::isfinite(spec.dtf_threshold)) {
    return "time_domain dtf_threshold is not a number";
  }
  if (spec.gate.has_value()) {
    TimeGateSpec const &gate = spec.gate.value();
    if (std::ranges::find(shapes, std::string_view{gate.shape}) == shapes.end()) {
      return "time_domain gate shape is not rect, normal or wide";
    }
    if (std::ranges::find(types, std::string_view{gate.type}) == types.end()) {
      return "time_domain gate type is not bandpass or notch";
    }
    if (!std::isfinite(gate.start) || !std::isfinite(gate.stop)) {
      return "time_domain gate start or stop is not a number";
    }
  }
  return std::nullopt;
}

/**
 * The checks of the VNA settings: the smoothing share, the delay aperture with its span rule, the transducer chain, the
 * ripple tables and the time domain.
 *
 * @param settings the settings to check
 * @param window the device's last frame window, nullopt when none is known
 *
 * @return the first refusal, or nullopt
 */
std::optional<std::string> check_vna(Settings const &settings, std::optional<std::pair<double, double>> const &window) {
  if (!std::isfinite(settings.smoothing) || settings.smoothing < 0 || settings.smoothing > 100) {
    return "smoothing is not within 0-100";
  }
  if (!std::isfinite(settings.delay_aperture.value) || settings.delay_aperture.value <= 0) {
    return "delay_aperture is not above 0";
  }
  if (!settings.delay_aperture.hz &&
      settings.delay_aperture.value != std::round(settings.delay_aperture.value)) {
    return "delay_aperture is not an integer of at least 1";
  }
  if (settings.delay_aperture.hz && window.has_value() &&
      settings.delay_aperture.value > (window->second - window->first)) {
    return "delay aperture is wider than the span";
  }
  if (settings.time_domain.has_value()) {
    if (auto const why = check_time_domain(settings.time_domain.value()); why.has_value()) {
      return why;
    }
  }
  if (auto why = check_transducers(settings.transducers); why.has_value()) {
    return why;
  }
  if (auto why = check_deembed(settings.extension, settings.fixtures); why.has_value()) {
    return why;
  }
  return check_ripple(settings.ripple, window);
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
    for (auto const &factor : chain) {
      if (factor.enabled) {
        out.emplace_back(factor.kind, factor.points);
      }
    }
    return out;
  };
  auto const fixtures = [](std::vector<FixtureSpec> const &list) {
    std::vector<FixtureSpec> out;
    for (auto const &fixture : list) {
      if (fixture.enabled) {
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

std::optional<std::string> check(Settings const &settings, std::vector<device::Id> const &channels,
                                 std::optional<std::pair<double, double>> const &window) {
  for (auto [index, spec] : enumerate(settings.traces)) {
    std::string const number = std::to_string(index + 1);
    bool const known = spec.source.empty()
                           ? !channels.empty()
                           : std::ranges::find(channels, spec.source) != channels.end();
    if (!known) {
      return "trace " + number + ": source is not a channel of the stream";
    }
    if (spec.count < min_average_count || spec.count > max_average_count) {
      return "trace " + number + ": count is not within 2-10000";
    }
    if (auto why = check_math(spec.math, static_cast<std::size_t>(index) + 1); why.has_value()) {
      return why;
    }
  }
  if (!std::isfinite(settings.excursion) || settings.excursion < 0) {
    return "excursion is not a number of at least 0";
  }
  if (!settings.memory_math.empty() && !Memory::slot_of(settings.memory_math).has_value()) {
    return "memory_math is not MEM1, MEM2, MEM3, MEM4 or none";
  }
  if (settings.measurement.has_value()) {
    if (auto why = check_measurement(*settings.measurement); why.has_value()) {
      return why;
    }
  }
  std::set<std::string> ids;
  for (auto const index : iota(std::size_t{0}, settings.markers.size())) {
    MarkerSpec const &marker = settings.markers[index];
    if (marker.id.empty() || !ids.insert(marker.id).second) {
      return "a marker id is empty or used twice";
    }
    if (marker.trace_no < 1 || marker.trace_no > trace_count) {
      return "marker " + marker.id + ": trace_no is not within 1-6";
    }
    if (!marker.trace.empty() && !Memory::slot_of(marker.trace).has_value()) {
      return "marker " + marker.id + ": trace is not a memory slot";
    }
    if (auto why = check_marker(settings.markers, index, channels); why.has_value()) {
      return why;
    }
  }
  if (auto why = check_limits(settings.limits, settings.markers, channels); why.has_value()) {
    return why;
  }
  return check_vna(settings, window);
}

void chain_markers(Settings &settings) {
  // The chain groups: the on markers that track and are of the peak family, per place (trace number or slot).
  std::map<std::string, std::vector<std::size_t>> groups;
  for (auto [index, marker] : enumerate(settings.markers)) {
    if (!marker.enabled || !marker.track || (marker.kind != MarkerKind::peak && marker.kind != MarkerKind::next_peak)) {
      continue;
    }
    groups[marker.trace.empty() ? "T" + std::to_string(marker.trace_no) : marker.trace].push_back(
        static_cast<std::size_t>(index));
  }
  for (auto &[place, indices] : groups) {
    for (std::size_t position = 1; position < indices.size(); ++position) {
      MarkerSpec &marker = settings.markers[indices[position]];
      MarkerSpec const &previous = settings.markers[indices[position - 1]];
      marker.kind = MarkerKind::next_peak;
      marker.of = previous.id;
    }
  }
}

bool active(Settings const &settings) {
  bool const processing = std::ranges::any_of(settings.traces, [](TraceSpec const &spec) {
    return (spec.mode != TraceMode::clear_write && spec.mode != TraceMode::blank) || !spec.math.empty();
  });
  bool const time_domain_on =
      settings.time_domain.has_value() && settings.time_domain->mode != "off";
  return processing || !settings.markers.empty() || !settings.memory_math.empty() || settings.measurement.has_value() ||
         !settings.limits.empty() || settings.smoothing > 0 || !settings.ripple.empty() ||
         settings.delay_aperture != DelayAperture{} || time_domain_on ||
         !settings.transducers.empty() || settings.spectrum.has_value() || settings.extension.on ||
         !settings.fixtures.empty();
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
  for (auto [index, spec] : enumerate(settings.traces)) {
    TraceSpec const &old = current.traces[static_cast<std::size_t>(index)];
    TraceState &state = states[static_cast<std::size_t>(index)];
    if (spec.mode == TraceMode::view && old.mode != TraceMode::view) {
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
    } else if (old.mode != spec.mode || old.source != spec.source || old.count != spec.count) {
      state = TraceState{};
    }
  }
  // A changed correction restarts the averages and holds like a changed device setting; a view stays frozen.
  if (corrects_differently(current, settings)) {
    transducer_sum = {};
    for (auto [index, spec] : enumerate(settings.traces)) {
      if (spec.mode != TraceMode::view) {
        states[static_cast<std::size_t>(index)] = TraceState{};
      }
    }
  }
  std::vector<std::optional<double>> kept(settings.markers.size());
  for (auto [index, marker] : enumerate(settings.markers)) {
    if (auto const old = std::ranges::find(current.markers, marker); old != current.markers.end()) {
      kept[static_cast<std::size_t>(index)] = pinned[static_cast<std::size_t>(old - current.markers.begin())];
    }
  }
  current = std::move(settings);
  pinned = std::move(kept);
}

void Processor::reset() {
  states = {};
}

void Processor::advance(TraceState &state, device::Frame const &frame, device::Channel const &source,
                        std::string const &provenance) {
  std::string signature = source_signature(source);
  if (state.count == 0 || !same_axis(state.held_x, frame.x) || signature != state.held_source ||
      provenance != state.held_provenance) {
    state.count = 0;
    state.sweeps = 0;
    state.held.clear();
    state.held_x = frame.x;
    state.held_source = std::move(signature);
    state.held_provenance = provenance;
  }
  if (state.count == 0) {
    state.count = 1;
    state.sweeps = 1;
  } else {
    state.count += 1;
    state.sweeps += sweeps_between(frame, state.last_sequence, state.last_sweep_count);
  }
  state.last_sequence = frame.sequence;
  state.last_sweep_count = frame.device_sweep_count;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): one pass delivers the traces, assembles the frame, applies the math and places the markers; the steps keep their order
std::optional<Result> Processor::process(std::shared_ptr<device::Frame const> const &raw,
                                         device::Schema const &schema, std::uint64_t settings_sequence,
                                         Memory const *memory) {
  if (raw == nullptr || !raw->complete || raw->y.has_value() || raw->settings_sequence < settings_sequence) {
    return std::nullopt;
  }
  // The transducer chain, or the port extension and the fixtures, correct the device's trace before anything else reads it.
  CorrectedFrame const corrected = correct(raw, schema);
  std::shared_ptr<device::Frame const> const &frame = corrected.frame;
  Result result;
  result.corrected = corrected.applied;
  result.correction_warnings = corrected.warnings;
  result.frame = frame;
  // The device's own provenance restarts holds: the chain's entry carries factor names, and a rename changes no value.
  std::string const provenance = device::to_json(raw->provenance).dump();
  // One channel per non-blank trace whose source the frame carries, in trace-number order, then the raw channels no
  // non-blank trace sources.
  std::vector<device::Channel> delivered;
  std::array<std::optional<std::size_t>, trace_count> positions;
  positions.fill(std::nullopt);
  std::vector<bool> sourced(frame->channels.size(), false);
  bool processing = false;
  for (auto [index, spec] : enumerate(current.traces)) {
    TraceState &state = states[static_cast<std::size_t>(index)];
    if (spec.mode == TraceMode::blank) {
      state = TraceState{};
      continue;
    }
    device::Channel const *source = nullptr;
    if (spec.source.empty()) {
      source = frame->channels.empty() ? nullptr : &frame->channels.front();
    } else {
      auto const found = std::ranges::find(frame->channels, spec.source, &device::Channel::id);
      source = found == frame->channels.end() ? nullptr : &*found;
    }
    if (source == nullptr) {
      state = TraceState{}; // the source left the stream: no delivery, no entry, the state cleared
      continue;
    }
    sourced[static_cast<std::size_t>(source - frame->channels.data())] = true;
    device::Channel channel = *source;
    std::uint64_t count = 1;
    std::uint64_t sweeps = 1;
    switch (spec.mode) {
    case TraceMode::clear_write:
      break;
    case TraceMode::view:
      processing = true;
      if (!state.frozen.has_value()) {
        state.frozen = channel;
        state.frozen_count = 1;
        state.frozen_sweeps = 1;
      }
      channel = *state.frozen;
      count = state.frozen_count;
      sweeps = state.frozen_sweeps;
      break;
    case TraceMode::average:
    case TraceMode::max_hold:
    case TraceMode::min_hold:
      processing = true;
      advance(state, *frame, *source, provenance);
      apply(spec, state.count, state.held, channel);
      count = state.count;
      sweeps = state.sweeps;
      break;
    case TraceMode::blank:
      break; // handled above
    }
    if (spec.mode == TraceMode::view && data_points(channel) != axis_points(frame->x)) {
      // A frozen result of another point count cannot ride this frame, whose channels each hold x.count values; the
      // freeze keeps, and this frame delivers no channel and no entry.
      continue;
    }
    state.last_delivered = channel;
    positions[static_cast<std::size_t>(index)] = delivered.size();
    delivered.push_back(std::move(channel));
    result.traces.push_back(TraceResult{.id = static_cast<std::uint32_t>(index + 1), .source = source->id,
                                        .mode = spec.mode, .average_count = spec.count, .count = count,
                                        .sweeps = sweeps, .math_reason = {}});
  }
  if (!delivered.empty()) {
    auto processed = std::make_shared<device::Frame>(*frame);
    processed->channels.clear();
    for (device::Channel &channel : delivered) {
      processed->channels.push_back(std::move(channel));
    }
    for (auto [index, channel] : enumerate(frame->channels)) {
      if (!sourced[static_cast<std::size_t>(index)]) {
        processed->channels.push_back(channel);
      }
    }
    result.frame = std::move(processed);
  }
  // The time domain transform and gate: the transform's result for the header's `time_domain`, and — with the gate on —
  // the gated response back in frequency, replacing each complex channel's S before the smoothing, the measurement, the
  // math, the markers, the limit lines, the ripple tables and the memory read them, as the ZNB's gate does.
  if (current.time_domain.has_value() && current.time_domain->mode != "off") {
    std::vector<std::optional<std::vector<std::complex<float>>>> gated;
    TimeDomainResult const time_domain_result = time_domain_of(*result.frame, *current.time_domain, gated);
    if (time_domain_result.gate.has_value()) {
      auto gated_frame = std::make_shared<device::Frame>(*result.frame);
      std::size_t complex_index = 0;
      for (auto &channel : gated_frame->channels) {
        if (!std::holds_alternative<std::vector<std::complex<float>>>(channel.data)) {
          continue;
        }
        if (complex_index < gated.size() && gated[complex_index].has_value()) {
          channel.data = gated[complex_index].value();
        }
        ++complex_index;
      }
      // The frame's provenance says the gate is on: a `time_gate` entry carrying the gate's two edges in seconds.
      TimeGateSpec const &gate = time_domain_result.gate.value();
      gated_frame->provenance.emplace_back("time_gate",
                                           device::Table{.columns = {"start", "stop"}, .rows = {{gate.start, gate.stop}}});
      result.frame = std::move(gated_frame);
    }
    result.time_domain = time_domain_result;
  }
  // The smoothing rewrites every complex channel before the measurement, the math, the markers, the limit lines, the
  // ripple tables and the delay arrays read them.
  if (current.smoothing > 0 &&
      std::ranges::any_of(result.frame->channels, [](device::Channel const &channel) {
        return std::holds_alternative<std::vector<std::complex<float>>>(channel.data);
      })) {
    auto smoothed = std::make_shared<device::Frame>(*result.frame);
    for (auto &channel : smoothed->channels) {
      smooth_channel(channel, current.smoothing);
    }
    result.frame = std::move(smoothed);
  }
  if (processing) {
    std::string const device_mode = tag_value_of(*frame, schema, "spectrum.trace_mode");
    if (!device_mode.empty() && device_mode != "clear_write") {
      result.device_trace_mode = device_mode;
    }
  }
  // The last frame layer 2 delivered for the client, before the trace math.
  processed = result.frame;
  // The measurement reads the processed frame's first channel, before the trace math.
  if (current.measurement.has_value()) {
    TraceMode const mode = result.traces.empty() ? TraceMode::clear_write : result.traces.front().mode;
    result.measurement = evaluate_measurement(*result.frame, schema, *current.measurement, mode, current.excursion);
  }
  // A trace's math replaces its channel with the difference, the power sum or the ratio to another trace's delivered
  // channel or to a memory slot.
  if (std::ranges::any_of(current.traces, [](TraceSpec const &spec) { return !spec.math.empty(); })) {
    std::vector<device::Channel> const premath = result.frame->channels;
    auto mathed = std::make_shared<device::Frame>(*result.frame);
    for (auto [index, spec] : enumerate(current.traces)) {
      if (spec.math.empty() || !positions[static_cast<std::size_t>(index)].has_value()) {
        continue;
      }
      auto const position = positions[static_cast<std::size_t>(index)].value();
      TraceResult &entry = result.traces[static_cast<std::size_t>(position)];
      device::Channel &channel = mathed->channels[static_cast<std::size_t>(position)];
      bool const sum = spec.math.starts_with("+");
      device::Channel const *target = nullptr;
      std::string reason;
      if (spec.math.starts_with("MEM")) {
        auto const slot = Memory::slot_of(spec.math).value_or(0); // check() refuses a name that is not a slot
        Memory::Slot const &stored = memory != nullptr ? memory->slots[slot] : Memory::Slot{};
        if (stored.frame == nullptr) {
          reason = "memory " + spec.math + " holds no trace";
        } else if (!same_axis(stored.frame->x, result.frame->x)) {
          reason = "the memory's x axis does not match the frame's";
        } else if (channels_signature(stored.frame->channels) != channels_signature(premath)) {
          reason = "the memory's channels do not match the frame's";
        } else if (position >= stored.frame->channels.size()) {
          reason = "the memory holds no channel of this trace";
        } else {
          target = &stored.frame->channels[static_cast<std::size_t>(position)];
        }
      } else {
        auto const target_trace = static_cast<std::size_t>(spec.math[sum ? 2 : 1] - '1');
        if (!positions[target_trace].has_value()) {
          reason = "trace " + std::to_string(target_trace + 1) + " delivers no channel";
        } else {
          target = &premath[static_cast<std::size_t>(positions[target_trace].value())];
        }
      }
      if (target == nullptr) {
        entry.math_reason = std::move(reason);
      } else if (std::holds_alternative<std::vector<std::complex<float>>>(channel.data)) {
        entry.math_reason = "the trace math does not apply to a complex channel";
      } else if (target->unit != channel.unit) {
        entry.math_reason = "the units of the two traces differ";
      } else {
        math_channel(channel, *target, sum);
      }
    }
    result.frame = std::move(mathed);
  }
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
  // A live marker sits on its trace's delivered channel; one whose trace is blank or whose source left reads the first
  // delivered channel with its source id.
  std::vector<MarkerPlace> places(rules.size());
  for (auto [index, rule] : enumerate(rules)) {
    std::size_t const trace = rule.trace_no - 1; // check() refuses a trace_no outside 1-6
    MarkerPlace place;
    place.mode = current.traces[trace].mode;
    place.channel = read_channel(*result.frame, rule.channel, positions[trace], current.traces[trace].source);
    places[static_cast<std::size_t>(index)] = place;
  }
  result.markers = evaluate_on_traces(result, rules, schema, memory, current.excursion, places, current.delay_aperture);
  // The limit lines evaluate after the markers: a relative line may reference a marker's readout of this frame.
  if (!current.limits.empty()) {
    std::vector<std::optional<std::size_t>> limit_places(current.limits.size());
    for (auto [index, line] : enumerate(current.limits)) {
      std::size_t const trace = line.trace_no - 1; // check() refuses a trace_no outside 1-6
      limit_places[static_cast<std::size_t>(index)] =
          read_channel(*result.frame, line.channel, positions[trace], current.traces[trace].source);
    }
    result.limits = evaluate_limits(*result.frame, schema, current.limits, limit_places, result.markers,
                                    current.delay_aperture);
  }
  // The ripple tables evaluate beside the limit lines, on the same delivered channels.
  if (!current.ripple.empty()) {
    std::vector<std::optional<std::size_t>> ripple_places(current.ripple.size());
    for (auto [index, table] : enumerate(current.ripple)) {
      std::size_t const trace = table.trace_no - 1; // check() refuses a trace_no outside 1-6
      ripple_places[static_cast<std::size_t>(index)] =
          read_channel(*result.frame, "", positions[trace], current.traces[trace].source);
    }
    result.ripple = evaluate_ripple(*result.frame, current.ripple, ripple_places, current.delay_aperture);
  }
  // The group delay and the unwrapped phase of every complex channel id of the result, for the header's `delay` and
  // `unwrap` and the Group delay and Phase views. The frequency axis gives the coords; a channel whose size differs
  // from it gets no delay (group_delay refuses it).
  if (std::ranges::any_of(result.frame->channels, [](device::Channel const &channel) {
        return std::holds_alternative<std::vector<std::complex<float>>>(channel.data);
      })) {
    auto const coords = x_values(result.frame->x, axis_points(result.frame->x));
    for (auto const &channel : result.frame->channels) {
      if (!std::holds_alternative<std::vector<std::complex<float>>>(channel.data) || result.delay.contains(channel.id)) {
        continue;
      }
      result.delay.emplace(channel.id, group_delay(channel, coords, current.delay_aperture));
      result.unwrap.emplace(channel.id, unwrapped_phase(channel));
    }
  }
  for (auto [index, rule] : enumerate(rules)) {
    auto const position = static_cast<std::size_t>(index);
    bool const searched = rule.kind == MarkerKind::peak || rule.kind == MarkerKind::min || rule.kind == MarkerKind::next_peak ||
                          rule.kind == MarkerKind::peak_left || rule.kind == MarkerKind::peak_right;
    if (rule.enabled && !rule.track && searched) {
      auto const found = std::ranges::find_if(result.markers, [&rule](Readout const &readout) { return readout.id == rule.id; });
      if (found != result.markers.end() && found->found) {
        pinned[position] = found->x;
      }
    }
  }
  return result;
}

} // namespace rfbench::measure
