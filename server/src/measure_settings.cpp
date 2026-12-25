// The settings of a measure.set: one parser per object of the request and the keys they read.

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include "measure_requests_internal.hpp"

namespace rfbench::server {
namespace {

constexpr double default_excursion = 6;
constexpr std::int64_t max_average_count = 10000;
// The largest value the protocol's uint32 count field carries.
constexpr std::int64_t max_count_field = 4294967295;
// The four modes the legacy trace_mode field takes.
constexpr std::array<std::pair<std::string_view, measure::TraceMode>, 4> legacy_trace_modes{{
    {"clear_write", measure::TraceMode::clear_write},
    {"average", measure::TraceMode::average},
    {"max_hold", measure::TraceMode::max_hold},
    {"min_hold", measure::TraceMode::min_hold},
}};

/**
 * One entry of a measure.set `traces` list.
 *
 * @param json the entry object
 *
 * @return the trace, or why it is refused
 */
Parsed<measure::TraceSpec> parse_trace(Fields const &json, std::uint32_t number) {
  measure::TraceSpec spec;
  std::string const prefix = "trace " + std::to_string(number);
  if(auto const source = json.find("source"); source != json.end()) {
    if(!source->is_string()) {
      return std::unexpected(prefix + ": source is not a channel of the stream");
    }
    spec.source = source->get<std::string>();
  }
  if(auto const mode = json.find("mode"); mode != json.end()) {
    auto const found = mode->is_string() ? lookup(trace_modes, mode->get<std::string>()) : std::nullopt;
    if(!found.has_value()) {
      return std::unexpected(prefix + ": mode is not clear_write, average, max_hold, min_hold, view or blank");
    }
    spec.mode = found.value();
  }
  if(auto const count = json.find("count"); count != json.end()) {
    std::int64_t const value = count->is_number_integer() ? count->get<std::int64_t>() : -1;
    if(value < 0 || value > max_count_field) {
      return std::unexpected(prefix + ": count is not within 2-10000");
    }
    spec.count = static_cast<std::uint32_t>(value);
  }
  if(!read_string(json, "math", spec.math)) {
    return std::unexpected(prefix + ": math is not none, T1–T6, +T1–+T6 or MEM1–MEM4");
  }
  return spec;
}

// The array `key` of objects, each read by `parse_entry`; absent is empty. False when it is no array or an entry is not
// what parse_entry reads.
template <typename Entry, typename Parse>
bool read_entries(Fields const &json, char const *key, std::string const &scope, std::vector<Entry> &out, Parse parse_entry) {
  auto const list = json.find(key);
  if(list == json.end()) {
    return true;
  }
  if(!list->is_array()) {
    return false;
  }
  for(auto const &item : *list) {
    Fields const nested{.json = item, .scope = scope};
    Entry entry;
    if(!nested.is_object() || !parse_entry(nested, entry)) {
      return false;
    }
    out.push_back(std::move(entry));
  }
  return true;
}

// The fields of phase_noise, sem and spurious.
std::optional<std::string> parse_transmitter_fields(Fields const &json, measure::MeasurementSpec &spec) {
  if(!read_optional(json, "carrier", spec.carrier) || !read_string(json, "sides", spec.sides) || !read_optional(json, "int_start", spec.int_start) ||
     !read_optional(json, "int_stop", spec.int_stop) || !read_string(json, "reference", spec.reference) ||
     !read_number(json, "margin", spec.margin) || !read_number(json, "exclude", spec.exclude)) {
    return "measurement: a field of phase_noise, sem or spurious is of the wrong type";
  }
  if(auto const offsets = json.find("offsets"); offsets != json.end()) {
    if(!offsets->is_array() || !std::ranges::all_of(*offsets, [](auto const &offset) { return offset.is_number(); })) {
      return "measurement: offsets are not up to 16 numbers above 0";
    }
    spec.offsets = offsets->template get<std::vector<double>>();
  }
  if(auto const limits = json.find("offset_limits"); limits != json.end()) {
    if(!limits->is_array() || !std::ranges::all_of(*limits, [](auto const &limit) { return limit.is_number() || limit.is_null(); })) {
      return "measurement: offset_limits are not one number or null per offset";
    }
    for(auto const &limit : *limits) {
      spec.offset_limits.push_back(limit.is_null() ? std::nullopt : std::optional{limit.template get<double>()});
    }
  }
  bool const segments = read_entries(json, "segments", "measurement.segments.", spec.segments, [](Fields const &entry, measure::SemSegment &segment) {
    return read_number(entry, "start", segment.start) && read_number(entry, "stop", segment.stop) && read_string(entry, "side", segment.side) &&
           read_optional(entry, "dbc", segment.dbc) && read_optional(entry, "dbm", segment.dbm) && read_number(entry, "ibw", segment.ibw);
  });
  if(!segments) {
    return "measurement: segments are not {start, stop, side, dbc, dbm, ibw} objects";
  }
  bool const ranges = read_entries(json, "ranges", "measurement.ranges.", spec.ranges, [](Fields const &entry, measure::SpurRange &range) {
    return read_number(entry, "start", range.start) && read_number(entry, "stop", range.stop) && read_number(entry, "limit", range.limit);
  });
  if(!ranges) {
    return "measurement: ranges are not {start, stop, limit} objects";
  }
  return std::nullopt;
}

/**
 * One measurement of measure.set: the id and the fields of its kind; a field that is no number reads as the whole
 * measurement being no measurement, the value rules are the check's.
 *
 * @param json the measurement object
 *
 * @return the measurement, or why it is refused
 */
Parsed<measure::MeasurementSpec> parse_measurement(Fields const &json) {
  measure::MeasurementSpec spec;
  constexpr char const *no_measurement =
      "measurement is not channel_power, aclr, obw, cnr, harmonics, toi, peak_table, burst, gate, am, cable_loss, phase_noise, sem or spurious";
  if(!json.is_object() || !read_string(json, "id", spec.id) || !read_string(json, "mode", spec.mode) || !read_number(json, "start", spec.start) ||
     !read_number(json, "stop", spec.stop) || !read_number(json, "percent", spec.percent) || !read_number(json, "db_down", spec.db_down) ||
     !read_number(json, "db", spec.db) || !read_number(json, "noise_offset", spec.noise_offset) ||
     !read_number(json, "noise_bandwidth", spec.noise_bandwidth) || !read_number(json, "window", spec.window)) {
    return std::unexpected(no_measurement);
  }
  if(!read_optional(json, "gate_start", spec.gate_start) || !read_optional(json, "gate_stop", spec.gate_stop) ||
     !read_optional(json, "fundamental", spec.fundamental) || !read_optional(json, "tone1", spec.tone1) ||
     !read_optional(json, "tone2", spec.tone2) || !read_optional(json, "threshold", spec.threshold) || !read_optional(json, "length", spec.length)) {
    return std::unexpected(no_measurement);
  }
  if(auto const count = json.find("count"); count != json.end()) {
    std::int64_t const value = count->is_number_integer() ? count->get<std::int64_t>() : -1;
    if(value < 2 || value > 10) {
      return std::unexpected("measurement: count is not within 2-10");
    }
    spec.count = static_cast<std::uint32_t>(value);
  }
  if(auto const peaks = json.find("peaks"); peaks != json.end()) {
    std::int64_t const value = peaks->is_number_integer() ? peaks->get<std::int64_t>() : -1;
    if(value < 1 || value > 100) {
      return std::unexpected("measurement: peaks is not within 1-100");
    }
    spec.peaks = static_cast<std::uint32_t>(value);
  }
  if(auto const adjacent = json.find("adjacent"); adjacent != json.end()) {
    if(!adjacent->is_array()) {
      return std::unexpected("measurement: adjacent is not an array");
    }
    for(auto const &entry : *adjacent) {
      double offset = 0;
      double bandwidth = 0;
      Fields const nested{.json = entry, .scope = "measurement.adjacent."};
      if(!nested.is_object() || !read_number(nested, "offset", offset) || !read_number(nested, "bandwidth", bandwidth)) {
        return std::unexpected("measurement: an adjacent channel is not {offset, bandwidth} numbers");
      }
      spec.adjacent.push_back(measure::AclrBandSpec{.offset = offset, .bandwidth = bandwidth});
    }
  }
  if(auto why = parse_transmitter_fields(json, spec); why.has_value()) {
    return std::unexpected(std::move(*why));
  }
  return spec;
}

// The `spectrum` object of a measure.set on a computed spectrum stream; every field has a default.
Parsed<measure::SpectrumSpec> parse_spectrum(Fields const &json) {
  static constexpr std::array<std::pair<std::string_view, measure::SpectrumWindow>, 4> window_names{{
      {"rectangle", measure::SpectrumWindow::rectangle},
      {"hann", measure::SpectrumWindow::hann},
      {"blackman_harris", measure::SpectrumWindow::blackman_harris},
      {"flat_top", measure::SpectrumWindow::flat_top},
  }};
  static constexpr std::array<std::pair<std::string_view, measure::SpectrumDetector>, 2> detector_names{{
      {"average", measure::SpectrumDetector::average},
      {"peak", measure::SpectrumDetector::peak},
  }};
  if(!json.is_object()) {
    return std::unexpected("spectrum is not an object");
  }
  measure::SpectrumSpec spec;
  if(!read_number(json, "rbw", spec.rbw) || !(spec.rbw >= 0)) {
    return std::unexpected("spectrum.rbw is not a number of at least 0");
  }
  std::string window = "blackman_harris";
  std::string detector = "average";
  std::optional<measure::SpectrumWindow> found_window;
  if(read_string(json, "window", window)) {
    found_window = lookup(window_names, window);
  }
  if(!found_window.has_value()) {
    return std::unexpected("spectrum.window is not rectangle, hann, blackman_harris or flat_top");
  }
  std::optional<measure::SpectrumDetector> found_detector;
  if(read_string(json, "detector", detector)) {
    found_detector = lookup(detector_names, detector);
  }
  if(!found_detector.has_value()) {
    return std::unexpected("spectrum.detector is not average or peak");
  }
  spec.window = *found_window;
  spec.detector = *found_detector;
  return spec;
}

// The `iq_view` object of a measure.set on a computed IQ view stream; every field has a default.
Parsed<measure::IqViewSpec> parse_iq_view(Fields const &json) {
  if(!json.is_object()) {
    return std::unexpected("iq_view is not an object");
  }
  measure::IqViewSpec spec;
  if(!read_number(json, "span", spec.span) || !(spec.span >= 0)) {
    return std::unexpected("iq_view.span is not a number of at least 0");
  }
  if(!read_number(json, "offset", spec.offset) || !std::isfinite(spec.offset)) {
    return std::unexpected("iq_view.offset is not a number");
  }
  if(!read_number(json, "bandwidth", spec.bandwidth) || !(spec.bandwidth >= 0)) {
    return std::unexpected("iq_view.bandwidth is not a number of at least 0");
  }
  std::string demod{measure::demod_ids.front()};
  bool const named = read_string(json, "demod", demod);
  auto const place = std::ranges::find(measure::demod_ids, demod) - measure::demod_ids.begin();
  if(!named || place == std::ssize(measure::demod_ids)) {
    return std::unexpected("iq_view.demod is not off, am, fm or pm");
  }
  spec.demod = static_cast<measure::Demod>(place);
  if(!read_number(json, "low_pass", spec.low_pass) || !(spec.low_pass >= 0)) {
    return std::unexpected("iq_view.low_pass is not a number of at least 0");
  }
  if(!read_number(json, "high_pass", spec.high_pass) || !(spec.high_pass >= 0)) {
    return std::unexpected("iq_view.high_pass is not a number of at least 0");
  }
  if(!read_string(json, "source", spec.source)) {
    return std::unexpected("iq_view.source is not a string");
  }
  static constexpr std::array<double, 3> time_constants = {0, 50e-6, 75e-6};
  if(!read_number(json, "deemphasis", spec.deemphasis) || !std::ranges::contains(time_constants, spec.deemphasis)) {
    return std::unexpected("iq_view.deemphasis is not 0, 50e-6 or 75e-6");
  }
  return spec;
}

/**
 * The time domain of a measure.set request: its mode, window, time grid, velocity factor, distance-to-fault threshold
 * and gate. This reads the fields and their types; check_time_domain refuses the values.
 *
 * @param json the time_domain object
 *
 * @return the time domain, or why it is refused
 */
Parsed<measure::TimeDomainSpec> parse_time_domain(Fields const &json) {
  measure::TimeDomainSpec spec;
  if(!json.is_object()) {
    return std::unexpected("time_domain is not an object");
  }
  if(!read_string(json, "mode", spec.mode) || !read_string(json, "window", spec.window)) {
    return std::unexpected("time_domain mode or window is not a string");
  }
  if(!read_number(json, "kaiser_beta", spec.kaiser_beta) || !read_number(json, "velocity_factor", spec.velocity_factor) ||
     !read_number(json, "dtf_threshold", spec.dtf_threshold)) {
    return std::unexpected("time_domain kaiser_beta, velocity_factor or dtf_threshold is not a number");
  }
  if(!read_optional(json, "start", spec.start) || !read_optional(json, "stop", spec.stop)) {
    return std::unexpected("time_domain start or stop is not a number");
  }
  if(auto const points = json.find("points"); points != json.end()) {
    if(!points->is_number_integer()) {
      return std::unexpected("time_domain points is not an integer");
    }
    std::int64_t const value = points->get<std::int64_t>();
    if(value < 2 || std::cmp_greater(value, measure::max_time_domain_points)) {
      return std::unexpected("time_domain points is not within 2-10001");
    }
    spec.points = static_cast<std::uint32_t>(value);
  }
  if(auto const gate = json.find("gate"); gate != json.end() && !gate->is_null()) {
    if(!gate->is_object()) {
      return std::unexpected("time_domain gate is not an object");
    }
    measure::TimeGateSpec parsed_gate;
    Fields const nested{.json = *gate, .scope = "time_domain.gate."};
    if(!read_bool(nested, "on", parsed_gate.on) || !read_number(nested, "start", parsed_gate.start) ||
       !read_number(nested, "stop", parsed_gate.stop) || !read_string(nested, "shape", parsed_gate.shape) ||
       !read_string(nested, "type", parsed_gate.type)) {
      return std::unexpected("a time_domain gate must be an object with the gate fields");
    }
    spec.gate = parsed_gate;
  }
  return spec;
}

/**
 * The settings' port extension: `{"on", "ports": [port 1, port 2]}`, each port's fields defaulting to none.
 *
 * @param json the field
 *
 * @return the extension, or why it is refused
 */
Parsed<measure::ExtensionSpec> parse_extension(Fields const &json) {
  measure::ExtensionSpec extension;
  auto const refusal = std::unexpected("port_extension is not {on, ports: [port 1, port 2]} with numbers");
  if(!json.is_object() || !read_bool(json, "on", extension.on)) {
    return refusal;
  }
  if(auto const ports = json.find("ports"); ports != json.end()) {
    if(!ports->is_array() || ports->size() != extension.ports.size()) {
      return refusal;
    }
    for(auto [index, port] : enumerate(extension.ports)) {
      auto const &entry = (*ports)[static_cast<std::size_t>(index)];
      Fields const nested{.json = entry, .scope = "port_extension.ports."};
      if(!nested.is_object() || !read_number(nested, "delay", port.delay) || !read_number(nested, "loss", port.loss) ||
         !read_number(nested, "loss_hz", port.loss_hz) || !read_number(nested, "dc_loss", port.dc_loss)) {
        return refusal;
      }
    }
  }
  return extension;
}

/**
 * One marker of measure.set.
 *
 * @param json the marker object
 *
 * @return the marker, or why it is refused
 */
Parsed<measure::MarkerSpec> parse_marker(Fields const &json) {
  measure::MarkerSpec marker;
  std::string kind;
  if(!json.is_object() || !read_string(json, "id", marker.id) || !read_string(json, "kind", kind) || !read_string(json, "channel", marker.channel) ||
     !read_string(json, "trace", marker.trace) || !read_string(json, "of", marker.of) || !read_string(json, "reference", marker.reference) ||
     !read_number(json, "x", marker.x) || !read_number(json, "db", marker.db) || !read_bool(json, "track", marker.track) ||
     !read_bool(json, "enabled", marker.enabled)) {
    return std::unexpected("a marker must be an object with the marker fields");
  }
  auto const found = lookup(marker_kinds, kind);
  if(!found.has_value()) {
    return std::unexpected("marker " + marker.id + ": kind is not x, peak, min, next_peak, peak_left, peak_right, ndb or noise");
  }
  marker.kind = found.value();
  if((marker.kind == measure::MarkerKind::x || marker.kind == measure::MarkerKind::noise) && !json.contains("x")) {
    return std::unexpected("marker " + marker.id + ": an x or noise marker needs x");
  }
  if(auto const read = read_trace_no(json, "marker " + marker.id, marker.trace_no); !read.has_value()) {
    return std::unexpected(read.error());
  }
  return marker;
}

/**
 * One fixture of a measure.set `fixtures` list.
 *
 * @param json the entry
 *
 * @return the fixture, or why it is refused
 */
Parsed<measure::FixtureSpec> parse_fixture(Fields const &json) {
  measure::FixtureSpec fixture;
  std::string mode = "deembed";
  double port = 1;
  double vna_side = 1;
  if(!json.is_object() || !read_string(json, "name", fixture.name) || !read_string(json, "mode", mode) || !read_number(json, "port", port) ||
     !read_number(json, "vna_side", vna_side) || !read_bool(json, "enabled", fixture.enabled) || (mode != "deembed" && mode != "embed") ||
     (port != 1 && port != 2) || (vna_side != 1 && vna_side != 2)) {
    return std::unexpected("a fixture must be an object with the fixture fields");
  }
  fixture.mode = mode == "embed" ? measure::FixtureMode::embed : measure::FixtureMode::deembed;
  fixture.port = static_cast<std::uint8_t>(port);
  fixture.vna_side = static_cast<std::uint8_t>(vna_side);
  auto const no_rows = std::unexpected("fixture " + fixture.name + ": points are not [Hz, 8 numbers] rows");
  auto const points = json.find("points");
  if(points == json.end() || !points->is_array()) {
    return no_rows;
  }
  // The frequency and four complex values.
  constexpr std::size_t row_numbers = 9;
  for(auto const &row : *points) {
    if(!row.is_array() || row.size() != row_numbers || !std::ranges::all_of(row, [](nlohmann::json const &cell) { return cell.is_number(); })) {
      return no_rows;
    }
    measure::FixturePoint point{.f = row[0].get<double>()};
    for(auto [index, value] : enumerate(point.s)) {
      auto const first = 1 + (2 * static_cast<std::size_t>(index));
      value = {row[first].get<double>(), row[first + 1].get<double>()};
    }
    fixture.points.push_back(point);
  }
  return fixture;
}

// The legacy fields set trace 1 after the list, when the request carries them; with the other fields of the traces and
// markers that are no objects.
Parsed<void> parse_trace_fields(Fields const &params, measure::Settings &settings) {
  if(auto const field = params.find("trace_mode"); field != params.end()) {
    std::string mode = "clear_write";
    std::optional<measure::TraceMode> trace_mode;
    if(read_string(params, "trace_mode", mode)) {
      trace_mode = lookup(legacy_trace_modes, mode);
    }
    if(!trace_mode.has_value()) {
      return std::unexpected("trace_mode is not clear_write, average, max_hold or min_hold");
    }
    settings.traces[0].mode = trace_mode.value();
  }
  if(auto const count = params.find("average_count"); count != params.end()) {
    std::int64_t const value = count->is_number_integer() ? count->get<std::int64_t>() : -1;
    if(value < 2 || value > max_average_count) {
      return std::unexpected("average_count is not within 2-10000");
    }
    settings.traces[0].count = static_cast<std::uint32_t>(value);
  }
  if(!read_number(params, "excursion", settings.excursion)) {
    return std::unexpected("excursion is not a number of at least 0");
  }
  if(auto const math = params.find("memory_math"); math != params.end() && !math->is_null()) {
    // None is absent or null; an empty string is another value and is refused.
    if(!math->is_string() || math->get<std::string>().empty()) {
      return std::unexpected("memory_math is not MEM1, MEM2, MEM3, MEM4 or none");
    }
    settings.memory_math = math->get<std::string>();
  }
  return {};
}

// The `traces` list: a trace it does not name is blank.
Parsed<void> parse_traces(Fields const &params, measure::Settings &settings) {
  auto const traces = params.find("traces");
  if(traces == params.end()) {
    return {};
  }
  if(!traces->is_array()) {
    return std::unexpected("traces is not an array");
  }
  for(auto &spec : settings.traces) {
    spec.mode = measure::TraceMode::blank;
  }
  std::array<bool, static_cast<std::size_t>(last_trace)> seen{};
  for(auto const &entry : *traces) {
    Fields const nested{.json = entry, .scope = "traces."};
    auto const id = nested.is_object() ? nested.find("id") : nested.end();
    std::int64_t const number = id != entry.end() && id->is_number_integer() ? id->get<std::int64_t>() : 0;
    if(number < 1 || number > last_trace || seen[static_cast<std::size_t>(number - 1)]) {
      return std::unexpected("a trace id is not within 1-6 or used twice");
    }
    seen[static_cast<std::size_t>(number - 1)] = true;
    auto spec = parse_trace(nested, static_cast<std::uint32_t>(number));
    if(!spec.has_value()) {
      return std::unexpected(std::move(spec.error()));
    }
    settings.traces[static_cast<std::size_t>(number - 1)] = std::move(*spec);
  }
  return {};
}

// The numbers and the unit of the trace processing.
Parsed<void> parse_smoothing_fields(Fields const &params, measure::Settings &settings) {
  if(!read_number(params, "smoothing", settings.smoothing)) {
    return std::unexpected("smoothing is not within 0-100");
  }
  if(!read_number(params, "delay_aperture", settings.delay_aperture.value)) {
    return std::unexpected("delay_aperture is not above 0");
  }
  std::string unit = "pts";
  if(!read_string(params, "delay_aperture_unit", unit) || (unit != "pts" && unit != "hz")) {
    return std::unexpected("delay_aperture_unit is not pts or hz");
  }
  settings.delay_aperture.hz = unit == "hz";
  return {};
}

// Every entry of the list under `key`, parsed and appended; an absent field adds nothing.
template <typename Spec>
Parsed<void> parse_list(Fields const &params, char const *key, std::string_view scope, Parsed<Spec> (*parse)(Fields const &),
                        std::vector<Spec> &out) {
  auto const list = params.find(key);
  if(list == params.end()) {
    return {};
  }
  if(!list->is_array()) {
    return std::unexpected(std::string{key} + " is not an array");
  }
  for(auto const &entry : *list) {
    auto spec = parse({.json = entry, .scope = scope});
    if(!spec.has_value()) {
      return std::unexpected(std::move(spec.error()));
    }
    out.push_back(std::move(*spec));
  }
  return {};
}

// The object under `key`, parsed into `out`; an absent or null field leaves it as it is.
template <typename Spec, typename Out>
Parsed<void> parse_object(Fields const &params, char const *key, std::string_view scope, Parsed<Spec> (*parse)(Fields const &), Out &out) {
  auto const object = params.find(key);
  if(object == params.end() || object->is_null()) {
    return {};
  }
  auto spec = parse({.json = *object, .scope = scope});
  if(!spec.has_value()) {
    return std::unexpected(std::move(spec.error()));
  }
  out = std::move(*spec);
  return {};
}

// The port extension, whose null is refused like any other value that is no object.
Parsed<void> parse_extension_field(Fields const &params, measure::Settings &settings) {
  auto const extension = params.find("port_extension");
  if(extension == params.end()) {
    return {};
  }
  auto spec = parse_extension({.json = *extension, .scope = "port_extension."});
  if(!spec.has_value()) {
    return std::unexpected(std::move(spec.error()));
  }
  settings.extension = *spec;
  return {};
}

} // namespace

// The settings of a measure.set request. The order of the steps is the order in which a request with several faults
// names one; the values' own rules are measure::check's.
Parsed<measure::Settings> parse_settings(Fields const &params) {
  measure::Settings settings{.traces = measure::default_traces(),
                             .markers = {},
                             .excursion = default_excursion,
                             .memory_math = {},
                             .measurement = std::nullopt,
                             .limits = {},
                             .smoothing = 0,
                             .delay_aperture = {},
                             .ripple = {},
                             .stop_on_fail = false};
  auto const read = parse_traces(params, settings)
                        .and_then([&] { return parse_trace_fields(params, settings); })
                        .and_then([&] { return parse_object(params, "measurement", "measurement.", parse_measurement, settings.measurement); })
                        .and_then([&] { return parse_list(params, "limits", "limits.", parse_limit, settings.limits); })
                        .and_then([&] { return parse_smoothing_fields(params, settings); })
                        .and_then([&] { return parse_list(params, "ripple", "ripple.", parse_ripple, settings.ripple); })
                        .and_then([&] { return parse_object(params, "time_domain", "time_domain.", parse_time_domain, settings.time_domain); })
                        .and_then([&] { return parse_list(params, "transducers", "transducers.", parse_transducer, settings.transducers); })
                        .and_then([&] { return parse_extension_field(params, settings); })
                        .and_then([&] { return parse_list(params, "fixtures", "fixtures.", parse_fixture, settings.fixtures); })
                        .and_then([&] { return parse_object(params, "spectrum", "spectrum.", parse_spectrum, settings.spectrum); })
                        .and_then([&] { return parse_object(params, "iq_view", "iq_view.", parse_iq_view, settings.iq_view); })
                        .and_then([&]() -> Parsed<void> {
                          if(!read_bool(params, "stop_on_fail", settings.stop_on_fail)) {
                            return std::unexpected("stop_on_fail is not a boolean");
                          }
                          return {};
                        })
                        .and_then([&] { return parse_list(params, "markers", "markers.", parse_marker, settings.markers); });
  if(!read.has_value()) {
    return std::unexpected(read.error());
  }
  return settings;
}

/**
 * The JSON of one marker of the `measure.set` answer: the effective marker after the chain rule, with the request's
 * fields.
 *
 * @param marker the marker
 *
 * @return the object
 */
nlohmann::json marker_answer_json(measure::MarkerSpec const &marker) {
  nlohmann::json out{{"id", marker.id}, {"kind", kind_name(marker.kind)}, {"track", marker.track}, {"enabled", marker.enabled}};
  if(!marker.channel.empty()) {
    out["channel"] = marker.channel;
  }
  if(!marker.trace.empty()) {
    out["trace"] = marker.trace;
  }
  if(marker.trace_no != 1) {
    out["trace_no"] = marker.trace_no;
  }
  if(marker.kind == measure::MarkerKind::x || marker.kind == measure::MarkerKind::noise) {
    out["x"] = marker.x;
  }
  if(!marker.of.empty()) {
    out["of"] = marker.of;
  }
  if(marker.kind == measure::MarkerKind::ndb) {
    out["db"] = marker.db;
  }
  if(!marker.reference.empty()) {
    out["reference"] = marker.reference;
  }
  return out;
}

/**
 * The JSON of one fixture: its `measure.set` fields.
 *
 * @param fixture the fixture
 *
 * @return the object
 */
nlohmann::json fixture_answer_json(measure::FixtureSpec const &fixture) {
  nlohmann::json points = nlohmann::json::array();
  for(auto const &point : fixture.points) {
    nlohmann::json row = nlohmann::json::array({point.f});
    for(auto const &value : point.s) {
      row.push_back(value.real());
      row.push_back(value.imag());
    }
    points.push_back(std::move(row));
  }
  return nlohmann::json{
      {"name", fixture.name},         {"port", fixture.port},       {"mode", fixture.mode == measure::FixtureMode::embed ? "embed" : "deembed"},
      {"vna_side", fixture.vna_side}, {"enabled", fixture.enabled}, {"points", std::move(points)}};
}

std::set<std::string> settings_keys_read(nlohmann::json const &params, std::string &why) {
  std::set<std::string> keys;
  seen_keys = &keys;
  if(auto const settings = parse_settings({.json = params, .scope = ""}); !settings.has_value()) {
    why = settings.error();
  }
  seen_keys = nullptr;
  return keys;
}

} // namespace rfbench::server
