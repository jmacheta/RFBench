#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/measure/measure.hpp"

#include "measure_internal.hpp"

namespace rfbench::measure {
namespace {

constexpr std::uint32_t min_average_count = 2;
constexpr std::uint32_t max_average_count = 10000;

constexpr double max_offset = 200; // dB

bool earlier(std::vector<MarkerSpec> const &markers, std::size_t index, std::string const &id) {
  return std::ranges::any_of(markers | std::views::take(index), [&id](MarkerSpec const &marker) { return marker.id == id; });
}

std::optional<std::string> check_marker(std::vector<MarkerSpec> const &markers, std::size_t index, std::vector<device::Id> const &channels) {
  MarkerSpec const &marker = markers[index];
  if(!marker.channel.empty() && std::ranges::find(channels, marker.channel) == channels.end()) {
    return "marker " + marker.id + ": the stream has no channel " + marker.channel;
  }
  if((marker.kind == MarkerKind::x || marker.kind == MarkerKind::noise) && !std::isfinite(marker.x)) {
    return "marker " + marker.id + ": x is not a finite number";
  }
  if(is_relative(marker.kind) && !earlier(markers, index, marker.of)) {
    return "marker " + marker.id + ": of names no earlier marker";
  }
  if(marker.kind == MarkerKind::ndb && (!std::isfinite(marker.db) || marker.db <= 0)) {
    return "marker " + marker.id + ": db is not a number above 0";
  }
  if(!marker.reference.empty() && !earlier(markers, index, marker.reference)) {
    return "marker " + marker.id + ": reference names no earlier marker";
  }
  return std::nullopt;
}

std::optional<std::string> check_math(std::string const &math, std::size_t number) {
  if(math.empty()) {
    return std::nullopt;
  }
  std::string const prefix = "trace " + std::to_string(number) + ": ";
  auto const parsed = parse_math(math);
  if(!parsed.has_value()) {
    return prefix + "math is not none or an operation -, +, * or / with T<n> or T<n>M<k>";
  }
  if(parsed->memory == 0 && parsed->trace == number - 1) {
    return prefix + "the math names its own trace";
  }
  return std::nullopt;
}

/** The harmonic grid and the alias-free range depend on the frame, so the transform refuses them. */
std::optional<std::string> check_time_domain(TimeDomainSpec const &spec) {
  constexpr std::array modes{"off", "lowpass_impulse", "lowpass_step", "bandpass"};
  constexpr std::array windows{"rect", "hamming", "hann", "kaiser"};
  constexpr std::array shapes{"rect", "normal", "wide"};
  constexpr std::array types{"bandpass", "notch"};
  if(std::ranges::find(modes, std::string_view{spec.mode}) == modes.end()) {
    return "time_domain mode is not off, lowpass_impulse, lowpass_step or bandpass";
  }
  if(std::ranges::find(windows, std::string_view{spec.window}) == windows.end()) {
    return "time_domain window is not rect, hamming, hann or kaiser";
  }
  if(!std::isfinite(spec.kaiser_beta) || spec.kaiser_beta < 0) {
    return "time_domain kaiser_beta is not a number of at least 0";
  }
  if((spec.start.has_value() && !std::isfinite(spec.start.value())) || (spec.stop.has_value() && !std::isfinite(spec.stop.value()))) {
    return "time_domain start or stop is not a number";
  }
  if(spec.points < 2 || spec.points > max_time_domain_points) {
    return "time_domain points is not within 2-10001";
  }
  if(!std::isfinite(spec.velocity_factor) || spec.velocity_factor <= 0 || spec.velocity_factor > 1) {
    return "time_domain velocity_factor is not above 0 and at most 1";
  }
  if(!std::isfinite(spec.dtf_threshold)) {
    return "time_domain dtf_threshold is not a number";
  }
  if(spec.gate.has_value()) {
    TimeGateSpec const &gate = spec.gate.value();
    if(std::ranges::find(shapes, std::string_view{gate.shape}) == shapes.end()) {
      return "time_domain gate shape is not rect, normal or wide";
    }
    if(std::ranges::find(types, std::string_view{gate.type}) == types.end()) {
      return "time_domain gate type is not bandpass or notch";
    }
    if(!std::isfinite(gate.start) || !std::isfinite(gate.stop)) {
      return "time_domain gate start or stop is not a number";
    }
  }
  return std::nullopt;
}

/** The settings of the streams computed from IQ. */
std::optional<std::string> check_computed(Settings const &settings) {
  if(settings.spectrum.has_value() && !(settings.spectrum->rbw >= 0)) {
    return "spectrum.rbw is not a number of at least 0";
  }
  if(!settings.iq_view.has_value()) {
    return std::nullopt;
  }
  IqViewSpec const &view = *settings.iq_view;
  for(auto const &[name, value] : {std::pair{"span", view.span}, std::pair{"bandwidth", view.bandwidth}, std::pair{"low_pass", view.low_pass},
                                   std::pair{"high_pass", view.high_pass}}) {
    if(!(value >= 0)) {
      return std::string{"iq_view."} + name + " is not a number of at least 0";
    }
  }
  if(!std::isfinite(view.offset)) {
    return "iq_view.offset is not a number";
  }
  constexpr std::array<double, 3> time_constants = {0, 50e-6, 75e-6};
  if(!std::ranges::contains(time_constants, view.deemphasis)) {
    return "iq_view.deemphasis is not 0, 50e-6 or 75e-6";
  }
  return std::nullopt;
}

/** `window` is the last frame's x range, nullopt when none is known. */
std::optional<std::string> check_vna(Settings const &settings, std::optional<std::pair<double, double>> const &window) {
  if(!std::isfinite(settings.delay_aperture.value) || settings.delay_aperture.value <= 0) {
    return "delay_aperture is not above 0";
  }
  if(!settings.delay_aperture.hz && settings.delay_aperture.value != std::round(settings.delay_aperture.value)) {
    return "delay_aperture is not an integer of at least 1";
  }
  if(settings.delay_aperture.hz && window.has_value() && settings.delay_aperture.value > (window->second - window->first)) {
    return "delay aperture is wider than the span";
  }
  if(settings.time_domain.has_value()) {
    if(auto const why = check_time_domain(settings.time_domain.value()); why.has_value()) {
      return why;
    }
  }
  if(!(std::abs(settings.level_offset) <= max_offset)) {
    return "level_offset is not within -200-200";
  }
  if(auto why = check_transducers(settings.transducers); why.has_value()) {
    return why;
  }
  if(auto why = check_deembed(settings.extension, settings.fixtures); why.has_value()) {
    return why;
  }
  if(!(settings.reference_ohm > 0) || !std::isfinite(settings.reference_ohm)) {
    return "reference_ohm is not above 0";
  }
  return check_ripple(settings.ripple, window);
}

std::optional<std::string> check_trace(TraceSpec const &spec, std::size_t trace_no, std::vector<device::Id> const &channels) {
  std::string const number = std::to_string(trace_no);
  bool const known = spec.source.empty() ? !channels.empty() : std::ranges::find(channels, spec.source) != channels.end();
  if(!known) {
    return "trace " + number + ": source is not a channel of the stream";
  }
  if(spec.count < min_average_count || spec.count > max_average_count) {
    return "trace " + number + ": count is not within 2-10000";
  }
  if(!std::isfinite(spec.smoothing) || spec.smoothing < 0 || spec.smoothing > 100) {
    return "trace " + number + ": smoothing is not within 0-100";
  }
  if(!std::isfinite(spec.offset) || std::abs(spec.offset) > max_offset) {
    return "trace " + number + ": offset is not within -200-200";
  }
  return check_math(spec.math, trace_no);
}

} // namespace

std::optional<std::string> check(Settings const &settings, std::vector<device::Id> const &channels,
                                 std::optional<std::pair<double, double>> const &window) {
  for(auto [index, spec] : enumerate(settings.traces)) {
    if(auto why = check_trace(spec, static_cast<std::size_t>(index) + 1, channels); why.has_value()) {
      return why;
    }
  }
  if(!std::isfinite(settings.excursion) || settings.excursion < 0) {
    return "excursion is not a number of at least 0";
  }
  if(settings.measurement.has_value()) {
    if(auto why = check_measurement(*settings.measurement); why.has_value()) {
      return why;
    }
  }
  std::set<std::string> ids;
  for(auto const index : iota(std::size_t{0}, settings.markers.size())) {
    MarkerSpec const &marker = settings.markers[index];
    if(marker.id.empty() || !ids.insert(marker.id).second) {
      return "a marker id is empty or used twice";
    }
    if(marker.trace_no < 1 || marker.trace_no > trace_limit) {
      return "marker " + marker.id + ": trace_no is not within 1-12";
    }
    if(marker.memory > memory_limit) {
      return "marker " + marker.id + ": memory is not within 0-4";
    }
    if(auto why = check_marker(settings.markers, index, channels); why.has_value()) {
      return why;
    }
  }
  if(auto why = check_limits(settings.limits, settings.markers, channels); why.has_value()) {
    return why;
  }
  if(auto why = check_computed(settings); why.has_value()) {
    return why;
  }
  return check_vna(settings, window);
}

void chain_markers(Settings &settings) {
  std::map<std::tuple<std::uint8_t, std::uint8_t, std::string_view>, std::vector<std::size_t>> groups;
  for(auto [index, marker] : enumerate(settings.markers)) {
    if(!marker.enabled || !marker.track || (marker.kind != MarkerKind::peak && marker.kind != MarkerKind::next_peak)) {
      continue;
    }
    groups[{marker.memory, marker.trace_no, marker.channel}].push_back(static_cast<std::size_t>(index));
  }
  for(auto &[place, indices] : groups) {
    for(std::size_t position = 1; position < indices.size(); ++position) {
      MarkerSpec &marker = settings.markers[indices[position]];
      MarkerSpec const &previous = settings.markers[indices[position - 1]];
      marker.kind = MarkerKind::next_peak;
      marker.of = previous.id;
    }
  }
}

bool active(Settings const &settings) {
  bool const processing = std::ranges::any_of(settings.traces, [](TraceSpec const &spec) {
    return (spec.mode != TraceMode::clear_write && spec.mode != TraceMode::blank) || !spec.math.empty() || spec.offset != 0 || spec.smoothing > 0;
  });
  bool const time_domain_on = settings.time_domain.has_value() && settings.time_domain->mode != "off";
  return processing || !settings.markers.empty() || settings.measurement.has_value() || !settings.limits.empty() || !settings.ripple.empty() ||
         settings.delay_aperture != DelayAperture{} || time_domain_on || !settings.transducers.empty() || settings.level_offset != 0 ||
         settings.spectrum.has_value() || settings.iq_view.has_value() || settings.extension.on || !settings.fixtures.empty() ||
         settings.reference_ohm != device_ohm;
}

} // namespace rfbench::measure
