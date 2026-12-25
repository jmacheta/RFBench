// The `measure` header field of a processed frame: a measure::Result as the protocol's JSON.

#include <cmath>
#include <functional>
#include <utility>

#include "measure_requests_internal.hpp"

namespace rfbench::server {
namespace {

/**
 * One number as the protocol's JSON writes it: NaN and infinities as the strings "nan", "inf" and "-inf".
 *
 * @param value the number
 *
 * @return the JSON value
 */
nlohmann::json json_number(double value) {
  if(std::isfinite(value)) {
    return value;
  }
  if(value != value) {
    return "nan";
  }
  return value > 0 ? "inf" : "-inf";
}

/**
 * The `transducers` field of the `measure` header: the enabled factors, a revision that differs when their values do and
 * why points have no value.
 *
 * @param chain the stream's factors
 * @param warnings the correction's warnings
 *
 * @return the field
 */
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

/**
 * The adjacent channels of an ACLR result as a JSON array.
 *
 * @param measurement the result
 *
 * @return the array
 */
nlohmann::json aclr_adjacent_json(measure::MeasurementResult const &measurement) {
  nlohmann::json adjacent = nlohmann::json::array();
  for(auto const &band : measurement.adjacent) {
    nlohmann::json entry{{"offset", band.offset}, {"bandwidth", band.bandwidth}};
    if(band.lower_power.has_value()) {
      entry["lower_power"] = band.lower_power.value();
    }
    if(band.lower_ratio.has_value()) {
      entry["lower_ratio"] = band.lower_ratio.value();
    }
    if(band.upper_power.has_value()) {
      entry["upper_power"] = band.upper_power.value();
    }
    if(band.upper_ratio.has_value()) {
      entry["upper_ratio"] = band.upper_ratio.value();
    }
    adjacent.push_back(std::move(entry));
  }
  return adjacent;
}

/**
 * The harmonics of a harmonics result as a JSON array.
 *
 * @param measurement the result
 *
 * @return the array
 */
nlohmann::json harmonics_json(measure::MeasurementResult const &measurement) {
  nlohmann::json harmonics = nlohmann::json::array();
  for(auto const &harmonic : measurement.harmonics) {
    nlohmann::json entry{{"n", harmonic.n}, {"reason", harmonic.reason}};
    if(harmonic.x.has_value()) {
      entry["x"] = harmonic.x.value();
    }
    if(harmonic.level.has_value()) {
      entry["level"] = harmonic.level.value();
    }
    harmonics.push_back(std::move(entry));
  }
  return harmonics;
}

/**
 * The two IM3 sides of a TOI result as JSON objects under their keys.
 *
 * @param out the object to fill
 * @param measurement the result
 */
void toi_sides_json(nlohmann::json &out, measure::MeasurementResult const &measurement) {
  for(auto const &[key, side] : {std::pair{"im3_lower", measurement.im3_lower}, std::pair{"im3_upper", measurement.im3_upper}}) {
    nlohmann::json entry{{"reason", side.reason}};
    if(side.x.has_value()) {
      entry["x"] = side.x.value();
    }
    if(side.power.has_value()) {
      entry["power"] = side.power.value();
    }
    if(side.toi.has_value()) {
      entry["toi"] = side.toi.value();
    }
    out[key] = std::move(entry);
  }
}

/**
 * The 10 % and 90 % points of a burst's rise or fall as a JSON array.
 *
 * @param points the points
 *
 * @return the array of `{"x", "level"}` objects
 */
nlohmann::json burst_points_json(std::vector<measure::BurstPoint> const &points) {
  nlohmann::json out = nlohmann::json::array();
  for(auto const &point : points) {
    out.push_back(nlohmann::json{{"x", point.x}, {"level", point.level}});
  }
  return out;
}

// The fields of phase_noise, sem and spurious.
void transmitter_json(nlohmann::json &out, measure::MeasurementResult const &measurement) {
  auto const number = [](nlohmann::json &into, char const *key, std::optional<double> const &value) {
    if(value.has_value()) {
      into[key] = value.value();
    }
  };
  number(out, "fundamental_x", measurement.fundamental_x);
  number(out, "carrier", measurement.carrier);
  if(measurement.passed.has_value()) {
    out["passed"] = *measurement.passed;
  }
  if(measurement.id == "phase_noise") {
    auto &points = out["noise_points"] = nlohmann::json::array();
    for(auto const &point : measurement.noise_points) {
      nlohmann::json entry{{"offset", point.offset}, {"at_most", point.at_most}, {"reason", point.reason}};
      number(entry, "level", point.level);
      number(entry, "limit", point.limit);
      number(entry, "margin", point.margin);
      if(point.passed.has_value()) {
        entry["passed"] = *point.passed;
      }
      points.push_back(std::move(entry));
    }
    auto &curve = out["curve"] = nlohmann::json::array();
    for(auto const &point : measurement.curve) {
      curve.push_back({{"x", point.x}, {"y", point.y}});
    }
    number(out, "worst_margin", measurement.worst_margin);
    number(out, "worst_offset", measurement.worst_offset);
    number(out, "int_start", measurement.int_start);
    number(out, "int_stop", measurement.int_stop);
    number(out, "jitter_deg", measurement.jitter_deg);
    number(out, "jitter_s", measurement.jitter_s);
    out["jitter_at_most"] = measurement.jitter_at_most;
  } else if(measurement.id == "sem") {
    auto &segments = out["segments"] = nlohmann::json::array();
    for(auto const &segment : measurement.segments) {
      nlohmann::json entry{{"reason", segment.reason}};
      number(entry, "x", segment.x);
      number(entry, "level", segment.level);
      number(entry, "limit", segment.limit);
      number(entry, "margin", segment.margin);
      if(segment.passed.has_value()) {
        entry["passed"] = *segment.passed;
      }
      segments.push_back(std::move(entry));
    }
  } else {
    auto &spurs = out["spurs"] = nlohmann::json::array();
    for(auto const &spur : measurement.spurs) {
      spurs.push_back(
          {{"x", spur.x}, {"level", spur.level}, {"limit", spur.limit}, {"margin", spur.margin}, {"range", spur.range}, {"harmonic", spur.harmonic}});
    }
    if(measurement.found.has_value()) {
      out["found"] = *measurement.found;
    }
  }
}

/**
 * The JSON of one measurement result: the id, the headline value, the unit and the warnings beside the fields of the
 * result's kind.
 *
 * @param measurement the result
 *
 * @return the object
 */
nlohmann::json measurement_json(measure::MeasurementResult const &measurement) {
  nlohmann::json out{{"id", measurement.id}, {"unit", measurement.unit}, {"warnings", measurement.warnings}};
  if(measurement.value.has_value()) {
    out["value"] = measurement.value.value();
  }
  if(measurement.density.has_value()) {
    out["density"] = measurement.density.value();
  }
  auto const number = [&out](char const *key, std::optional<double> const &value) {
    if(value.has_value()) {
      out[key] = value.value();
    }
  };
  if(measurement.id == "phase_noise" || measurement.id == "sem" || measurement.id == "spurious") {
    transmitter_json(out, measurement);
  } else if(measurement.id == "aclr") {
    out["adjacent"] = aclr_adjacent_json(measurement);
  } else if(measurement.id == "obw") {
    number("lower", measurement.lower);
    number("upper", measurement.upper);
    number("centre", measurement.centre);
    number("offset", measurement.offset);
  } else if(measurement.id == "cnr") {
    number("carrier", measurement.carrier);
    number("noise", measurement.noise);
    number("cn0", measurement.cn0);
  } else if(measurement.id == "harmonics") {
    number("fundamental_x", measurement.fundamental_x);
    out["harmonics"] = harmonics_json(measurement);
    number("thd_percent", measurement.thd_percent);
    number("thd_db", measurement.thd_db);
  } else if(measurement.id == "toi") {
    number("tone1_x", measurement.tone1_x);
    number("tone1_power", measurement.tone1_power);
    number("tone2_x", measurement.tone2_x);
    number("tone2_power", measurement.tone2_power);
    toi_sides_json(out, measurement);
  } else if(measurement.id == "peak_table") {
    nlohmann::json peaks = nlohmann::json::array();
    for(auto const &peak : measurement.peaks) {
      peaks.push_back(nlohmann::json{{"x", peak.x}, {"y", peak.y}});
    }
    out["peaks"] = std::move(peaks);
  } else if(measurement.id == "burst") {
    number("off_level", measurement.off_level);
    number("threshold", measurement.threshold);
    number("rise_time", measurement.rise_time);
    number("fall_time", measurement.fall_time);
    number("width", measurement.width);
    number("period", measurement.period);
    number("frequency", measurement.frequency);
    number("duty_cycle", measurement.duty_cycle);
    nlohmann::json on_periods = nlohmann::json::array();
    for(auto const &period : measurement.on_periods) {
      on_periods.push_back(nlohmann::json{{"start", period.start}, {"end", period.end}});
    }
    out["on_periods"] = std::move(on_periods);
    out["rise_points"] = burst_points_json(measurement.rise_points);
    out["fall_points"] = burst_points_json(measurement.fall_points);
  } else if(measurement.id == "gate") {
    number("peak", measurement.peak);
    number("min", measurement.min);
  } else if(measurement.id == "am") {
    number("frequency", measurement.frequency);
    number("vmax", measurement.vmax);
    number("vmin", measurement.vmin);
  } else if(measurement.id == "cable_loss") {
    number("start_loss", measurement.start_loss);
    number("stop_loss", measurement.stop_loss);
    number("per_metre", measurement.per_metre);
  }
  return out;
}

/**
 * One group delay or unwrapped phase number as the protocol's JSON writes it, rounded to six significant digits so
 * the header's arrays stay small.
 *
 * @param value the number
 *
 * @return the JSON value
 */
nlohmann::json limited_json(double value) {
  if(!std::isfinite(value) || value == 0.0) {
    return json_number(value);
  }
  double const exponent = std::floor(std::log10(std::abs(value)));
  double const scale = std::pow(10.0, 5.0 - exponent);
  return json_number(std::round(value * scale) / scale);
}

/**
 * The JSON of one marker readout.
 *
 * @param readout the readout
 *
 * @return the object
 */
nlohmann::json readout_json(measure::Readout const &readout) {
  nlohmann::json out{
      {"id", readout.id}, {"channel", readout.channel}, {"found", readout.found}, {"unit", readout.unit}, {"warnings", readout.warnings}};
  if(!readout.trace.empty()) {
    out["trace"] = readout.trace;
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
  if(readout.left.has_value() && readout.right.has_value()) {
    out["bandwidth"] = readout.right.value() - readout.left.value();
  }
  return out;
}

/**
 * The `limits` field of the `measure` header: one entry per line with its verdict, worst margin and failing ranges.
 *
 * @param report the limit lines' result
 *
 * @return the field
 */
nlohmann::json limits_json(measure::LimitsReport const &report) {
  nlohmann::json lines = nlohmann::json::array();
  bool complete = true;
  for(auto const &line : report.lines) {
    complete = complete && line.evaluated;
    nlohmann::json entry{{"id", line.id}, {"name", line.name}, {"reason", line.reason}};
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

/**
 * The `ripple` field of the `measure` header: one entry per table with its verdict and its bands' results.
 *
 * @param report the ripple tables' result
 *
 * @return the field
 */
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

/**
 * The `time_domain` field of the `measure` header: the mode, the reason and warnings the transform carried, the time
 * grid, the distance grid per channel kind, one response array per complex channel id and the distance-to-fault list
 * per reflection channel, every number with six significant digits like `delay`.
 *
 * @param time_domain_result the time domain's result
 *
 * @return the object
 */
nlohmann::json time_domain_json(measure::TimeDomainResult const &time_domain_result) {
  nlohmann::json out{{"mode", time_domain_result.mode}, {"reason", time_domain_result.reason}, {"warnings", time_domain_result.warnings}};
  out["time"] = limited_array(time_domain_result.time);
  nlohmann::json distance = nlohmann::json::object();
  for(auto const &[kind, values] : time_domain_result.distance) {
    distance[kind] = limited_array(values);
  }
  out["distance"] = std::move(distance);
  nlohmann::json channels = nlohmann::json::object();
  for(auto const &[id, values] : time_domain_result.values) {
    channels[id] = limited_array(values);
  }
  out["channels"] = std::move(channels);
  nlohmann::json faults = nlohmann::json::object();
  for(auto const &[id, list] : time_domain_result.faults) {
    nlohmann::json entries = nlohmann::json::array();
    for(auto const &fault : list) {
      entries.push_back(nlohmann::json{{"distance", limited_json(fault.distance)}, {"level_db", limited_json(fault.level_db)}});
    }
    faults[id] = std::move(entries);
  }
  out["faults"] = std::move(faults);
  return out;
}

/**
 * The `limits`, `ripple`, `delay`, `unwrap` and `time_domain` fields of the `measure` header: the verdicts of the limit
 * lines and of the ripple tables, the group delay and the unwrapped phase of every complex channel, and the time
 * domain's result with its gate.
 *
 * @param result the processor's result
 *
 * @return the object with those fields, empty when the result carries none
 */
nlohmann::json vna_json(measure::Result const &result) {
  nlohmann::json out = nlohmann::json::object();
  if(result.limits.has_value()) {
    out["limits"] = limits_json(result.limits.value());
  }
  if(result.time_domain.has_value()) {
    out["time_domain"] = time_domain_json(result.time_domain.value());
    if(result.time_domain->gate.has_value()) {
      // The gate is on: the header carries its interval so the readout corner badges it and the time view draws it.
      out["time_gate"] = nlohmann::json{{"start", result.time_domain->gate->start}, {"stop", result.time_domain->gate->stop}};
    }
  }
  if(!result.delay.empty()) {
    // The group delay of every complex channel id, in seconds.
    nlohmann::json delay = nlohmann::json::object();
    for(auto const &[id, values] : result.delay) {
      delay[id] = limited_array(values);
    }
    out["delay"] = std::move(delay);
  }
  if(!result.unwrap.empty()) {
    // The unwrapped phase of every complex channel id, in degrees.
    nlohmann::json unwrap = nlohmann::json::object();
    for(auto const &[id, values] : result.unwrap) {
      unwrap[id] = limited_array(values);
    }
    out["unwrap"] = std::move(unwrap);
  }
  if(result.ripple.has_value()) {
    out["ripple"] = ripple_json(result.ripple.value());
  }
  return out;
}

} // namespace

/**
 * One channel's array of group delays or unwrapped phases as the protocol's JSON writes it, every number limited to
 * six significant digits.
 *
 * @param values the channel's numbers
 *
 * @return the JSON array
 */
nlohmann::json limited_array(std::vector<double> const &values) {
  nlohmann::json array = nlohmann::json::array();
  for(double const value : values) {
    array.push_back(limited_json(value));
  }
  return array;
}

/**
 * The correction's field of the `measure` header: `transducers` of a chain, `deembed` of the port extension and the
 * fixtures.
 *
 * @param settings the stream's settings
 * @param warnings the correction's warnings
 * @param measure the header's `measure` object
 */
void add_correction(measure::Settings const &settings, std::vector<std::string> const &warnings, nlohmann::json &measure) {
  if(!settings.extension.on && settings.fixtures.empty()) {
    measure["transducers"] = transducers_json(settings.transducers, warnings);
    return;
  }
  measure["deembed"] = nlohmann::json{{"warnings", warnings}};
}

/**
 * The header field `measure` of a processed frame: one entry per non-blank trace, the top-level fields mirroring the
 * lowest-numbered one, the device trace mode, the trace math and the marker readouts.
 *
 * @param result the processor's result
 *
 * @return {"measure": {...}}
 */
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
  if(!result.traces.empty()) {
    auto const &first = result.traces.front();
    body["trace_mode"] = mode_name(first.mode);
    body["average_count"] = first.average_count;
    body["count"] = first.count;
    body["sweeps"] = first.sweeps;
  }
  if(!result.device_trace_mode.empty()) {
    body["device_trace_mode"] = result.device_trace_mode;
  }
  if(result.measurement.has_value()) {
    body["measurement"] = measurement_json(result.measurement.value());
  }
  if(!result.memory_math.empty()) {
    body["memory_math"] = nlohmann::json{{"slot", result.memory_math}, {"reason", result.memory_math_reason}};
  }
  body.update(vna_json(result));
  return nlohmann::json{{"measure", std::move(body)}};
}

nlohmann::json measure_result_json(measure::Result const &result) {
  auto header = measure_header(result);
  // The correction's field is one of two: the transducer chain's or, with a port extension or a fixture, deembed.
  measure::Settings settings{};
  settings.transducers = {measure::TransducerSpec{}};
  add_correction(settings, result.correction_warnings, header["measure"]);
  settings.extension.on = true;
  add_correction(settings, result.correction_warnings, header["measure"]);
  return header;
}

nlohmann::json protocol_names() {
  nlohmann::json out;
  for(auto const &[name, mode] : trace_modes) {
    out["trace_modes"].push_back(name);
  }
  for(auto const &[name, kind] : marker_kinds) {
    out["marker_kinds"].push_back(name);
  }
  out["measurement_modes"] = measure::measurement_ids;
  out["demod_modes"] = measure::demod_ids;
  out["demod_results"] = measure::demod_result_ids;
  return out;
}

} // namespace rfbench::server
