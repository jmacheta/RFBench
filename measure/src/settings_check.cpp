// The settings check of one client and stream, the peak chain rule and whether settings ask for anything.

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

// The bounds of the settings the protocol carries.
constexpr std::size_t max_adjacent = 4;
constexpr std::uint32_t max_harmonics = 10;
constexpr std::uint32_t min_peaks = 1;
constexpr std::uint32_t max_peaks = 100;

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
std::optional<std::string> check_marker(std::vector<MarkerSpec> const &markers, std::size_t index, std::vector<device::Id> const &channels) {
  MarkerSpec const &marker = markers[index];
  if(!marker.channel.empty() && std::ranges::find(channels, marker.channel) == channels.end()) {
    return "marker " + marker.id + ": the stream has no channel " + marker.channel;
  }
  if((marker.kind == MarkerKind::x || marker.kind == MarkerKind::noise) && !std::isfinite(marker.x)) {
    return "marker " + marker.id + ": x is not a finite number";
  }
  bool const relative = marker.kind == MarkerKind::next_peak || marker.kind == MarkerKind::peak_left || marker.kind == MarkerKind::peak_right ||
                        marker.kind == MarkerKind::ndb;
  if(relative && !earlier(markers, index, marker.of)) {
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

/**
 * Checks one trace's math against the layer-2 rules.
 *
 * @param math the trace's math field
 * @param number the trace's number, 1–6, for the refusals
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_math(std::string const &math, std::size_t number) {
  if(math.empty()) {
    return std::nullopt;
  }
  std::string const prefix = "trace " + std::to_string(number) + ": ";
  if(math.starts_with("MEM")) {
    return Memory::slot_of(math).has_value() ? std::nullopt : std::optional<std::string>{prefix + "math is not none, T1–T6, +T1–+T6 or MEM1–MEM4"};
  }
  bool const sum = math.starts_with("+");
  std::string_view const body = sum ? std::string_view{math}.substr(1) : std::string_view{math};
  if(body.size() != 2 || body[0] != 'T' || body[1] < '1' || body[1] > '6') {
    return prefix + "math is not none, T1–T6, +T1–+T6 or MEM1–MEM4";
  }
  if(static_cast<std::size_t>(body[1] - '1') == number - 1) {
    return prefix + "the math names its own trace";
  }
  return std::nullopt;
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
  if(!std::isfinite(settings.smoothing) || settings.smoothing < 0 || settings.smoothing > 100) {
    return "smoothing is not within 0-100";
  }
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
  if(auto why = check_transducers(settings.transducers); why.has_value()) {
    return why;
  }
  if(auto why = check_deembed(settings.extension, settings.fixtures); why.has_value()) {
    return why;
  }
  return check_ripple(settings.ripple, window);
}

/**
 * The ACLR settings' checks.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_aclr(MeasurementSpec const &spec) {
  if(spec.adjacent.size() > max_adjacent) {
    return "measurement: more than 4 adjacent channels";
  }
  if(spec.adjacent.empty()) {
    return "measurement: aclr needs an adjacent channel";
  }
  for(auto const &band : spec.adjacent) {
    if(!std::isfinite(band.bandwidth) || band.bandwidth <= 0) {
      return "measurement: an adjacent bandwidth is not above 0";
    }
  }
  return std::nullopt;
}

/**
 * The OBW settings' checks.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_obw(MeasurementSpec const &spec) {
  if(spec.mode != "percent" && spec.mode != "db_down") {
    return "measurement: mode is not percent or db_down";
  }
  if(!std::isfinite(spec.percent) || spec.percent < 0 || spec.percent > 100) {
    return "measurement: percent is not within 0-100";
  }
  if(!std::isfinite(spec.db_down) || spec.db_down <= 0) {
    return "measurement: db_down is not above 0";
  }
  return std::nullopt;
}

/**
 * The CNR settings' checks.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_cnr(MeasurementSpec const &spec) {
  if(!std::isfinite(spec.noise_bandwidth) || spec.noise_bandwidth <= 0) {
    return "measurement: the noise bandwidth is not above 0";
  }
  double const centre = ((spec.start + spec.stop) / 2) + spec.noise_offset;
  if(centre + (spec.noise_bandwidth / 2) > spec.start && centre - (spec.noise_bandwidth / 2) < spec.stop) {
    return "measurement: the noise band overlaps the carrier";
  }
  return std::nullopt;
}

/**
 * The window check of harmonics and toi.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_window(MeasurementSpec const &spec) {
  if(!std::isfinite(spec.window) || spec.window < 0) {
    return "measurement: window is not a number of at least 0";
  }
  return std::nullopt;
}

/**
 * The harmonics' count check.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_count(MeasurementSpec const &spec) {
  if(spec.count < min_harmonics || spec.count > max_harmonics) {
    return "measurement: count is not within 2-10";
  }
  return std::nullopt;
}

/**
 * The TOI settings' checks.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_toi(MeasurementSpec const &spec) {
  if(spec.tone1.has_value() != spec.tone2.has_value()) {
    return "measurement: toi needs both tones or none";
  }
  return std::nullopt;
}

/**
 * The peak table's count check.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_peaks(MeasurementSpec const &spec) {
  if(spec.peaks < min_peaks || spec.peaks > max_peaks) {
    return "measurement: peaks is not within 1-100";
  }
  return std::nullopt;
}

/**
 * The burst settings' checks: the on/off threshold's drop below the peak.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_burst(MeasurementSpec const &spec) {
  if(!std::isfinite(spec.db) || spec.db < 0) {
    return "measurement: db is not a number of at least 0";
  }
  return std::nullopt;
}

// The rules of phase noise, the emission mask and the spurious search.
std::optional<std::string> check_phase_noise(MeasurementSpec const &spec) {
  if(spec.offsets.size() > 16 || !std::ranges::all_of(spec.offsets, [](double offset) { return offset > 0 && std::isfinite(offset); })) {
    return "measurement: offsets are not up to 16 numbers above 0";
  }
  if(!spec.offset_limits.empty() && (spec.offset_limits.size() != spec.offsets.size() ||
                                     !std::ranges::all_of(spec.offset_limits, [](auto const &limit) { return std::isfinite(limit.value_or(0)); }))) {
    return "measurement: offset_limits are not one number or null per offset";
  }
  if(spec.sides != "both" && spec.sides != "better") {
    return "measurement: sides is not both or better";
  }
  double const from = spec.int_start.value_or(0);
  if(!(from >= 0) || !(spec.int_stop.value_or(std::numeric_limits<double>::infinity()) > from)) {
    return "measurement: int_stop is not above int_start";
  }
  return std::nullopt;
}

std::optional<std::string> check_sem(MeasurementSpec const &spec) {
  if(spec.reference != "channel_power" && spec.reference != "peak") {
    return "measurement: reference is not channel_power or peak";
  }
  if(spec.segments.empty() || spec.segments.size() > 16) {
    return "measurement: sem needs 1 to 16 segments";
  }
  for(SemSegment const &segment : spec.segments) {
    if(!(segment.start >= 0) || !(segment.stop > segment.start) || !std::isfinite(segment.stop)) {
      return "measurement: a segment's offsets are not 0 <= start < stop";
    }
    if(segment.side != "both" && segment.side != "lower" && segment.side != "upper") {
      return "measurement: a segment's side is not both, lower or upper";
    }
    if(!segment.dbc.has_value() && !segment.dbm.has_value()) {
      return "measurement: a segment has no limit";
    }
    if(!(segment.ibw >= 0) || !std::isfinite(segment.ibw)) {
      return "measurement: a segment's bandwidth is not at least 0";
    }
  }
  return std::nullopt;
}

std::optional<std::string> check_spurious(MeasurementSpec const &spec) {
  if(spec.ranges.empty() || spec.ranges.size() > 16) {
    return "measurement: spurious needs 1 to 16 ranges";
  }
  if(!std::ranges::all_of(spec.ranges, [](SpurRange const &range) {
       return std::isfinite(range.start) && std::isfinite(range.stop) && std::isfinite(range.limit) && range.stop > range.start;
     })) {
    return "measurement: a range is not start < stop with a limit";
  }
  if(!(spec.margin >= 0) || !(spec.exclude >= 0)) {
    return "measurement: margin or exclude is below 0";
  }
  return check_window(spec);
}

/**
 * The cable_loss settings' check: the cable's length, above 0 when given.
 *
 * @param spec the measurement
 *
 * @return why it is refused, or nullopt
 */
std::optional<std::string> check_cable_loss(MeasurementSpec const &spec) {
  if(spec.length.has_value() && (!std::isfinite(spec.length.value()) || spec.length.value() <= 0)) {
    return "measurement: length is not above 0";
  }
  return std::nullopt;
}

} // namespace

std::optional<std::string> check(Settings const &settings, std::vector<device::Id> const &channels,
                                 std::optional<std::pair<double, double>> const &window) {
  for(auto [index, spec] : enumerate(settings.traces)) {
    std::string const number = std::to_string(index + 1);
    bool const known = spec.source.empty() ? !channels.empty() : std::ranges::find(channels, spec.source) != channels.end();
    if(!known) {
      return "trace " + number + ": source is not a channel of the stream";
    }
    if(spec.count < min_average_count || spec.count > max_average_count) {
      return "trace " + number + ": count is not within 2-10000";
    }
    if(auto why = check_math(spec.math, static_cast<std::size_t>(index) + 1); why.has_value()) {
      return why;
    }
  }
  if(!std::isfinite(settings.excursion) || settings.excursion < 0) {
    return "excursion is not a number of at least 0";
  }
  if(!settings.memory_math.empty() && !Memory::slot_of(settings.memory_math).has_value()) {
    return "memory_math is not MEM1, MEM2, MEM3, MEM4 or none";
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
    if(marker.trace_no < 1 || marker.trace_no > trace_count) {
      return "marker " + marker.id + ": trace_no is not within 1-6";
    }
    if(!marker.trace.empty() && !Memory::slot_of(marker.trace).has_value()) {
      return "marker " + marker.id + ": trace is not a memory slot";
    }
    if(auto why = check_marker(settings.markers, index, channels); why.has_value()) {
      return why;
    }
  }
  if(auto why = check_limits(settings.limits, settings.markers, channels); why.has_value()) {
    return why;
  }
  return check_vna(settings, window);
}

std::optional<std::string> check_measurement(MeasurementSpec const &spec) {
  if(std::ranges::find(measurement_ids, std::string_view{spec.id}) == measurement_ids.end()) {
    return "measurement is not channel_power, aclr, obw, cnr, harmonics, toi, peak_table, burst, gate, am, cable_loss, phase_noise, sem or spurious";
  }
  if(!std::isfinite(spec.start)) {
    return "measurement: start is not a number";
  }
  if(!std::isfinite(spec.stop)) {
    return "measurement: stop is not a number";
  }
  if(spec.start > spec.stop) {
    return "measurement: the channel's start is above its stop";
  }
  if(spec.gate_start.has_value() && !std::isfinite(spec.gate_start.value())) {
    return "measurement: gate_start is not a number";
  }
  if(spec.gate_stop.has_value() && !std::isfinite(spec.gate_stop.value())) {
    return "measurement: gate_stop is not a number";
  }
  if(spec.id == "aclr") {
    return check_aclr(spec);
  }
  if(spec.id == "obw") {
    return check_obw(spec);
  }
  if(spec.id == "cnr") {
    return check_cnr(spec);
  }
  if(spec.id == "harmonics") {
    if(auto const why = check_window(spec); why.has_value()) {
      return why;
    }
    return check_count(spec);
  }
  if(spec.id == "toi") {
    if(auto const why = check_window(spec); why.has_value()) {
      return why;
    }
    return check_toi(spec);
  }
  if(spec.id == "peak_table") {
    return check_peaks(spec);
  }
  if(spec.id == "phase_noise") {
    return check_phase_noise(spec);
  }
  if(spec.id == "sem") {
    return check_sem(spec);
  }
  if(spec.id == "spurious") {
    return check_spurious(spec);
  }
  if(spec.id == "burst") {
    return check_burst(spec);
  }
  if(spec.id == "cable_loss") {
    return check_cable_loss(spec);
  }
  return std::nullopt;
}

void chain_markers(Settings &settings) {
  // The chain groups: the on markers that track and are of the peak family, per place (trace number or slot).
  std::map<std::string, std::vector<std::size_t>> groups;
  for(auto [index, marker] : enumerate(settings.markers)) {
    if(!marker.enabled || !marker.track || (marker.kind != MarkerKind::peak && marker.kind != MarkerKind::next_peak)) {
      continue;
    }
    groups[marker.trace.empty() ? "T" + std::to_string(marker.trace_no) : marker.trace].push_back(static_cast<std::size_t>(index));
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
    return (spec.mode != TraceMode::clear_write && spec.mode != TraceMode::blank) || !spec.math.empty();
  });
  bool const time_domain_on = settings.time_domain.has_value() && settings.time_domain->mode != "off";
  return processing || !settings.markers.empty() || !settings.memory_math.empty() || settings.measurement.has_value() || !settings.limits.empty() ||
         settings.smoothing > 0 || !settings.ripple.empty() || settings.delay_aperture != DelayAperture{} || time_domain_on ||
         !settings.transducers.empty() || settings.spectrum.has_value() || settings.iq_view.has_value() || settings.extension.on ||
         !settings.fixtures.empty();
}

} // namespace rfbench::measure
