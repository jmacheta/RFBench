#include <cmath>
#include <functional>
#include <utility>

#include "measure_requests_internal.hpp"
#include "rfbench/measure/run.hpp"

namespace rfbench::server {
namespace {

/** NaN and infinities go as "nan", "inf" and "-inf". */
nlohmann::json json_number(double value) {
  if(std::isfinite(value)) {
    return value;
  }
  if(value != value) {
    return "nan";
  }
  return value > 0 ? "inf" : "-inf";
}

/** With a revision that differs when the values do. */
nlohmann::json transducers_json(std::vector<measure::TransducerSpec> const &chain, std::vector<std::string> const &warnings) {
  nlohmann::json factors = nlohmann::json::array();
  constexpr std::size_t hash_step = 31;
  std::size_t revision = 0;
  auto const mix = [&revision](double value) { revision = (revision * hash_step) + std::hash<double>{}(value); };
  for(auto const &factor : chain) {
    if(factor.enabled) {
      factors.push_back(nlohmann::json{{"name", factor.name}, {"kind", kind_name(factor.kind)}});
      mix(static_cast<double>(factor.kind));
      for(auto const &point : factor.points) {
        mix(point.f);
        mix(point.db);
      }
    }
  }
  return nlohmann::json{{"factors", std::move(factors)}, {"revision", static_cast<std::uint32_t>(revision)}, {"warnings", warnings}};
}

void put(nlohmann::json &out, char const *key, std::optional<double> const &value) {
  if(value.has_value()) {
    out[key] = *value;
  }
}

void put(nlohmann::json &out, char const *key, measure::Bound bound) {
  if(bound != measure::Bound::none) {
    out[key] = bound == measure::Bound::min ? "min" : "max";
  }
}

nlohmann::json row_json(measure::Row const &row) {
  nlohmann::json out{{"id", row.id}, {"label", row.label}, {"unit", row.unit}, {"reason", row.reason}};
  put(out, "x", row.x);
  if(row.x.has_value()) {
    out["x_unit"] = row.x_unit;
  }
  put(out, "value", row.value);
  put(out, "bound", row.bound);
  put(out, "limit", row.limit);
  put(out, "margin", row.margin);
  if(row.passed.has_value()) {
    out["passed"] = *row.passed;
  }
  if(row.state.has_value()) {
    out["state"] = std::string{measure::line_state_name(*row.state)};
  }
  return out;
}

nlohmann::json state_json(std::optional<measure::LineState> state) {
  return state ? nlohmann::json(std::string{measure::line_state_name(*state)}) : nlohmann::json{};
}

void put_state(nlohmann::json &piece, std::optional<measure::LineState> state, std::optional<double> margin) {
  piece["state"] = state_json(state);
  piece["margin"] = margin ? json_number(*margin) : nlohmann::json{};
}

/** Only what there is to draw. */
nlohmann::json art_json(measure::Art const &art) {
  nlohmann::json out = nlohmann::json::object();
  for(auto const &band : art.bands) {
    out["bands"].push_back(nlohmann::json{{"from", band.from}, {"to", band.to}});
  }
  for(double const line : art.lines) {
    out["lines"].push_back(nlohmann::json{{"x", line}});
  }
  for(double const level : art.levels) {
    out["levels"].push_back(nlohmann::json{{"y", level}});
  }
  for(auto const &limit : art.limits) {
    nlohmann::json piece{{"from", limit.from}, {"to", limit.to}, {"y", json_number(limit.y)}, {"y2", json_number(limit.y2)}};
    piece["state"] = state_json(limit.state);
    out["limits"].push_back(std::move(piece));
  }
  for(auto const &mark : art.marks) {
    out["marks"].push_back(nlohmann::json{{"x", mark.x}, {"y", json_number(mark.y)}, {"label", mark.label}});
  }
  return out;
}

nlohmann::json measurement_json(measure::MeasurementResult const &measurement) {
  nlohmann::json rows = nlohmann::json::array();
  for(auto const &row : measurement.rows) {
    rows.push_back(row_json(row));
  }
  nlohmann::json out{{"id", measurement.id},    {"label", measurement.label},      {"unit", measurement.unit}, {"warnings", measurement.warnings},
                     {"rows", std::move(rows)}, {"art", art_json(measurement.art)}};
  put(out, "value", measurement.value);
  put(out, "bound", measurement.bound);
  if(measurement.unsuited_detector) {
    out["unsuited_detector"] = true;
  }
  if(!measurement.value.has_value()) {
    out["reason"] = measurement.reason;
  }
  if(measurement.passed.has_value()) {
    out["passed"] = *measurement.passed;
  }
  for(auto const &point : measurement.curve) {
    out["curve"].push_back(nlohmann::json{{"x", point.x}, {"y", point.y}});
  }
  return out;
}

/** A field without its columns. */
nlohmann::json column_json(measure::Field const &field) {
  constexpr std::array kinds{"number", "integer", "choice", "table", "text"};
  nlohmann::json out{{"id", field.id}, {"label", field.label}, {"kind", kinds.at(static_cast<std::size_t>(field.kind))}};
  if(field.kind == measure::FieldKind::number || field.kind == measure::FieldKind::integer) {
    out["unit"] = field.unit;
  }
  if(field.optional) {
    out["optional"] = true;
  }
  put(out, "min", field.min);
  put(out, "max", field.max);
  put(out, "above", field.above);
  put(out, "default", field.value);
  put(out, "default_at", field.default_at);
  put(out, "default_width", field.default_width);
  if(!field.choice.empty()) {
    out["default"] = field.choice;
  }
  for(auto const &option : field.options) {
    out["options"].push_back(nlohmann::json{{"value", option.value}, {"label", option.label}});
  }
  if(!field.when_field.empty()) {
    out["when"] = nlohmann::json{{"field", field.when_field}, {"value", field.when_value}};
  }
  if(!field.role.empty()) {
    out["role"] = field.role;
  }
  if(field.more) {
    out["more"] = true;
  }
  return out;
}

nlohmann::json field_json(measure::Field const &field) {
  nlohmann::json out = column_json(field);
  if(field.kind != measure::FieldKind::table) {
    return out;
  }
  for(auto const &column : std::span{field.columns, field.column_count}) {
    out["columns"].push_back(column_json(column));
  }
  out["min_rows"] = field.min_rows;
  out["max_rows"] = field.max_rows;
  if(!field.default_rows.empty()) {
    out["default"] = nlohmann::json::parse(field.default_rows);
  }
  return out;
}

/** Six significant digits keep the header's arrays small. */
nlohmann::json limited_json(double value) {
  if(!std::isfinite(value) || value == 0.0) {
    return json_number(value);
  }
  double const exponent = std::floor(std::log10(std::abs(value)));
  double const scale = std::pow(10.0, 5.0 - exponent);
  return json_number(std::round(value * scale) / scale);
}

nlohmann::json readout_json(measure::Readout const &readout) {
  nlohmann::json out{
      {"id", readout.id}, {"channel", readout.channel}, {"found", readout.found}, {"unit", readout.unit}, {"warnings", readout.warnings}};
  if(readout.memory != 0) {
    out["memory"] = readout.memory;
  }
  if(!readout.found) {
    return out;
  }
  out["x"] = readout.x;
  if(readout.y.has_value()) {
    out["y"] = readout.y.value();
  } else if(readout.value.has_value()) {
    out["y"] = nlohmann::json{{"re", readout.value->real()}, {"im", readout.value->imag()}};
  }
  if(readout.formats.has_value()) {
    auto const &formats = readout.formats.value();
    out["formats"] =
        nlohmann::json{{"logmag", json_number(formats.logmag)}, {"mag", json_number(formats.mag)},     {"phase", json_number(formats.phase)},
                       {"unwrap", json_number(formats.unwrap)}, {"re", json_number(formats.re)},       {"im", json_number(formats.im)},
                       {"swr", json_number(formats.swr)},       {"rl", json_number(formats.rl)},       {"z_r", json_number(formats.z_r)},
                       {"z_x", json_number(formats.z_x)},       {"z_mag", json_number(formats.z_mag)}, {"g", json_number(formats.g)},
                       {"b", json_number(formats.b)},           {"y_mag", json_number(formats.y_mag)}, {"delay", json_number(formats.delay)}};
  }
  for(auto const &[key, field] : {std::pair{"dx", &readout.dx}, std::pair{"dy", &readout.dy}, std::pair{"left", &readout.left},
                                  std::pair{"right", &readout.right}, std::pair{"noise", &readout.noise}}) {
    if(field->has_value()) {
      out[key] = field->value();
    }
  }
  if(readout.dy.has_value()) {
    out["dy_unit"] = readout.dy_unit;
  }
  if(readout.noise.has_value()) {
    out["noise_unit"] = readout.noise_unit;
  }
  if(readout.left.has_value() && readout.right.has_value()) {
    out["bandwidth"] = readout.right.value() - readout.left.value();
  }
  return out;
}

nlohmann::json limits_json(measure::LimitsReport const &report) {
  nlohmann::json lines = nlohmann::json::array();
  bool complete = true;
  for(auto const &line : report.lines) {
    complete = complete && line.evaluated;
    nlohmann::json entry{{"id", line.id}, {"name", line.name}, {"reason", line.reason}};
    if(line.shift.has_value()) {
      entry["shift"] = nlohmann::json{line.shift->x, line.shift->y};
    }
    if(line.evaluated) {
      entry["passed"] = line.passed;
      if(line.worst_margin.has_value()) {
        entry["worst_margin"] = json_number(line.worst_margin.value()); // an SWR of +∞ against an upper line gives −∞
      }
      entry["worst_x"] = line.worst_x;
      nlohmann::json ranges = nlohmann::json::array();
      for(auto const &range : line.ranges) {
        ranges.push_back(nlohmann::json{range.start, range.end});
      }
      entry["ranges"] = std::move(ranges);
      entry["unit"] = line.unit;
      nlohmann::json segments = nlohmann::json::array();
      for(auto const &segment : line.segments) {
        put_state(segments.emplace_back(nlohmann::json::object()), segment.state, segment.margin);
      }
      entry["segments"] = std::move(segments);
    }
    lines.push_back(std::move(entry));
  }
  nlohmann::json out{{"lines", std::move(lines)}};
  // A line that was skipped leaves the report without a verdict, unless another one already fails.
  if(!report.passed || complete) {
    out["passed"] = report.passed;
  }
  return out;
}

nlohmann::json ripple_json(measure::RippleReport const &report) {
  nlohmann::json tables = nlohmann::json::array();
  bool complete = true;
  for(auto const &table : report.tables) {
    complete = complete && table.evaluated;
    nlohmann::json entry{{"id", table.id}, {"name", table.name}, {"reason", table.reason}};
    if(table.evaluated) {
      entry["passed"] = table.passed;
      entry["unit"] = table.unit;
      nlohmann::json bands = nlohmann::json::array();
      for(auto const &band : table.bands) {
        nlohmann::json band_entry{{"f1", band.f1}, {"f2", band.f2}, {"max", band.max}, {"passed", band.passed}, {"reason", band.reason}};
        if(band.measured.has_value()) {
          band_entry["measured"] = json_number(band.measured.value()); // +∞ for a band holding an SWR of +∞
        }
        bands.push_back(std::move(band_entry));
      }
      entry["bands"] = std::move(bands);
    }
    tables.push_back(std::move(entry));
  }
  nlohmann::json out{{"tables", std::move(tables)}};
  if(!report.passed || complete) {
    out["passed"] = report.passed;
  }
  return out;
}

nlohmann::json time_domain_json(measure::TimeDomainResult const &time_domain_result) {
  nlohmann::json out{{"mode", mode_name(time_domain_result.mode)}, {"reason", time_domain_result.reason}, {"warnings", time_domain_result.warnings}};
  out["time"] = limited_array(time_domain_result.time);
  out["distance"] = nlohmann::json::object();
  if(!time_domain_result.time.empty()) {
    out["distance"] = {{"reflection", limited_array(time_domain_result.reflection_distance)},
                       {"transmission", limited_array(time_domain_result.transmission_distance)}};
  }
  out["channels"] = channel_arrays(time_domain_result.values);
  nlohmann::json faults = nlohmann::json::array();
  for(auto const &list : time_domain_result.faults) {
    nlohmann::json entries = nlohmann::json::array();
    for(auto const &fault : list) {
      entries.push_back(nlohmann::json{{"distance", limited_json(fault.distance)}, {"level_db", limited_json(fault.level_db)}});
    }
    faults.push_back(std::move(entries));
  }
  out["faults"] = std::move(faults);
  return out;
}

/** limits, ripple, delay, unwrap and time_domain; empty when the result carries none. */
nlohmann::json vna_json(measure::Result const &result) {
  nlohmann::json out = nlohmann::json::object();
  if(result.limits.has_value()) {
    out["limits"] = limits_json(result.limits.value());
  }
  if(result.time_domain.has_value()) {
    out["time_domain"] = time_domain_json(result.time_domain.value());
    if(result.time_domain->gate.has_value()) {
      // The readout corner badges the gate and the time view draws it.
      out["time_gate"] = nlohmann::json{{"start", result.time_domain->gate->start}, {"stop", result.time_domain->gate->stop}};
    }
  }
  if(!result.delay.empty()) {
    out["delay"] = channel_arrays(result.delay);
  }
  if(!result.unwrap.empty()) {
    out["unwrap"] = channel_arrays(result.unwrap);
  }
  if(result.ripple.has_value()) {
    out["ripple"] = ripple_json(result.ripple.value());
  }
  return out;
}

} // namespace

nlohmann::json limited_array(std::vector<double> const &values) {
  nlohmann::json::array_t array;
  array.reserve(values.size());
  for(double const value : values) {
    array.push_back(limited_json(value));
  }
  return array;
}

// null for a channel without values.
nlohmann::json channel_arrays(std::vector<std::vector<double>> const &channels) {
  nlohmann::json out = nlohmann::json::array();
  for(auto const &values : channels) {
    out.push_back(values.empty() ? nlohmann::json(nullptr) : limited_array(values));
  }
  return out;
}

/** `level_offset`, `transducers` of a chain, `deembed` of the port extension, the fixtures and the reference impedance. */
void add_correction(measure::Settings const &settings, std::vector<std::string> const &warnings, nlohmann::json &measure) {
  if(settings.level_offset != 0) {
    measure["level_offset"] = settings.level_offset;
  }
  if(!settings.extension.on && settings.fixtures.empty() && settings.reference_ohm == measure::device_ohm) {
    if(!settings.transducers.empty()) {
      measure["transducers"] = transducers_json(settings.transducers, warnings);
    }
    return;
  }
  measure["deembed"] = nlohmann::json{{"warnings", warnings}};
}

/** {"measure": {...}}: one entry per non-blank trace. */
nlohmann::json measure_header(measure::Result const &result) {
  nlohmann::json markers = nlohmann::json::array();
  for(auto const &readout : result.markers) {
    markers.push_back(readout_json(readout));
  }
  nlohmann::json traces = nlohmann::json::array();
  for(auto const &entry : result.traces) {
    nlohmann::json trace{{"id", entry.id},       {"source", entry.source}, {"mode", mode_name(entry.mode)}, {"average_count", entry.average_count},
                         {"count", entry.count}, {"sweeps", entry.sweeps}};
    if(!entry.math_reason.empty()) {
      trace["math_reason"] = entry.math_reason;
    }
    traces.push_back(std::move(trace));
  }
  nlohmann::json body{{"traces", std::move(traces)}, {"markers", std::move(markers)}};
  if(!result.device_trace_mode.empty()) {
    body["device_trace_mode"] = result.device_trace_mode;
  }
  if(result.measurement.has_value()) {
    body["measurement"] = measurement_json(result.measurement.value());
  }
  body.update(vna_json(result));
  return nlohmann::json{{"measure", std::move(body)}};
}

nlohmann::json measure_result_json(measure::Result const &result) {
  auto header = measure_header(result);
  // The transducer chain, or with a port extension or a fixture, deembed.
  measure::Settings settings{};
  settings.transducers = {measure::TransducerSpec{}};
  settings.level_offset = 1;
  add_correction(settings, result.correction_warnings, header["measure"]);
  settings.extension.on = true;
  add_correction(settings, result.correction_warnings, header["measure"]);
  return header;
}

nlohmann::json methods_json() {
  nlohmann::json methods = nlohmann::json::array();
  for(auto const &method : measure::measurement_methods()) {
    nlohmann::json fields = nlohmann::json::array();
    for(auto const &field : method.fields) {
      fields.push_back(field_json(field));
    }
    methods.push_back(nlohmann::json{{"id", method.id},
                                     {"label", method.label},
                                     {"group", method.group},
                                     {"data", nlohmann::json::array({method.data})},
                                     {"average", method.average},
                                     {"fields", std::move(fields)}});
  }
  return nlohmann::json{{"methods", std::move(methods)}};
}

nlohmann::json run_fields_json() {
  nlohmann::json out = nlohmann::json::object();
  for(auto const &one : measure::run_fields()) {
    out[one.id] = field_json(one);
  }
  return out;
}

nlohmann::json protocol_names() {
  nlohmann::json out;
  for(auto const &[name, mode] : trace_modes) {
    out["trace_modes"].push_back(name);
  }
  for(auto const &[name, kind] : marker_kinds) {
    out["marker_kinds"].push_back(name);
  }
  for(auto const &method : measure::measurement_methods()) {
    out["measurement_modes"].push_back(method.id);
  }
  out["demod_modes"] = measure::demod_ids;
  out["demod_results"] = measure::demod_result_ids;
  return out;
}

} // namespace rfbench::server
