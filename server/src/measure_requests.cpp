// Layer 2 in the server: measure.set and measure.reset keep one measure::Processor per client and stream, and the frame
// fan-out sends a client with settings its own processed frame.

#include <algorithm>
#include <array>
#include <charconv>
#include <complex>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "measure_json.hpp"
#include "server_internal.hpp"

namespace rfbench::server {
namespace {
bool s_parameter_stream(device::Schema const &schema, std::vector<device::Id> const &channels);

constexpr double default_excursion = 6;

/**
 * A whole text as a number.
 *
 * @param text the text
 * @param number where the value goes
 *
 * @return false for an empty text, trailing characters or a value out of the type's range
 */
template <typename Number> bool parse_number(std::string_view text, Number &number) {
  auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
  return error == std::errc{} && end == text.data() + text.size();
}
// The protocol's six traces, numbered 1 to last_trace.
constexpr std::int64_t last_trace = 6;
constexpr std::int64_t max_average_count = 10000;
// The largest value the protocol's uint32 count field carries.
constexpr std::int64_t max_count_field = 4294967295;

// The protocol names of the trace modes and marker kinds.
constexpr std::array<std::pair<std::string_view, measure::TraceMode>, 6> trace_modes{{
    {"clear_write", measure::TraceMode::clear_write},
    {"average", measure::TraceMode::average},
    {"max_hold", measure::TraceMode::max_hold},
    {"min_hold", measure::TraceMode::min_hold},
    {"view", measure::TraceMode::view},
    {"blank", measure::TraceMode::blank},
}};
// The four modes the legacy trace_mode field takes.
constexpr std::array<std::pair<std::string_view, measure::TraceMode>, 4> legacy_trace_modes{{
    {"clear_write", measure::TraceMode::clear_write},
    {"average", measure::TraceMode::average},
    {"max_hold", measure::TraceMode::max_hold},
    {"min_hold", measure::TraceMode::min_hold},
}};
constexpr std::array<std::pair<std::string_view, measure::MarkerKind>, 8> marker_kinds{{
    {"x", measure::MarkerKind::x},
    {"peak", measure::MarkerKind::peak},
    {"min", measure::MarkerKind::min},
    {"next_peak", measure::MarkerKind::next_peak},
    {"peak_left", measure::MarkerKind::peak_left},
    {"peak_right", measure::MarkerKind::peak_right},
    {"ndb", measure::MarkerKind::ndb},
    {"noise", measure::MarkerKind::noise},
}};
// The protocol names of the limit line kinds and interpolations, and the largest limit file.
constexpr std::array<std::pair<std::string_view, measure::LimitKind>, 2> limit_kinds{{
    {"upper", measure::LimitKind::upper},
    {"lower", measure::LimitKind::lower},
}};
constexpr std::array<std::pair<std::string_view, measure::LimitInterp>, 2> limit_interps{{
    {"lin", measure::LimitInterp::lin},
    {"log", measure::LimitInterp::log},
}};
constexpr std::size_t max_limit_file_bytes = 65536;
// A Touchstone file of the 2001 points a fixture holds, at up to 260 bytes a line.
constexpr std::size_t max_fixture_file_bytes = 524288;

/**
 * Looks a protocol name up in a table.
 *
 * @param table the names and their values
 * @param name the name
 *
 * @return the value, or nullopt for a name the table does not hold
 */
template <typename Value, std::size_t N>
std::optional<Value> lookup(std::array<std::pair<std::string_view, Value>, N> const &table, std::string_view name) {
  auto const found = std::ranges::find(table, name, &std::pair<std::string_view, Value>::first);
  return found == table.end() ? std::nullopt : std::optional<Value>{found->second};
}

/**
 * The name of a trace mode.
 *
 * @param mode the mode
 *
 * @return its protocol name
 */
std::string mode_name(measure::TraceMode mode) {
  // NOLINTNEXTLINE(readability-qualified-auto): an iterator, a class with MSVC
  auto const found = std::ranges::find(trace_modes, mode, &std::pair<std::string_view, measure::TraceMode>::second);
  return std::string{found == trace_modes.end() ? std::string_view{"clear_write"} : found->first};
}

/**
 * The name of a marker kind.
 *
 * @param kind the kind
 *
 * @return its protocol name
 */
std::string kind_name(measure::MarkerKind kind) {
  // NOLINTNEXTLINE(readability-qualified-auto): an iterator, a class with MSVC
  auto const found = std::ranges::find(marker_kinds, kind, &std::pair<std::string_view, measure::MarkerKind>::second);
  return std::string{found == marker_kinds.end() ? std::string_view{"peak"} : found->first};
}

// Where the keys of a measure.set are recorded; null unless the protocol's golden file is being built.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the golden test sets it around one call
thread_local std::set<std::string> *seen_keys = nullptr;

// One object of a measure.set request. Every parser reads through it, so that the golden file lists each key the server
// looks up and the web UI's test sees a new one.
struct Fields {
  nlohmann::json const &json; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members): a view for one call
  std::string_view scope;     // the path of the object in the request, "" at the top, else ending in a dot

  void record(char const *key) const {
    if(seen_keys != nullptr) {
      seen_keys->insert(std::string{scope} + key);
    }
  }
  [[nodiscard]] auto find(char const *key) const {
    record(key);
    return json.find(key);
  }
  [[nodiscard]] bool contains(char const *key) const {
    record(key);
    return json.contains(key);
  }
  [[nodiscard]] auto end() const { return json.end(); }
  [[nodiscard]] bool is_object() const { return json.is_object(); }
};

/**
 * Reads an optional string field.
 *
 * @param object the JSON object
 * @param key the field
 * @param out where the string goes; untouched when the field is absent
 *
 * @return false when the field is there but not a string
 */
bool read_string(Fields const &object, char const *key, std::string &out) {
  auto const found = object.find(key);
  if(found == object.end()) {
    return true;
  }
  if(!found->is_string()) {
    return false;
  }
  out = found->get<std::string>();
  return true;
}

/**
 * Reads an optional number field.
 *
 * @param object the JSON object
 * @param key the field
 * @param out where the number goes; untouched when the field is absent
 *
 * @return false when the field is there but not a number
 */
bool read_number(Fields const &object, char const *key, double &out) {
  auto const found = object.find(key);
  if(found == object.end()) {
    return true;
  }
  if(!found->is_number()) {
    return false;
  }
  out = found->get<double>();
  return true;
}

/**
 * Reads an optional boolean field.
 *
 * @param object the JSON object
 * @param key the field
 * @param out where the value goes; untouched when the field is absent
 *
 * @return false when the field is there but not a boolean
 */
bool read_bool(Fields const &object, char const *key, bool &out) {
  auto const found = object.find(key);
  if(found == object.end()) {
    return true;
  }
  if(!found->is_boolean()) {
    return false;
  }
  out = found->get<bool>();
  return true;
}

/**
 * One marker of measure.set.
 *
 * @param json the marker object
 * @param why the reason when it is refused
 *
 * @return the marker, or nullopt with why set
 */
std::optional<measure::MarkerSpec> parse_marker(Fields const &json, std::string &why) {
  measure::MarkerSpec marker;
  std::string kind;
  if(!json.is_object() || !read_string(json, "id", marker.id) || !read_string(json, "kind", kind) || !read_string(json, "channel", marker.channel) ||
     !read_string(json, "trace", marker.trace) || !read_string(json, "of", marker.of) || !read_string(json, "reference", marker.reference) ||
     !read_number(json, "x", marker.x) || !read_number(json, "db", marker.db) || !read_bool(json, "track", marker.track) ||
     !read_bool(json, "enabled", marker.enabled)) {
    why = "a marker must be an object with the marker fields";
    return std::nullopt;
  }
  auto const found = lookup(marker_kinds, kind);
  if(!found.has_value()) {
    why = "marker " + marker.id + ": kind is not x, peak, min, next_peak, peak_left, peak_right, ndb or noise";
    return std::nullopt;
  }
  marker.kind = found.value();
  if((marker.kind == measure::MarkerKind::x || marker.kind == measure::MarkerKind::noise) && !json.contains("x")) {
    why = "marker " + marker.id + ": an x or noise marker needs x";
    return std::nullopt;
  }
  if(auto const trace_no = json.find("trace_no"); trace_no != json.end()) {
    std::int64_t const number = trace_no->is_number_integer() ? trace_no->get<std::int64_t>() : 0;
    if(number < 1 || number > last_trace) {
      why = "marker " + marker.id + ": trace_no is not within 1-6";
      return std::nullopt;
    }
    marker.trace_no = static_cast<std::uint8_t>(number);
  }
  return marker;
}

/**
 * One limit line of a measure.set `limits` list or a limit file's JSON.
 *
 * @param json the line object
 * @param why the reason when it is refused
 *
 * @return the line, or nullopt with why set
 */
std::optional<measure::LimitSpec> parse_limit(Fields const &json, std::string &why) {
  measure::LimitSpec line;
  std::string kind;
  std::string interp = "lin";    // the absent field reads as its default
  std::string format = "logmag"; // the absent field reads as its default
  if(!json.is_object() || !read_string(json, "id", line.id) || !read_string(json, "kind", kind) || !read_string(json, "interp", interp) ||
     !read_string(json, "format", format) || !read_string(json, "name", line.name) || !read_string(json, "unit", line.unit) ||
     !read_string(json, "channel", line.channel) || !read_string(json, "reference", line.reference) || !read_bool(json, "relative", line.relative)) {
    why = "a limit must be an object with the limit fields";
    return std::nullopt;
  }
  auto const kind_found = lookup(limit_kinds, kind);
  if(!kind_found.has_value()) {
    why = "limit " + line.id + ": kind is not upper or lower";
    return std::nullopt;
  }
  line.kind = kind_found.value();
  auto const interp_found = lookup(limit_interps, interp);
  if(!interp_found.has_value()) {
    why = "limit " + line.id + ": interp is not lin or log";
    return std::nullopt;
  }
  line.interp = interp_found.value();
  auto const format_found = measure::s_format(format);
  if(!format_found.has_value()) {
    why = "limit " + line.id + ": format is not logmag, phase, delay, swr, mag, re, im or unwrap";
    return std::nullopt;
  }
  line.format = format_found.value();
  if(auto const points = json.find("points"); points != json.end()) {
    if(!points->is_array()) {
      why = "limit " + line.id + ": points are not {x, y} numbers";
      return std::nullopt;
    }
    for(auto const &point : *points) {
      double point_x = 0;
      double point_y = 0;
      Fields const nested{.json = point, .scope = "limits.points."};
      if(!nested.is_object() || !nested.contains("x") || !nested.contains("y") || !read_number(nested, "x", point_x) ||
         !read_number(nested, "y", point_y)) {
        why = "limit " + line.id + ": points are not {x, y} numbers";
        return std::nullopt;
      }
      line.points.push_back(measure::LimitPoint{.x = point_x, .y = point_y});
    }
  }
  if(auto const trace_no = json.find("trace_no"); trace_no != json.end()) {
    std::int64_t const number = trace_no->is_number_integer() ? trace_no->get<std::int64_t>() : 0;
    if(number < 1 || number > last_trace) {
      why = "limit " + line.id + ": trace_no is not within 1-6";
      return std::nullopt;
    }
    line.trace_no = static_cast<std::uint8_t>(number);
  }
  return line;
}

/**
 * The non-blank rows of a CSV file text, without the trailing carriage returns.
 *
 * @param text the file
 *
 * @return the rows
 */
std::vector<std::string> csv_rows(std::string const &text) {
  std::vector<std::string> rows;
  std::istringstream stream{text};
  std::string row;
  while(std::getline(stream, row)) {
    if(!row.empty() && row.back() == '\r') {
      row.pop_back();
    }
    if(std::ranges::all_of(row, [](char character) { return character == ' ' || character == '\t'; })) {
      continue; // blank rows carry nothing
    }
    rows.push_back(row);
  }
  return rows;
}

/**
 * One CSV limit line: a `#` header row with the unit and the interpolation, the `x,y` row and one `x,y` row per point.
 *
 * @param text the file
 * @param why the reason when it is refused
 *
 * @return the line without an id, or nullopt with why set
 */
std::optional<measure::LimitSpec> parse_limit_csv(std::string const &text, std::string &why) {
  measure::LimitSpec line;
  std::vector<std::string> const rows = csv_rows(text);
  if(rows.empty() || !rows.front().starts_with("#")) {
    why = "the CSV needs a header row";
    return std::nullopt;
  }
  std::string kind = "upper";
  std::string interp;
  std::string format = "logmag";
  {
    // The header's tokens are space-separated `key=value` pairs.
    std::istringstream header{std::string{std::string_view{rows.front()}.substr(1)}};
    std::string token;
    while(header >> token) {
      auto const separator = token.find('=');
      if(separator == std::string::npos) {
        continue;
      }
      auto const key = token.substr(0, separator);
      auto const value = token.substr(separator + 1);
      if(key == "unit") {
        line.unit = value;
      } else if(key == "interp") {
        interp = value;
      } else if(key == "kind") {
        kind = value;
      } else if(key == "format") {
        format = value;
      }
    }
  }
  if(line.unit.empty() || interp.empty()) {
    why = "the CSV needs a header row";
    return std::nullopt;
  }
  auto const interp_found = lookup(limit_interps, interp);
  if(!interp_found.has_value()) {
    why = "the CSV header's interp is not lin or log";
    return std::nullopt;
  }
  line.interp = interp_found.value();
  auto const kind_found = lookup(limit_kinds, kind);
  if(!kind_found.has_value()) {
    why = "the CSV header's kind is not upper or lower";
    return std::nullopt;
  }
  line.kind = kind_found.value();
  auto const format_found = measure::s_format(format);
  if(!format_found.has_value()) {
    why = "the CSV header's format is not logmag, phase, delay, swr, mag, re, im or unwrap";
    return std::nullopt;
  }
  line.format = format_found.value();
  if(rows.size() < 2 || rows[1] != "x,y") {
    why = "the CSV row is not x,y";
    return std::nullopt;
  }
  for(auto it = rows.begin() + 2; it != rows.end(); ++it) {
    auto const comma = it->find(',');
    if(comma == std::string::npos) {
      why = "the CSV row is not x,y";
      return std::nullopt;
    }
    double point_x = 0;
    double point_y = 0;
    auto const x_text = std::string_view{*it}.substr(0, comma);
    auto const y_text = std::string_view{*it}.substr(comma + 1);
    if(!parse_number(x_text, point_x) || !parse_number(y_text, point_y)) {
      why = "the CSV row is not x,y";
      return std::nullopt;
    }
    line.points.push_back(measure::LimitPoint{.x = point_x, .y = point_y});
  }
  return line;
}

/**
 * Gives every imported spec that carries no id the lowest free one among the stream's specs and the other imported
 * ones.
 *
 * @param imported the imported specs, given their ids in place
 * @param existing the stream's specs the ids must stay free of
 * @param prefix the id prefix: "L" for lines, "R" for ripple tables
 */
template <typename Spec> void fill_free_ids(std::vector<Spec> &imported, std::vector<Spec> const &existing, std::string const &prefix) {
  auto const used = [&existing, &imported](std::string const &id) {
    return std::ranges::any_of(existing, [&id](Spec const &spec) { return spec.id == id; }) ||
           std::ranges::any_of(imported, [&id](Spec const &spec) { return spec.id == id; });
  };
  for(auto &spec : imported) {
    if(!spec.id.empty()) {
      continue;
    }
    for(std::size_t number = 1;; ++number) {
      std::string const id = prefix + std::to_string(number);
      if(!used(id)) {
        spec.id = id;
        break;
      }
    }
  }
}

/**
 * The lines of a limit file, JSON or CSV by its first non-blank byte; a line without an id takes the lowest free
 * one among the stream's lines and the imported ones.
 *
 * @param text the file
 * @param existing the stream's lines, for the free ids
 * @param why the reason when the file is refused
 *
 * @return the imported lines, or nullopt with why set
 */
std::optional<std::vector<measure::LimitSpec>> parse_limit_file(std::string const &text, std::vector<measure::LimitSpec> const &existing,
                                                                std::string &why) {
  std::vector<measure::LimitSpec> imported;
  std::size_t first = 0;
  while(first < text.size() && (text[first] == ' ' || text[first] == '\t' || text[first] == '\n' || text[first] == '\r')) {
    ++first;
  }
  if(first < text.size() && (text[first] == '{' || text[first] == '[')) {
    auto const json = nlohmann::json::parse(text, nullptr, false);
    if(json.is_discarded()) {
      why = "the file is not JSON";
      return std::nullopt;
    }
    if(json.is_object()) {
      auto line = parse_limit({.json = json, .scope = "limits."}, why);
      if(!line.has_value()) {
        return std::nullopt;
      }
      imported.push_back(std::move(line.value()));
    } else if(json.is_array()) {
      for(auto const &entry : json) {
        auto line = parse_limit({.json = entry, .scope = "limits."}, why);
        if(!line.has_value()) {
          return std::nullopt;
        }
        imported.push_back(std::move(line.value()));
      }
    }
  } else {
    auto line = parse_limit_csv(text, why);
    if(!line.has_value()) {
      return std::nullopt;
    }
    imported.push_back(std::move(line.value()));
  }
  fill_free_ids(imported, existing, "L");
  return imported;
}

/**
 * One ripple table of a measure.set `ripple` list or a ripple file's JSON.
 *
 * @param json the table object
 * @param why the reason when it is refused
 *
 * @return the table, or nullopt with why set
 */
std::optional<measure::RippleTableSpec> parse_ripple(Fields const &json, std::string &why) {
  measure::RippleTableSpec table;
  std::string format = "logmag"; // the absent field reads as its default
  if(!json.is_object() || !read_string(json, "id", table.id) || !read_string(json, "name", table.name) || !read_string(json, "format", format)) {
    why = "a ripple table must be an object with the ripple table fields";
    return std::nullopt;
  }
  auto const format_found = measure::s_format(format);
  if(!format_found.has_value()) {
    why = "ripple " + table.id + ": format is not logmag, phase, delay, swr, mag, re, im or unwrap";
    return std::nullopt;
  }
  table.format = format_found.value();
  if(auto const trace_no = json.find("trace_no"); trace_no != json.end()) {
    std::int64_t const number = trace_no->is_number_integer() ? trace_no->get<std::int64_t>() : 0;
    if(number < 1 || number > last_trace) {
      why = "ripple " + table.id + ": trace_no is not within 1-6";
      return std::nullopt;
    }
    table.trace_no = static_cast<std::uint8_t>(number);
  }
  if(auto const bands = json.find("bands"); bands != json.end()) {
    if(!bands->is_array()) {
      why = "ripple " + table.id + ": bands are not {f1, f2, max} numbers";
      return std::nullopt;
    }
    for(auto const &band : *bands) {
      double band_from = 0;
      double band_to = 0;
      double max = 0;
      Fields const nested{.json = band, .scope = "ripple.bands."};
      if(!nested.is_object() || !nested.contains("f1") || !nested.contains("f2") || !nested.contains("max") ||
         !read_number(nested, "f1", band_from) || !read_number(nested, "f2", band_to) || !read_number(nested, "max", max)) {
        why = "ripple " + table.id + ": bands are not {f1, f2, max} numbers";
        return std::nullopt;
      }
      table.bands.push_back(measure::RippleBandSpec{.f1 = band_from, .f2 = band_to, .max = max});
    }
  }
  return table;
}

/**
 * One CSV ripple table: a `#` header row with the trace and the format, the `f1,f2,max` row and one row per band.
 *
 * @param text the file
 * @param why the reason when it is refused
 *
 * @return the table without an id, or nullopt with why set
 */
std::optional<measure::RippleTableSpec> parse_ripple_csv(std::string const &text, std::string &why) {
  measure::RippleTableSpec table;
  std::vector<std::string> const rows = csv_rows(text);
  if(rows.empty() || !rows.front().starts_with("#")) {
    why = "the CSV needs a header row";
    return std::nullopt;
  }
  std::string format = "logmag";
  bool has_trace = false;
  {
    // The header's tokens are space-separated `key=value` pairs.
    std::istringstream header{std::string{std::string_view{rows.front()}.substr(1)}};
    std::string token;
    while(header >> token) {
      auto const separator = token.find('=');
      if(separator == std::string::npos) {
        continue;
      }
      auto const key = token.substr(0, separator);
      auto const value = token.substr(separator + 1);
      if(key == "trace") {
        std::int64_t number = 0;
        if(!parse_number(value, number) || number < 1 || number > last_trace) {
          why = "the CSV header's trace is not within 1-6";
          return std::nullopt;
        }
        table.trace_no = static_cast<std::uint8_t>(number);
        has_trace = true;
      } else if(key == "format") {
        format = value;
      }
    }
  }
  if(!has_trace) {
    why = "the CSV needs a header row";
    return std::nullopt;
  }
  auto const format_found = measure::s_format(format);
  if(!format_found.has_value()) {
    why = "the CSV header's format is not logmag, phase, delay, swr, mag, re, im or unwrap";
    return std::nullopt;
  }
  table.format = format_found.value();
  if(rows.size() < 2 || rows[1] != "f1,f2,max") {
    why = "the CSV row is not f1,f2,max";
    return std::nullopt;
  }
  for(auto it = rows.begin() + 2; it != rows.end(); ++it) {
    auto const comma = it->find(',');
    auto const second = comma == std::string::npos ? std::string::npos : it->find(',', comma + 1);
    if(comma == std::string::npos || second == std::string::npos) {
      why = "the CSV row is not f1,f2,max";
      return std::nullopt;
    }
    double band_from = 0;
    double band_to = 0;
    double max = 0;
    auto const first_text = std::string_view{*it}.substr(0, comma);
    auto const middle_text = std::string_view{*it}.substr(comma + 1, second - comma - 1);
    auto const last_text = std::string_view{*it}.substr(second + 1);
    if(!parse_number(first_text, band_from) || !parse_number(middle_text, band_to) || !parse_number(last_text, max)) {
      why = "the CSV row is not f1,f2,max";
      return std::nullopt;
    }
    table.bands.push_back(measure::RippleBandSpec{.f1 = band_from, .f2 = band_to, .max = max});
  }
  return table;
}

/**
 * The tables of a ripple file, JSON or CSV by its first non-blank byte; a table without an id takes the lowest free
 * one among the stream's tables and the imported ones.
 *
 * @param text the file
 * @param existing the stream's tables, for the free ids
 * @param why the reason when the file is refused
 *
 * @return the imported tables, or nullopt with why set
 */
std::optional<std::vector<measure::RippleTableSpec>> parse_ripple_file(std::string const &text, std::vector<measure::RippleTableSpec> const &existing,
                                                                       std::string &why) {
  std::vector<measure::RippleTableSpec> imported;
  std::size_t first = 0;
  while(first < text.size() && (text[first] == ' ' || text[first] == '\t' || text[first] == '\n' || text[first] == '\r')) {
    ++first;
  }
  if(first < text.size() && (text[first] == '{' || text[first] == '[')) {
    auto const json = nlohmann::json::parse(text, nullptr, false);
    if(json.is_discarded()) {
      why = "the file is not JSON";
      return std::nullopt;
    }
    if(json.is_object()) {
      auto table = parse_ripple({.json = json, .scope = "ripple."}, why);
      if(!table.has_value()) {
        return std::nullopt;
      }
      imported.push_back(std::move(table.value()));
    } else if(json.is_array()) {
      for(auto const &entry : json) {
        auto table = parse_ripple({.json = entry, .scope = "ripple."}, why);
        if(!table.has_value()) {
          return std::nullopt;
        }
        imported.push_back(std::move(table.value()));
      }
    }
  } else {
    auto table = parse_ripple_csv(text, why);
    if(!table.has_value()) {
      return std::nullopt;
    }
    imported.push_back(std::move(table.value()));
  }
  fill_free_ids(imported, existing, "R");
  return imported;
}

constexpr std::array<std::pair<std::string_view, measure::TransducerKind>, 3> transducer_kinds{{
    {"loss", measure::TransducerKind::loss},
    {"gain", measure::TransducerKind::gain},
    {"antenna", measure::TransducerKind::antenna},
}};

/**
 * The protocol name of a transducer kind.
 *
 * @param kind the kind
 *
 * @return the name
 */
std::string kind_name(measure::TransducerKind kind) {
  for(auto const &[name, value] : transducer_kinds) {
    if(value == kind) {
      return std::string{name};
    }
  }
  return {};
}

/**
 * One transducer factor of a measure.set `transducers` list or a factor file's JSON.
 *
 * @param json the factor object
 * @param why the reason when it is refused
 *
 * @return the factor, or nullopt with why set
 */
std::optional<measure::TransducerSpec> parse_transducer(Fields const &json, std::string &why) {
  measure::TransducerSpec factor;
  std::string kind;
  if(!json.is_object() || !read_string(json, "name", factor.name) || !read_string(json, "kind", kind) ||
     !read_bool(json, "enabled", factor.enabled)) {
    why = "a transducer must be an object with the transducer fields";
    return std::nullopt;
  }
  auto const kind_found = lookup(transducer_kinds, kind);
  if(!kind_found.has_value()) {
    why = "transducer " + factor.name + ": kind is not loss, gain or antenna";
    return std::nullopt;
  }
  factor.kind = kind_found.value();
  if(auto const points = json.find("points"); points != json.end()) {
    if(!points->is_array()) {
      why = "transducer " + factor.name + ": points are not [Hz, dB] pairs";
      return std::nullopt;
    }
    for(auto const &point : *points) {
      if(!point.is_array() || point.size() != 2 || !point[0].is_number() || !point[1].is_number()) {
        why = "transducer " + factor.name + ": points are not [Hz, dB] pairs";
        return std::nullopt;
      }
      factor.points.push_back(measure::TransducerPoint{.f = point[0].get<double>(), .db = point[1].get<double>()});
    }
  }
  return factor;
}

/**
 * The JSON of one transducer factor: its `measure.set` fields, as the import answer and the JSON export carry them.
 *
 * @param factor the factor
 *
 * @return the object
 */
nlohmann::json transducer_answer_json(measure::TransducerSpec const &factor) {
  nlohmann::json points = nlohmann::json::array();
  for(auto const &point : factor.points) {
    points.push_back(nlohmann::json{point.f, point.db});
  }
  return nlohmann::json{{"name", factor.name}, {"enabled", factor.enabled}, {"kind", kind_name(factor.kind)}, {"points", std::move(points)}};
}

/**
 * The CSV of one transducer factor: a `# kind=<kind> name=<name>` row, the `f,db` row and one row per point.
 *
 * @param factor the factor
 *
 * @return the file text
 */
std::string transducer_csv(measure::TransducerSpec const &factor) {
  std::string out = "# kind=" + kind_name(factor.kind) + " name=" + factor.name + "\nf,db\n";
  for(auto const &point : factor.points) {
    out += std::format("{},{}\n", point.f, point.db);
  }
  return out;
}

/**
 * One CSV transducer factor; the header's `name=` takes the rest of its row.
 *
 * @param text the file
 * @param why the reason when it is refused
 *
 * @return the factor, or nullopt with why set
 */
std::optional<measure::TransducerSpec> parse_transducer_csv(std::string const &text, std::string &why) {
  measure::TransducerSpec factor;
  std::vector<std::string> const rows = csv_rows(text);
  if(rows.empty() || !rows.front().starts_with("#")) {
    why = "the CSV needs a header row";
    return std::nullopt;
  }
  std::string header = rows.front().substr(1);
  constexpr std::string_view name_key = "name=";
  if(auto const found = header.find(name_key); found != std::string::npos) {
    factor.name = header.substr(found + name_key.size());
    header.resize(found);
  }
  std::string kind;
  std::istringstream tokens{header};
  for(std::string token; tokens >> token;) {
    if(constexpr std::string_view kind_key = "kind="; token.starts_with(kind_key)) {
      kind = token.substr(kind_key.size());
    }
  }
  auto const kind_found = lookup(transducer_kinds, kind);
  if(!kind_found.has_value()) {
    why = "the CSV header's kind is not loss, gain or antenna";
    return std::nullopt;
  }
  factor.kind = kind_found.value();
  if(rows.size() < 2 || rows[1] != "f,db") {
    why = "the CSV row is not f,db";
    return std::nullopt;
  }
  for(auto it = rows.begin() + 2; it != rows.end(); ++it) {
    auto const comma = it->find(',');
    measure::TransducerPoint point;
    std::string_view const row{*it};
    if(comma == std::string::npos || !parse_number(row.substr(0, comma), point.f) || !parse_number(row.substr(comma + 1), point.db)) {
      why = "the CSV row is not f,db";
      return std::nullopt;
    }
    factor.points.push_back(point);
  }
  return factor;
}

/**
 * The factors of a transducer file, JSON or CSV by its first non-blank byte; a factor without a name takes the lowest
 * free `T<n>`.
 *
 * @param text the file
 * @param existing the stream's factors, for the free names
 * @param why the reason when the file is refused
 *
 * @return the imported factors, or nullopt with why set
 */
std::optional<std::vector<measure::TransducerSpec>> parse_transducer_file(std::string const &text,
                                                                          std::vector<measure::TransducerSpec> const &existing, std::string &why) {
  std::vector<measure::TransducerSpec> imported;
  auto const first = text.find_first_not_of(" \t\r\n");
  if(first != std::string::npos && (text[first] == '{' || text[first] == '[')) {
    auto const json = nlohmann::json::parse(text, nullptr, false);
    if(json.is_discarded()) {
      why = "the file is not JSON";
      return std::nullopt;
    }
    for(auto const &entry : json.is_array() ? json : nlohmann::json::array({json})) {
      auto factor = parse_transducer({.json = entry, .scope = "transducers."}, why);
      if(!factor.has_value()) {
        return std::nullopt;
      }
      imported.push_back(std::move(factor.value()));
    }
  } else {
    auto factor = parse_transducer_csv(text, why);
    if(!factor.has_value()) {
      return std::nullopt;
    }
    imported.push_back(std::move(factor.value()));
  }
  auto const used = [&existing, &imported](std::string const &name) {
    return std::ranges::contains(existing, name, &measure::TransducerSpec::name) ||
           std::ranges::contains(imported, name, &measure::TransducerSpec::name);
  };
  for(auto &factor : imported) {
    for(std::size_t number = 1; factor.name.empty(); ++number) {
      if(!used("T" + std::to_string(number))) {
        factor.name = "T" + std::to_string(number);
      }
    }
  }
  return imported;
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
 * The settings' port extension: `{"on", "ports": [port 1, port 2]}`, each port's fields defaulting to none.
 *
 * @param json the field
 * @param why the reason when it is refused
 *
 * @return the extension, or nullopt with why set
 */
std::optional<measure::ExtensionSpec> parse_extension(Fields const &json, std::string &why) {
  measure::ExtensionSpec extension;
  why = "port_extension is not {on, ports: [port 1, port 2]} with numbers";
  if(!json.is_object() || !read_bool(json, "on", extension.on)) {
    return std::nullopt;
  }
  if(auto const ports = json.find("ports"); ports != json.end()) {
    if(!ports->is_array() || ports->size() != extension.ports.size()) {
      return std::nullopt;
    }
    for(auto [index, port] : enumerate(extension.ports)) {
      auto const &entry = (*ports)[static_cast<std::size_t>(index)];
      Fields const nested{.json = entry, .scope = "port_extension.ports."};
      if(!nested.is_object() || !read_number(nested, "delay", port.delay) || !read_number(nested, "loss", port.loss) ||
         !read_number(nested, "loss_hz", port.loss_hz) || !read_number(nested, "dc_loss", port.dc_loss)) {
        return std::nullopt;
      }
    }
  }
  why.clear();
  return extension;
}

/**
 * One fixture of a measure.set `fixtures` list.
 *
 * @param json the entry
 * @param why the reason when it is refused
 *
 * @return the fixture, or nullopt with why set
 */
std::optional<measure::FixtureSpec> parse_fixture(Fields const &json, std::string &why) {
  measure::FixtureSpec fixture;
  std::string mode = "deembed";
  double port = 1;
  double vna_side = 1;
  why = "a fixture must be an object with the fixture fields";
  if(!json.is_object() || !read_string(json, "name", fixture.name) || !read_string(json, "mode", mode) || !read_number(json, "port", port) ||
     !read_number(json, "vna_side", vna_side) || !read_bool(json, "enabled", fixture.enabled) || (mode != "deembed" && mode != "embed") ||
     (port != 1 && port != 2) || (vna_side != 1 && vna_side != 2)) {
    return std::nullopt;
  }
  fixture.mode = mode == "embed" ? measure::FixtureMode::embed : measure::FixtureMode::deembed;
  fixture.port = static_cast<std::uint8_t>(port);
  fixture.vna_side = static_cast<std::uint8_t>(vna_side);
  why = "fixture " + fixture.name + ": points are not [Hz, 8 numbers] rows";
  auto const points = json.find("points");
  if(points == json.end() || !points->is_array()) {
    return std::nullopt;
  }
  // The frequency and four complex values.
  constexpr std::size_t row_numbers = 9;
  for(auto const &row : *points) {
    if(!row.is_array() || row.size() != row_numbers || !std::ranges::all_of(row, [](nlohmann::json const &cell) { return cell.is_number(); })) {
      return std::nullopt;
    }
    measure::FixturePoint point{.f = row[0].get<double>()};
    for(auto [index, value] : enumerate(point.s)) {
      auto const first = 1 + (2 * static_cast<std::size_t>(index));
      value = {row[first].get<double>(), row[first + 1].get<double>()};
    }
    fixture.points.push_back(point);
  }
  why.clear();
  return fixture;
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
 * The JSON of one ripple table: its `measure.set` fields, as the `measure.ripple.import` answer and the JSON export
 * carry it.
 *
 * @param table the table
 *
 * @return the object
 */
nlohmann::json ripple_answer_json(measure::RippleTableSpec const &table) {
  nlohmann::json bands = nlohmann::json::array();
  for(auto const &band : table.bands) {
    bands.push_back(nlohmann::json{{"f1", band.f1}, {"f2", band.f2}, {"max", band.max}});
  }
  nlohmann::json out{{"id", table.id}, {"trace_no", table.trace_no}, {"bands", std::move(bands)}};
  if(!table.name.empty()) {
    out["name"] = table.name;
  }
  if(table.format != measure::SFormat::logmag) {
    out["format"] = measure::s_format_name(table.format);
  }
  return out;
}

/**
 * The CSV export of one ripple table.
 *
 * @param table the table
 *
 * @return the file text
 */
std::string ripple_csv(measure::RippleTableSpec const &table) {
  std::string out = std::format("# trace={}", table.trace_no);
  if(table.format != measure::SFormat::logmag) {
    out += std::format(" format={}", measure::s_format_name(table.format));
  }
  out += "\nf1,f2,max\n";
  for(auto const &band : table.bands) {
    out += std::format("{},{},{}\n", band.f1, band.f2, band.max);
  }
  return out;
}

/**
 * The JSON of one limit line: its `measure.set` fields, as the `measure.limit.import` answer and the JSON export
 * carry it.
 *
 * @param line the line
 *
 * @return the object
 */
nlohmann::json limit_answer_json(measure::LimitSpec const &line) {
  nlohmann::json points = nlohmann::json::array();
  for(auto const &point : line.points) {
    points.push_back(nlohmann::json{{"x", point.x}, {"y", point.y}});
  }
  nlohmann::json out{{"id", line.id},
                     {"kind", line.kind == measure::LimitKind::upper ? "upper" : "lower"},
                     {"points", std::move(points)},
                     {"interp", line.interp == measure::LimitInterp::lin ? "lin" : "log"},
                     {"unit", line.unit}};
  if(line.format != measure::SFormat::logmag) {
    out["format"] = measure::s_format_name(line.format);
  }
  if(!line.name.empty()) {
    out["name"] = line.name;
  }
  if(!line.channel.empty()) {
    out["channel"] = line.channel;
  }
  if(line.trace_no != 1) {
    out["trace_no"] = line.trace_no;
  }
  if(line.relative) {
    out["relative"] = true;
    out["reference"] = line.reference;
  }
  return out;
}

/**
 * The CSV export of one limit line.
 *
 * @param line the line
 *
 * @return the file text
 */
std::string limit_csv(measure::LimitSpec const &line) {
  std::string out = std::format("# unit={} interp={} kind={}", line.unit, line.interp == measure::LimitInterp::lin ? "lin" : "log",
                                line.kind == measure::LimitKind::upper ? "upper" : "lower");
  if(line.format != measure::SFormat::logmag) {
    out += std::format(" format={}", measure::s_format_name(line.format));
  }
  out += "\nx,y\n";
  for(auto const &point : line.points) {
    out += std::format("{},{}\n", point.x, point.y);
  }
  return out;
}

/**
 * One entry of a measure.set `traces` list.
 *
 * @param json the entry object
 * @param why the reason when it is refused
 *
 * @return the trace, or nullopt with why set
 */
std::optional<measure::TraceSpec> parse_trace(Fields const &json, std::uint32_t number, std::string &why) {
  measure::TraceSpec spec;
  std::string const prefix = "trace " + std::to_string(number);
  if(auto const source = json.find("source"); source != json.end()) {
    if(!source->is_string()) {
      why = prefix + ": source is not a channel of the stream";
      return std::nullopt;
    }
    spec.source = source->get<std::string>();
  }
  if(auto const mode = json.find("mode"); mode != json.end()) {
    auto const found = mode->is_string() ? lookup(trace_modes, mode->get<std::string>()) : std::nullopt;
    if(!found.has_value()) {
      why = prefix + ": mode is not clear_write, average, max_hold, min_hold, view or blank";
      return std::nullopt;
    }
    spec.mode = found.value();
  }
  if(auto const count = json.find("count"); count != json.end()) {
    std::int64_t const value = count->is_number_integer() ? count->get<std::int64_t>() : -1;
    if(value < 0 || value > max_count_field) {
      why = prefix + ": count is not within 2-10000";
      return std::nullopt;
    }
    spec.count = static_cast<std::uint32_t>(value);
  }
  if(!read_string(json, "math", spec.math)) {
    why = prefix + ": math is not none, T1–T6, +T1–+T6 or MEM1–MEM4";
    return std::nullopt;
  }
  return spec;
}

/**
 * One measurement of measure.set: the id and the fields of its kind; a field that is no number reads as the whole
 * measurement being no measurement, the value rules are the check's.
 *
 * @param json the measurement object
 * @param why the reason when it is refused
 *
 * @return the measurement, or nullopt with why set
 */
// NOLINTNEXTLINE(readability-function-cognitive-complexity): one parser per field keeps every refusal naming its field
std::optional<measure::MeasurementSpec> parse_measurement(Fields const &json, std::string &why) {
  measure::MeasurementSpec spec;
  constexpr std::string_view no_measurement =
      "measurement is not channel_power, aclr, obw, cnr, harmonics, toi, peak_table, burst, gate, am or cable_loss";
  if(!json.is_object() || !read_string(json, "id", spec.id) || !read_string(json, "mode", spec.mode) || !read_number(json, "start", spec.start) ||
     !read_number(json, "stop", spec.stop) || !read_number(json, "percent", spec.percent) || !read_number(json, "db_down", spec.db_down) ||
     !read_number(json, "db", spec.db) || !read_number(json, "noise_offset", spec.noise_offset) ||
     !read_number(json, "noise_bandwidth", spec.noise_bandwidth) || !read_number(json, "window", spec.window)) {
    why = no_measurement;
    return std::nullopt;
  }
  // The optional numbers read as absent when the field is absent or null.
  auto const optional_number = [&json](char const *key, std::optional<double> &out) {
    auto const found = json.find(key);
    if(found == json.end() || found->is_null()) {
      return true;
    }
    if(!found->is_number()) {
      return false;
    }
    out = found->get<double>();
    return true;
  };
  if(!optional_number("gate_start", spec.gate_start) || !optional_number("gate_stop", spec.gate_stop) ||
     !optional_number("fundamental", spec.fundamental) || !optional_number("tone1", spec.tone1) || !optional_number("tone2", spec.tone2) ||
     !optional_number("threshold", spec.threshold) || !optional_number("length", spec.length)) {
    why = no_measurement;
    return std::nullopt;
  }
  if(auto const count = json.find("count"); count != json.end()) {
    std::int64_t const value = count->is_number_integer() ? count->get<std::int64_t>() : -1;
    if(value < 2 || value > 10) {
      why = "measurement: count is not within 2-10";
      return std::nullopt;
    }
    spec.count = static_cast<std::uint32_t>(value);
  }
  if(auto const peaks = json.find("peaks"); peaks != json.end()) {
    std::int64_t const value = peaks->is_number_integer() ? peaks->get<std::int64_t>() : -1;
    if(value < 1 || value > 100) {
      why = "measurement: peaks is not within 1-100";
      return std::nullopt;
    }
    spec.peaks = static_cast<std::uint32_t>(value);
  }
  if(auto const adjacent = json.find("adjacent"); adjacent != json.end()) {
    if(!adjacent->is_array()) {
      why = "measurement: adjacent is not an array";
      return std::nullopt;
    }
    for(auto const &entry : *adjacent) {
      double offset = 0;
      double bandwidth = 0;
      Fields const nested{.json = entry, .scope = "measurement.adjacent."};
      if(!nested.is_object() || !read_number(nested, "offset", offset) || !read_number(nested, "bandwidth", bandwidth)) {
        why = "measurement: an adjacent channel is not {offset, bandwidth} numbers";
        return std::nullopt;
      }
      spec.adjacent.push_back(measure::AclrBandSpec{.offset = offset, .bandwidth = bandwidth});
    }
  }
  return spec;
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
  if(measurement.id == "aclr") {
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
 * The device's last frame's x range (first, last), for the span rules of the delay aperture and the ripple bands;
 * nullopt when the device has no frame of the stream yet.
 *
 * @param last_frames the device's last frame per stream
 * @param stream_id the stream's id
 *
 * @return the x range, or nullopt
 */
std::optional<std::pair<double, double>> last_window(std::map<device::Id, std::shared_ptr<device::Frame const>> const &last_frames,
                                                     device::Id const &stream_id) {
  auto const last = last_frames.find(stream_id);
  if(last == last_frames.end() || last->second == nullptr) {
    return std::nullopt;
  }
  device::Frame const &frame = *last->second;
  if(auto const *points = std::get_if<std::vector<double>>(&frame.x.points); points != nullptr) {
    if(points->empty()) {
      return std::nullopt;
    }
    return std::pair{points->front(), points->back()};
  }
  auto const &grid = std::get<device::Grid>(frame.x.points);
  return std::pair{grid.start, grid.stop};
}

// The `spectrum` object of a measure.set on a computed spectrum stream; every field has a default.
std::optional<measure::SpectrumSpec> parse_spectrum(Fields const &json, std::string &why) {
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
    why = "spectrum is not an object";
    return std::nullopt;
  }
  measure::SpectrumSpec spec;
  if(!read_number(json, "rbw", spec.rbw) || !(spec.rbw >= 0)) {
    why = "spectrum.rbw is not a number of at least 0";
    return std::nullopt;
  }
  std::string window = "blackman_harris";
  std::string detector = "average";
  std::optional<measure::SpectrumWindow> found_window;
  if(read_string(json, "window", window)) {
    found_window = lookup(window_names, window);
  }
  if(!found_window.has_value()) {
    why = "spectrum.window is not rectangle, hann, blackman_harris or flat_top";
    return std::nullopt;
  }
  std::optional<measure::SpectrumDetector> found_detector;
  if(read_string(json, "detector", detector)) {
    found_detector = lookup(detector_names, detector);
  }
  if(!found_detector.has_value()) {
    why = "spectrum.detector is not average or peak";
    return std::nullopt;
  }
  spec.window = *found_window;
  spec.detector = *found_detector;
  return spec;
}

// The `iq_view` object of a measure.set on a computed IQ view stream; every field has a default.
std::optional<measure::IqViewSpec> parse_iq_view(Fields const &json, std::string &why) {
  if(!json.is_object()) {
    why = "iq_view is not an object";
    return std::nullopt;
  }
  measure::IqViewSpec spec;
  if(!read_number(json, "span", spec.span) || !(spec.span >= 0)) {
    why = "iq_view.span is not a number of at least 0";
    return std::nullopt;
  }
  if(!read_number(json, "offset", spec.offset) || !std::isfinite(spec.offset)) {
    why = "iq_view.offset is not a number";
    return std::nullopt;
  }
  if(!read_number(json, "bandwidth", spec.bandwidth) || !(spec.bandwidth >= 0)) {
    why = "iq_view.bandwidth is not a number of at least 0";
    return std::nullopt;
  }
  return spec;
}

/**
 * The time domain of a measure.set request: its mode, window, time grid, velocity factor, distance-to-fault threshold
 * and gate. This reads the fields and their types; check_time_domain refuses the values.
 *
 * @param json the time_domain object
 * @param why the reason when it is refused
 *
 * @return the time domain, or nullopt with why set
 */
std::optional<measure::TimeDomainSpec> parse_time_domain(Fields const &json, std::string &why) {
  measure::TimeDomainSpec spec;
  if(!json.is_object()) {
    why = "time_domain is not an object";
    return std::nullopt;
  }
  if(!read_string(json, "mode", spec.mode) || !read_string(json, "window", spec.window)) {
    why = "time_domain mode or window is not a string";
    return std::nullopt;
  }
  if(!read_number(json, "kaiser_beta", spec.kaiser_beta) || !read_number(json, "velocity_factor", spec.velocity_factor) ||
     !read_number(json, "dtf_threshold", spec.dtf_threshold)) {
    why = "time_domain kaiser_beta, velocity_factor or dtf_threshold is not a number";
    return std::nullopt;
  }
  auto const optional_number = [&json](char const *key, std::optional<double> &out) {
    auto const found = json.find(key);
    if(found == json.end() || found->is_null()) {
      return true;
    }
    if(!found->is_number()) {
      return false;
    }
    out = found->get<double>();
    return true;
  };
  if(!optional_number("start", spec.start) || !optional_number("stop", spec.stop)) {
    why = "time_domain start or stop is not a number";
    return std::nullopt;
  }
  if(auto const points = json.find("points"); points != json.end()) {
    if(!points->is_number_integer()) {
      why = "time_domain points is not an integer";
      return std::nullopt;
    }
    std::int64_t const value = points->get<std::int64_t>();
    if(value < 2 || std::cmp_greater(value, measure::max_time_domain_points)) {
      why = "time_domain points is not within 2-10001";
      return std::nullopt;
    }
    spec.points = static_cast<std::uint32_t>(value);
  }
  if(auto const gate = json.find("gate"); gate != json.end() && !gate->is_null()) {
    if(!gate->is_object()) {
      why = "time_domain gate is not an object";
      return std::nullopt;
    }
    measure::TimeGateSpec parsed_gate;
    Fields const nested{.json = *gate, .scope = "time_domain.gate."};
    if(!read_bool(nested, "on", parsed_gate.on) || !read_number(nested, "start", parsed_gate.start) ||
       !read_number(nested, "stop", parsed_gate.stop) || !read_string(nested, "shape", parsed_gate.shape) ||
       !read_string(nested, "type", parsed_gate.type)) {
      why = "a time_domain gate must be an object with the gate fields";
      return std::nullopt;
    }
    spec.gate = parsed_gate;
  }
  return spec;
}

/**
 * The settings of a measure.set request.
 *
 * @param params the request's params
 * @param why the reason when they are refused
 *
 * @return the settings, or nullopt with why set
 */
// NOLINTNEXTLINE(readability-function-cognitive-complexity): the settings parser keeps every field's check in one place, so a refusal names its field
std::optional<measure::Settings> parse_settings(Fields const &params, std::string &why) {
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
  if(auto const traces = params.find("traces"); traces != params.end()) {
    if(!traces->is_array()) {
      why = "traces is not an array";
      return std::nullopt;
    }
    // A trace the list does not name is blank.
    for(auto &spec : settings.traces) {
      spec.mode = measure::TraceMode::blank;
    }
    std::array<bool, static_cast<std::size_t>(last_trace)> seen{};
    for(auto const &entry : *traces) {
      Fields const nested{.json = entry, .scope = "traces."};
      auto const id = nested.is_object() ? nested.find("id") : nested.end();
      std::int64_t const number = id != entry.end() && id->is_number_integer() ? id->get<std::int64_t>() : 0;
      if(number < 1 || number > last_trace || seen[static_cast<std::size_t>(number - 1)]) {
        why = "a trace id is not within 1-6 or used twice";
        return std::nullopt;
      }
      seen[static_cast<std::size_t>(number - 1)] = true;
      auto const spec = parse_trace({.json = entry, .scope = "traces."}, static_cast<std::uint32_t>(number), why);
      if(!spec.has_value()) {
        return std::nullopt;
      }
      settings.traces[static_cast<std::size_t>(number - 1)] = spec.value();
    }
  }
  // The legacy fields set trace 1 after the list, when the request carries them.
  if(auto const field = params.find("trace_mode"); field != params.end()) {
    std::string mode = "clear_write";
    std::optional<measure::TraceMode> trace_mode;
    if(read_string(params, "trace_mode", mode)) {
      trace_mode = lookup(legacy_trace_modes, mode);
    }
    if(!trace_mode.has_value()) {
      why = "trace_mode is not clear_write, average, max_hold or min_hold";
      return std::nullopt;
    }
    settings.traces[0].mode = trace_mode.value();
  }
  if(auto const count = params.find("average_count"); count != params.end()) {
    std::int64_t const value = count->is_number_integer() ? count->get<std::int64_t>() : -1;
    if(value < 2 || value > max_average_count) {
      why = "average_count is not within 2-10000";
      return std::nullopt;
    }
    settings.traces[0].count = static_cast<std::uint32_t>(value);
  }
  if(!read_number(params, "excursion", settings.excursion)) {
    why = "excursion is not a number of at least 0";
    return std::nullopt;
  }
  if(auto const math = params.find("memory_math"); math != params.end() && !math->is_null()) {
    // None is absent or null; an empty string is another value and is refused.
    if(!math->is_string() || math->get<std::string>().empty()) {
      why = "memory_math is not MEM1, MEM2, MEM3, MEM4 or none";
      return std::nullopt;
    }
    settings.memory_math = math->get<std::string>();
  }
  if(auto const measurement = params.find("measurement"); measurement != params.end() && !measurement->is_null()) {
    // The measurement of the stream; check() refuses the value rules.
    auto const spec = parse_measurement({.json = *measurement, .scope = "measurement."}, why);
    if(!spec.has_value()) {
      return std::nullopt;
    }
    settings.measurement = spec.value();
  }
  if(auto const limits = params.find("limits"); limits != params.end()) {
    // The stream's limit lines; check() refuses the lines' own rules.
    if(!limits->is_array()) {
      why = "limits is not an array";
      return std::nullopt;
    }
    for(auto const &entry : *limits) {
      auto line = parse_limit({.json = entry, .scope = "limits."}, why);
      if(!line.has_value()) {
        return std::nullopt;
      }
      settings.limits.push_back(std::move(line.value()));
    }
  }
  if(!read_number(params, "smoothing", settings.smoothing)) {
    why = "smoothing is not within 0-100";
    return std::nullopt;
  }
  if(!read_number(params, "delay_aperture", settings.delay_aperture.value)) {
    why = "delay_aperture is not above 0";
    return std::nullopt;
  }
  {
    std::string unit = "pts";
    if(!read_string(params, "delay_aperture_unit", unit) || (unit != "pts" && unit != "hz")) {
      why = "delay_aperture_unit is not pts or hz";
      return std::nullopt;
    }
    settings.delay_aperture.hz = unit == "hz";
  }
  if(auto const ripple = params.find("ripple"); ripple != params.end()) {
    // The stream's ripple tables; check() refuses the tables' own rules.
    if(!ripple->is_array()) {
      why = "ripple is not an array";
      return std::nullopt;
    }
    for(auto const &entry : *ripple) {
      auto table = parse_ripple({.json = entry, .scope = "ripple."}, why);
      if(!table.has_value()) {
        return std::nullopt;
      }
      settings.ripple.push_back(std::move(table.value()));
    }
  }
  if(auto const time_domain = params.find("time_domain"); time_domain != params.end() && !time_domain->is_null()) {
    auto const spec = parse_time_domain({.json = *time_domain, .scope = "time_domain."}, why);
    if(!spec.has_value()) {
      return std::nullopt;
    }
    settings.time_domain = spec.value();
  }
  if(auto const chain = params.find("transducers"); chain != params.end()) {
    // The stream's transducer chain; check() refuses the factors' own rules.
    if(!chain->is_array()) {
      why = "transducers is not an array";
      return std::nullopt;
    }
    for(auto const &entry : *chain) {
      auto factor = parse_transducer({.json = entry, .scope = "transducers."}, why);
      if(!factor.has_value()) {
        return std::nullopt;
      }
      settings.transducers.push_back(std::move(factor.value()));
    }
  }
  if(auto const extension = params.find("port_extension"); extension != params.end()) {
    auto const spec = parse_extension({.json = *extension, .scope = "port_extension."}, why);
    if(!spec.has_value()) {
      return std::nullopt;
    }
    settings.extension = spec.value();
  }
  if(auto const fixtures = params.find("fixtures"); fixtures != params.end()) {
    // The stream's fixtures; check() refuses the files' own rules.
    if(!fixtures->is_array()) {
      why = "fixtures is not an array";
      return std::nullopt;
    }
    for(auto const &entry : *fixtures) {
      auto fixture = parse_fixture({.json = entry, .scope = "fixtures."}, why);
      if(!fixture.has_value()) {
        return std::nullopt;
      }
      settings.fixtures.push_back(std::move(fixture.value()));
    }
  }
  if(auto const spectrum = params.find("spectrum"); spectrum != params.end() && !spectrum->is_null()) {
    settings.spectrum = parse_spectrum({.json = *spectrum, .scope = "spectrum."}, why);
    if(!settings.spectrum.has_value()) {
      return std::nullopt;
    }
  }
  if(auto const view = params.find("iq_view"); view != params.end() && !view->is_null()) {
    settings.iq_view = parse_iq_view({.json = *view, .scope = "iq_view."}, why);
    if(!settings.iq_view.has_value()) {
      return std::nullopt;
    }
  }
  if(!read_bool(params, "stop_on_fail", settings.stop_on_fail)) {
    why = "stop_on_fail is not a boolean";
    return std::nullopt;
  }
  auto const markers = params.find("markers");
  if(markers == params.end()) {
    return settings;
  }
  if(!markers->is_array()) {
    why = "markers is not an array";
    return std::nullopt;
  }
  for(auto const &json : *markers) {
    auto marker = parse_marker({.json = json, .scope = "markers."}, why);
    if(!marker.has_value()) {
      return std::nullopt;
    }
    settings.markers.push_back(std::move(marker.value()));
  }
  return settings;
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

/**
 * The trace stream a layer-2 request names.
 *
 * @param schema the device's schema
 * @param params the request's params
 *
 * @return the stream, or nullptr when the request names none of kind trace
 */
device::Stream const *trace_stream(device::Schema const &schema, nlohmann::json const &params) {
  auto const name = params.find("stream");
  if(name == params.end() || !name->is_string()) {
    return nullptr;
  }
  auto const found = std::ranges::find(schema.streams, name->get<std::string>(), &device::Stream::id);
  return found == schema.streams.end() || found->kind != device::StreamKind::trace ? nullptr : &*found;
}

/**
 * The bytes of a memory file from the request's params.
 *
 * @param params the request's params
 * @param why the reason when the file is missing or not the protocol's base64
 *
 * @return the bytes, or nullopt with why set
 */
std::optional<device::Bytes> file_bytes(nlohmann::json const &params, std::string &why) {
  auto const file = params.find("file");
  if(file == params.end()) {
    why = "file is missing";
    return std::nullopt;
  }
  auto const decoded = device::value_from_json(*file, device::Type::bytes);
  if(!decoded.has_value()) {
    why = decoded.error().message;
    return std::nullopt;
  }
  return std::get<device::Bytes>(decoded.value());
}

/**
 * The slot a memory method names.
 *
 * @param params the request's params
 * @param slot_name the slot's name, for the refusal messages
 * @param why the reason when it is refused
 *
 * @return the slot index 0..3, or nullopt with why set
 */
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): slot_name and why are different outputs; a wrapper type adds noise
std::optional<std::size_t> read_slot(nlohmann::json const &params, std::string &slot_name, std::string &why) {
  auto const slot = params.find("slot");
  if(slot == params.end() || !slot->is_string()) {
    why = "slot is not MEM1, MEM2, MEM3 or MEM4";
    return std::nullopt;
  }
  slot_name = slot->get<std::string>();
  auto const index = measure::Memory::slot_of(slot_name);
  if(!index.has_value()) {
    why = "slot is not MEM1, MEM2, MEM3 or MEM4";
    return std::nullopt;
  }
  return index;
}

/**
 * The frame message bytes as the protocol's Bytes value, and back.
 *
 * @param text the bytes
 *
 * @return the value
 */
device::Bytes to_bytes(std::string const &text) {
  device::Bytes out(text.size());
  for(auto [index, character] : enumerate(text)) {
    out[static_cast<std::size_t>(index)] = static_cast<std::byte>(character);
  }
  return out;
}

/**
 * The protocol's Bytes value as frame message bytes.
 *
 * @param bytes the value
 *
 * @return the bytes
 */
std::string to_string(device::Bytes const &bytes) {
  std::string out(bytes.size(), '\0');
  for(auto [index, byte] : enumerate(bytes)) {
    out[static_cast<std::size_t>(index)] = static_cast<char>(byte);
  }
  return out;
}

/**
 * The file of a memory slot: the frame encoding of its frame with the slot's trace mode, trace number and the
 * server's group delay of the frame in the measure header.
 *
 * @param slot the slot
 * @param device the device id the header carries
 *
 * @return the file bytes, or nullopt when the slot is empty
 */
std::optional<std::string> memory_file(measure::Memory::Slot const &slot, std::string const &device) {
  if(slot.frame == nullptr) {
    return std::nullopt;
  }
  nlohmann::json measure{{"trace_mode", mode_name(slot.mode)}, {"trace", slot.trace}};
  if(!slot.delay.empty()) {
    // The server's group delay of the stored frame travels with it, so the memory's delay view keeps the server's
    // values instead of the browser's ±2-point fallback.
    nlohmann::json delay = nlohmann::json::object();
    for(auto const &[id, values] : slot.delay) {
      delay[id] = limited_array(values);
    }
    measure["delay"] = std::move(delay);
  }
  return device::encode_frame(*slot.frame, device, nlohmann::json{{"measure", std::move(measure)}});
}

/**
 * The group delay arrays a memory file's measure header carries, keyed by channel id: every number a double or one of
 * the "nan", "inf" and "-inf" texts.
 *
 * @param bytes the file
 * @param why the reason when the header's delay is malformed
 *
 * @return the map, empty when the header carries no delay
 */
std::optional<std::map<device::Id, std::vector<double>>> file_delay(std::string const &bytes, std::string &why) {
  std::map<device::Id, std::vector<double>> delay;
  if(bytes.size() < 4) {
    return delay; // file_mode refuses a file this short already
  }
  std::uint32_t length = 0;
  for(auto const byte : iota(0U, 4U)) {
    length |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[byte])) << (byte * 8U);
  }
  auto const header = nlohmann::json::parse(bytes.substr(4, length), nullptr, false);
  auto const measure = header.is_object() ? header.find("measure") : header.end();
  if(measure == header.end() || !measure->is_object()) {
    return delay;
  }
  auto const field = measure->find("delay");
  if(field == measure->end()) {
    return delay;
  }
  if(!field->is_object()) {
    why = "the file's delay is not an object of arrays";
    return std::nullopt;
  }
  for(auto const &[id, values] : field->items()) {
    if(!values.is_array()) {
      why = "the file's delay is not an object of arrays";
      return std::nullopt;
    }
    std::vector<double> numbers;
    for(auto const &value : values) {
      if(value.is_number()) {
        numbers.push_back(value.get<double>());
      } else if(value.is_string()) {
        auto const text = value.get<std::string>();
        if(text == "nan") {
          numbers.push_back(NAN);
        } else if(text == "inf") {
          numbers.push_back(std::numeric_limits<double>::infinity());
        } else if(text == "-inf") {
          numbers.push_back(-std::numeric_limits<double>::infinity());
        } else {
          why = "the file's delay is not an object of arrays";
          return std::nullopt;
        }
      } else {
        why = "the file's delay is not an object of arrays";
        return std::nullopt;
      }
    }
    delay.emplace(id, std::move(numbers));
  }
  return delay;
}

/**
 * The answer's file of a slot, or the reason when the slot is empty.
 *
 * @param file the slot's file, or nullopt
 * @param slot_name the slot's name, for the reason
 * @param why the reason when the slot is empty
 *
 * @return {"file": {"base64": ...}}, or an empty object with why set
 */
nlohmann::json file_answer(std::optional<std::string> const &file, std::string const &slot_name, std::string &why) {
  if(!file.has_value()) {
    why = "memory " + slot_name + " holds no trace";
    return nlohmann::json::object();
  }
  return nlohmann::json{{"file", device::to_json(device::Value{to_bytes(file.value())})}};
}

/**
 * The trace mode and trace number a memory file's header carries; a file cannot carry `blank`, no store makes one.
 *
 * @param bytes the file
 * @param why the reason when the header holds no mode or ones that are not valid
 *
 * @return the pair, clear_write and 1 when the header carries no measure object
 */
std::optional<std::pair<measure::TraceMode, std::uint32_t>> file_mode(std::string const &bytes, std::string &why) {
  if(bytes.size() < 4) {
    why = "the file is not a frame message";
    return std::nullopt;
  }
  std::uint32_t length = 0;
  for(auto const byte : iota(0U, 4U)) {
    length |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[byte])) << (byte * 8U);
  }
  auto const header = nlohmann::json::parse(bytes.substr(4, length), nullptr, false);
  if(!header.is_object()) {
    why = "the file is not a frame message";
    return std::nullopt;
  }
  auto const measure = header.find("measure");
  if(measure == header.end() || !measure->is_object()) {
    return std::pair{measure::TraceMode::clear_write, 1U};
  }
  auto const mode = measure->find("trace_mode");
  if(mode == measure->end() || !mode->is_string()) {
    why = "the file's trace_mode is not a trace mode";
    return std::nullopt;
  }
  auto const found = lookup(trace_modes, mode->get<std::string>());
  if(!found.has_value() || found.value() == measure::TraceMode::blank) {
    why = "the file's trace_mode is not a trace mode";
    return std::nullopt;
  }
  std::uint32_t trace = 1;
  if(auto const number = measure->find("trace"); number != measure->end()) {
    std::int64_t const value = number->is_number_integer() ? number->get<std::int64_t>() : 0;
    if(value < 1 || value > last_trace) {
      why = "the file's trace is not within 1-6";
      return std::nullopt;
    }
    trace = static_cast<std::uint32_t>(value);
  }
  return std::pair{found.value(), trace};
}

/**
 * The reason a memory file does not fit the stream, or nullopt when it does. The channels match by id — a processed
 * frame delivers one channel per trace, so ids repeat and the count need not equal the stream's — and on unit and
 * complex-or-not against the device's last frame for that id when it has one.
 *
 * @param file the frame the file holds
 * @param stream the stream the request names
 * @param last the device's last frame on that stream, or nullptr when it has none
 *
 * @return the reason, or nullopt
 */
std::optional<std::string> check_memory_file(device::Frame const &file, device::Stream const &stream, device::Frame const *last) {
  if(file.stream != stream.id) {
    return "the file's stream is not " + stream.id;
  }
  if(file.y.has_value()) {
    return "the file's frame is 2-D";
  }
  for(auto const &channel : file.channels) {
    if(std::ranges::find(stream.channels, channel.id) == stream.channels.end()) {
      return "the file's channels do not match the stream's";
    }
    if(last == nullptr) {
      continue;
    }
    auto const raw = std::ranges::find(last->channels, channel.id, &device::Channel::id);
    if(raw == last->channels.end()) {
      continue;
    }
    bool const complex_file = std::holds_alternative<std::vector<std::complex<float>>>(channel.data);
    bool const complex_raw = std::holds_alternative<std::vector<std::complex<float>>>(raw->data);
    bool const corrected = std::ranges::contains(file.provenance, device::Id{"transducers"}, &std::pair<device::Id, device::Value>::first);
    if((channel.unit != raw->unit && !corrected) || complex_file != complex_raw) {
      return "the file's channels do not match the stream's";
    }
  }
  return std::nullopt;
}

} // namespace

std::set<std::string> settings_keys_read(nlohmann::json const &params, std::string &why) {
  std::set<std::string> keys;
  seen_keys = &keys;
  static_cast<void>(parse_settings({.json = params, .scope = ""}, why));
  seen_keys = nullptr;
  return keys;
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
  return out;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): cohesive measure handler; extracting it risks changing the answer order
void DeviceManager::Impl::do_measure(
    ClientId const &client, std::weak_ptr<Client> const &who, nlohmann::json const &id,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): method and device are different protocol fields; a wrapper type adds noise
    std::string const &method, std::string const &device_id, nlohmann::json const &params, RequestLog const &log) {
  QueuedAnswer answered;
  {
    std::scoped_lock const lock{mutex};
    auto const found = devices.find(device_id);
    if(found == devices.end() || !found->second->ready()) {
      answered = refuse(who, id, "no_such_device", "there is no device " + device_id, log);
    } else if(auto const *stream = trace_stream(found->second->cache.schema, params); stream == nullptr) {
      answered = refuse(who, id, "bad_request", "stream names no trace stream of " + device_id, log);
    } else {
      DeviceEntry &entry = *found->second;
      auto const key = std::pair{client, stream->id};
      auto const window = last_window(entry.last_frames, stream->id);
      std::string why;
      nlohmann::json result = nlohmann::json::object();
      if(method == "measure.reset") {
        if(auto const held = entry.measures.find(key); held != entry.measures.end()) {
          held->second.reset();
        }
      } else if(method == "measure.store" || method == "measure.clear" || method == "measure.save" || method == "measure.load") {
        std::string slot_name;
        auto const slot = read_slot(params, slot_name, why);
        if(slot.has_value()) {
          auto &memory = entry.memories[key];
          if(method == "measure.store") {
            std::uint32_t trace_no = 1;
            if(auto const trace = params.find("trace"); trace != params.end()) {
              std::int64_t const value = trace->is_number_integer() ? trace->get<std::int64_t>() : 0;
              if(value < 1 || value > last_trace) {
                why = "trace is not within 1-6";
              } else {
                trace_no = static_cast<std::uint32_t>(value);
              }
            }
            if(why.empty()) {
              // The slot records the stored-from trace's mode and number; without a processor the traces are the
              // defaults: trace 1 clear_write, traces 2–6 blank.
              auto const mode_of = [&entry, &key](std::uint32_t number) {
                auto const held = entry.measures.find(key);
                if(held != entry.measures.end()) {
                  return held->second.settings().traces[number - 1].mode;
                }
                return number == 1 ? measure::TraceMode::clear_write : measure::TraceMode::blank;
              };
              if(mode_of(trace_no) == measure::TraceMode::blank) {
                why = "trace " + std::to_string(trace_no) + " is blank";
              } else if(memory.last.frame == nullptr) {
                why = "no frame yet";
              } else {
                // A device frame layer 2 did not process records under clear_write.
                auto const mode = memory.last.processed ? mode_of(trace_no) : measure::TraceMode::clear_write;
                memory.slots[slot.value()] =
                    measure::Memory::Slot{.frame = memory.last.frame, .mode = mode, .trace = trace_no, .delay = memory.last.delay};
                result = file_answer(memory_file(memory.slots[slot.value()], entry.id), slot_name, why);
              }
            }
          } else if(method == "measure.clear") {
            memory.slots[slot.value()] = measure::Memory::Slot{};
          } else if(method == "measure.save") {
            result = file_answer(memory_file(memory.slots[slot.value()], entry.id), slot_name, why);
          } else { // measure.load
            auto const bytes = file_bytes(params, why);
            if(bytes.has_value()) {
              auto const text = to_string(bytes.value());
              auto decoded = device::decode_frame(text);
              auto const last = entry.last_frames.find(stream->id);
              device::Frame const *last_frame = last == entry.last_frames.end() ? nullptr : last->second.get();
              if(!decoded.has_value()) {
                why = decoded.error().message;
              } else if(auto const fit = check_memory_file(decoded.value().second, *stream, last_frame); fit.has_value()) {
                why = fit.value();
              } else if(auto const mode = file_mode(text, why); mode.has_value()) {
                auto delay = file_delay(text, why);
                if(delay.has_value()) {
                  memory.slots[slot.value()] = measure::Memory::Slot{.frame = std::make_shared<device::Frame>(std::move(decoded.value().second)),
                                                                     .mode = mode->first,
                                                                     .trace = mode->second,
                                                                     .delay = std::move(delay.value())};
                  result = file_answer(memory_file(memory.slots[slot.value()], entry.id), slot_name, why);
                }
              }
            }
          }
        }
      } else if(method == "measure.limit.import" || method == "measure.limit.export") {
        // The limit lines of the client's settings of the stream, or the defaults when it has no processor yet.
        auto const held = entry.measures.find(key);
        measure::Settings settings = held != entry.measures.end() ? held->second.settings() : measure::Settings{};
        if(method == "measure.limit.import") {
          auto const bytes = file_bytes(params, why);
          if(bytes.has_value() && bytes->size() > max_limit_file_bytes) {
            why = "the file is too large";
          } else if(bytes.has_value()) {
            auto const parsed = parse_limit_file(to_string(bytes.value()), settings.limits, why);
            if(parsed.has_value()) {
              for(auto const &line : parsed.value()) {
                auto const same = std::ranges::find(settings.limits, line.id, &measure::LimitSpec::id);
                if(same != settings.limits.end()) {
                  *same = line; // a line whose id is held replaces it
                } else {
                  settings.limits.push_back(line);
                }
              }
            }
          }
          if(why.empty()) {
            if(auto refused = measure::check(settings, stream->channels, window); refused.has_value()) {
              why = std::move(refused.value());
            } else {
              nlohmann::json lines = nlohmann::json::array();
              for(auto const &line : settings.limits) {
                lines.push_back(limit_answer_json(line));
              }
              result = nlohmann::json{{"limits", std::move(lines)}};
              if(held != entry.measures.end()) {
                held->second.configure(std::move(settings));
              } else {
                entry.measures.emplace(key, measure::Processor{std::move(settings)});
              }
            }
          }
        } else {
          std::string id;
          auto const asked = params.find("id");
          if(asked == params.end() || !asked->is_string()) {
            why = "id is not a string";
          } else {
            id = asked->get<std::string>();
            auto const found = std::ranges::find_if(settings.limits, [&id](measure::LimitSpec const &line) { return line.id == id; });
            std::string format = "json";
            if(found == settings.limits.end()) {
              why = "the stream has no limit line " + id;
            } else if(!read_string({.json = params, .scope = ""}, "format", format) || (format != "json" && format != "csv")) {
              why = "format is not json or csv";
            } else {
              std::string const file = format == "json" ? limit_answer_json(*found).dump() : limit_csv(*found);
              result = nlohmann::json{{"file", device::to_json(device::Value{to_bytes(file)})}};
            }
          }
        }
      } else if(method == "measure.ripple.import" || method == "measure.ripple.export") {
        // The ripple tables of the client's settings of the stream, or the defaults when it has no processor yet.
        auto const held = entry.measures.find(key);
        measure::Settings settings = held != entry.measures.end() ? held->second.settings() : measure::Settings{};
        if(method == "measure.ripple.import") {
          auto const bytes = file_bytes(params, why);
          if(bytes.has_value() && bytes->size() > max_limit_file_bytes) {
            why = "the file is too large";
          } else if(bytes.has_value()) {
            auto const parsed = parse_ripple_file(to_string(bytes.value()), settings.ripple, why);
            if(parsed.has_value()) {
              for(auto const &table : parsed.value()) {
                auto const same = std::ranges::find(settings.ripple, table.id, &measure::RippleTableSpec::id);
                if(same != settings.ripple.end()) {
                  *same = table; // a table whose id is held replaces it
                } else {
                  settings.ripple.push_back(table);
                }
              }
            }
          }
          if(why.empty()) {
            if(auto refused = measure::check(settings, stream->channels, window); refused.has_value()) {
              why = std::move(refused.value());
            } else {
              nlohmann::json tables = nlohmann::json::array();
              for(auto const &table : settings.ripple) {
                tables.push_back(ripple_answer_json(table));
              }
              result = nlohmann::json{{"ripple", std::move(tables)}};
              if(held != entry.measures.end()) {
                held->second.configure(std::move(settings));
              } else {
                entry.measures.emplace(key, measure::Processor{std::move(settings)});
              }
            }
          }
        } else {
          std::string id;
          auto const asked = params.find("id");
          if(asked == params.end() || !asked->is_string()) {
            why = "id is not a string";
          } else {
            id = asked->get<std::string>();
            auto const found = std::ranges::find_if(settings.ripple, [&id](measure::RippleTableSpec const &table) { return table.id == id; });
            std::string format = "json";
            if(found == settings.ripple.end()) {
              why = "the stream has no ripple table " + id;
            } else if(!read_string({.json = params, .scope = ""}, "format", format) || (format != "json" && format != "csv")) {
              why = "format is not json or csv";
            } else {
              std::string const file = format == "json" ? ripple_answer_json(*found).dump() : ripple_csv(*found);
              result = nlohmann::json{{"file", device::to_json(device::Value{to_bytes(file)})}};
            }
          }
        }
      } else if(method == "measure.transducer.import" || method == "measure.transducer.export") {
        auto const held = entry.measures.find(key);
        measure::Settings settings = held != entry.measures.end() ? held->second.settings() : measure::Settings{};
        if(s_parameter_stream(entry.cache.schema, stream->channels)) {
          why = "transducers do not apply to an S-parameter stream";
        } else if(method == "measure.transducer.import") {
          auto const bytes = file_bytes(params, why);
          if(bytes.has_value() && bytes->size() > max_limit_file_bytes) {
            why = "the file is too large";
          } else if(bytes.has_value()) {
            if(auto const parsed = parse_transducer_file(to_string(bytes.value()), settings.transducers, why); parsed.has_value()) {
              for(auto const &factor : parsed.value()) {
                auto const same = std::ranges::find(settings.transducers, factor.name, &measure::TransducerSpec::name);
                if(same != settings.transducers.end()) {
                  *same = factor; // a factor whose name is held replaces it
                } else {
                  settings.transducers.push_back(factor);
                }
              }
            }
          }
          if(why.empty()) {
            if(auto refused = measure::check(settings, stream->channels, window); refused.has_value()) {
              why = std::move(refused.value());
            } else {
              nlohmann::json factors = nlohmann::json::array();
              for(auto const &factor : settings.transducers) {
                factors.push_back(transducer_answer_json(factor));
              }
              result = nlohmann::json{{"transducers", std::move(factors)}};
              if(held != entry.measures.end()) {
                held->second.configure(std::move(settings));
              } else if(measure::active(settings)) {
                entry.measures.emplace(key, measure::Processor{std::move(settings)});
              }
            }
          }
        } else {
          std::string name;
          std::string format = "json";
          auto const found = read_string({.json = params, .scope = ""}, "name", name)
                                 ? std::ranges::find(settings.transducers, name, &measure::TransducerSpec::name)
                                 : settings.transducers.end();
          if(found == settings.transducers.end()) {
            why = "the stream has no transducer " + name;
          } else if(!read_string({.json = params, .scope = ""}, "format", format) || (format != "json" && format != "csv")) {
            why = "format is not json or csv";
          } else {
            std::string const file = format == "json" ? transducer_answer_json(*found).dump() : transducer_csv(*found);
            result = nlohmann::json{{"file", device::to_json(device::Value{to_bytes(file)})}};
          }
        }
      } else if(method == "measure.fixture.import" || method == "measure.extension.auto") {
        auto const held = entry.measures.find(key);
        measure::Settings settings = held != entry.measures.end() ? held->second.settings() : measure::Settings{};
        double port = 1;
        if(!s_parameter_stream(entry.cache.schema, stream->channels)) {
          why = "port extension and fixtures apply only to an S-parameter stream";
        } else if(!read_number({.json = params, .scope = ""}, "port", port) || (port != 1 && port != 2)) {
          why = "port is not 1 or 2";
        } else if(method == "measure.extension.auto") {
          auto const last = entry.last_frames.find(stream->id);
          if(last == entry.last_frames.end() || !last->second->complete || last->second->settings_sequence < entry.cache.settings_sequence) {
            why = "no frame yet";
          } else if(auto const fit = measure::auto_extension(*last->second, static_cast<unsigned>(port)); !fit.has_value()) {
            why = fit.error();
          } else {
            result = nlohmann::json{{"delay", fit->extension.delay},
                                    {"loss", fit->extension.loss},
                                    {"loss_hz", fit->extension.loss_hz},
                                    {"dc_loss", fit->extension.dc_loss},
                                    {"max_delay", fit->max_delay}};
          }
        } else {
          measure::FixtureSpec fixture;
          fixture.port = static_cast<std::uint8_t>(port);
          auto const bytes = file_bytes(params, why);
          if(!read_string({.json = params, .scope = ""}, "name", fixture.name) || fixture.name.empty()) {
            why = "name is not a non-empty string";
          } else if(bytes.has_value() && bytes->size() > max_fixture_file_bytes) {
            why = "the file is too large";
          } else if(bytes.has_value()) {
            auto points = measure::parse_s2p(to_string(bytes.value()));
            if(!points.has_value()) {
              why = points.error();
            } else {
              fixture.points = std::move(points.value());
              auto const same = std::ranges::find_if(settings.fixtures, [&fixture](measure::FixtureSpec const &other) {
                return other.port == fixture.port && other.name == fixture.name;
              });
              if(same != settings.fixtures.end()) {
                // A new file under a held name replaces the data and keeps the entry's choices.
                same->points = std::move(fixture.points);
              } else {
                settings.fixtures.push_back(std::move(fixture));
              }
            }
          }
          if(why.empty()) {
            if(auto refused = measure::check(settings, stream->channels, window); refused.has_value()) {
              why = std::move(refused.value());
            } else {
              nlohmann::json fixtures = nlohmann::json::array();
              for(auto const &one : settings.fixtures) {
                fixtures.push_back(fixture_answer_json(one));
              }
              result = nlohmann::json{{"fixtures", std::move(fixtures)}};
              if(held != entry.measures.end()) {
                held->second.configure(std::move(settings));
              } else {
                entry.measures.emplace(key, measure::Processor{std::move(settings)});
              }
            }
          }
        }
      } else if(auto settings = parse_settings({.json = params, .scope = ""}, why); settings.has_value()) {
        measure::chain_markers(settings.value()); // the peak chain rule
        if(settings->spectrum.has_value() && (stream->source.empty() || !stream->id.ends_with(".spectrum"))) {
          why = "spectrum applies only to a computed spectrum stream";
        } else if(settings->iq_view.has_value() && (stream->source.empty() || stream->id.ends_with(".spectrum"))) {
          why = "iq_view applies only to a computed IQ view stream";
        } else if(!settings->transducers.empty() && s_parameter_stream(entry.cache.schema, stream->channels)) {
          why = "transducers do not apply to an S-parameter stream";
        } else if((settings->extension.on || !settings->fixtures.empty()) && !s_parameter_stream(entry.cache.schema, stream->channels)) {
          why = "port extension and fixtures apply only to an S-parameter stream";
        } else if(auto refused = measure::check(settings.value(), stream->channels, window); refused.has_value()) {
          why = std::move(refused.value());
        } else {
          // The answer carries the effective marker list, the chain rule applied.
          nlohmann::json markers = nlohmann::json::array();
          for(auto const &marker : settings->markers) {
            markers.push_back(marker_answer_json(marker));
          }
          result = nlohmann::json{{"markers", std::move(markers)}};
          if(!measure::active(settings.value())) {
            entry.measures.erase(key);
          } else if(auto const held = entry.measures.find(key); held != entry.measures.end()) {
            held->second.configure(std::move(settings.value()));
          } else {
            entry.measures.emplace(key, measure::Processor{std::move(settings.value())});
          }
        }
      }
      answered = why.empty() ? queue_answer(queue_of(who), client, id, std::move(result), log) : refuse(who, id, "bad_request", why, log);
    }
  }
  write_answer(answered);
}

void DeviceManager::Impl::drop_measures(DeviceEntry &entry, ClientId const &client) {
  std::erase_if(entry.measures, [&client](auto const &held) { return held.first.first == client; });
  std::erase_if(entry.memories, [&client](auto const &held) { return held.first.first == client; });
}

namespace {
/**
 * The reason of a failing limit report: the first failing line with its worst margin.
 *
 * @param report the frame's limit results
 *
 * @return the reason text
 */
std::string fail_reason(measure::LimitsReport const &report) {
  for(auto const &line : report.lines) {
    if(line.evaluated && !line.passed) {
      return "limit line " + line.id + (line.name.empty() ? "" : " (" + line.name + ")") + " failed, worst margin " +
             std::format("{:.1f}", line.worst_margin.value_or(0.0)) + " " + line.unit;
    }
  }
  return "a limit line failed";
}

/**
 * Whether the stream carries S-parameters: every channel is named by a `vna.parameters` choice's tag values, so its
 * frames are processed with the default settings too and carry the header's group delay.
 *
 * @param schema the device schema
 * @param channels the stream's channel ids
 *
 * @return true for an S-parameter stream
 */
bool s_parameter_stream(device::Schema const &schema, std::vector<device::Id> const &channels) {
  for(auto const &parameter : schema.parameters) {
    if(parameter.tag != "vna.parameters") {
      continue;
    }
    std::set<device::Id> named;
    for(auto const &choice : parameter.choices) {
      std::size_t begin = 0;
      while(begin <= choice.tag_value.size()) {
        auto const comma = choice.tag_value.find(',', begin);
        auto const token = choice.tag_value.substr(begin, comma == std::string::npos ? std::string::npos : comma - begin);
        std::size_t const first = token.find_first_not_of(" \t");
        std::size_t const last = token.find_last_not_of(" \t");
        if(first != std::string::npos) {
          named.insert(token.substr(first, last - first + 1));
        }
        if(comma == std::string::npos) {
          break;
        }
        begin = comma + 1;
      }
    }
    return !channels.empty() && std::ranges::all_of(channels, [&named](auto const &id) { return named.count(id) > 0; });
  }
  return false;
}
} // namespace

// The client's own processed frame, or null when the frame is not used or the stream neither has a processor nor is an
// S-parameter stream, which gets one at the default settings; the client's memory records the last frame layer 2
// processed for it, before the trace math. `input_extra` carries the frame's `input_warning` header field, merged into
// the `measure` header.
//
// ponytail: processing and encoding per client under the manager mutex; share results of equal settings if many clients
EncodedFrame DeviceManager::Impl::measured_frame(DeviceEntry &entry, ClientId const &client, std::shared_ptr<device::Frame const> const &frame,
                                                 measure::Memory &memory, nlohmann::json const &input_extra) {
  auto held = entry.measures.find(std::pair{client, frame->stream});
  if(held == entry.measures.end()) {
    // An S-parameter stream processes with the default settings too, so its frames carry the header's group delay
    // before the client changes a setting.
    auto const stream = std::ranges::find_if(entry.cache.schema.streams, [&](auto const &one) { return one.id == frame->stream; });
    if(stream == entry.cache.schema.streams.end() || !s_parameter_stream(entry.cache.schema, stream->channels)) {
      memory.last = measure::Memory::Slot{.frame = frame};
      return nullptr;
    }
    held = entry.measures.emplace(std::pair{client, frame->stream}, measure::Processor{measure::Settings{}}).first;
  }
  // A computed stream's frames are read with the schema that has the tags only layer 2 knows.
  auto const stream = std::ranges::find(entry.cache.schema.streams, frame->stream, &device::Stream::id);
  bool const computed = stream != entry.cache.schema.streams.end() && !stream->source.empty();
  device::Schema const &schema = computed ? *entry.cache.spectrum_schema : entry.cache.schema;
  auto const result = held->second.process(frame, schema, entry.cache.settings_sequence, &memory);
  if(!result.has_value()) {
    // A frame layer 2 does not process still goes out corrected: a partial sweep must not show the raw levels.
    auto const corrected = held->second.correct(frame, schema);
    memory.last = measure::Memory::Slot{.frame = corrected.frame};
    if(!corrected.applied) {
      return nullptr;
    }
    nlohmann::json header{{"measure", {{"traces", nlohmann::json::array()}, {"markers", nlohmann::json::array()}}}};
    add_correction(held->second.settings(), corrected.warnings, header["measure"]);
    if(input_extra.is_object()) {
      header.update(input_extra);
    }
    return std::make_shared<std::string const>(device::encode_frame(*corrected.frame, entry.id, header));
  }
  // The stop on fail: a failing frame of a stream that asks for it stops the device's continuous run.
  if(auto const &limits = result->limits; limits.has_value() && !limits->passed && held->second.settings().stop_on_fail) {
    stop_continuous_run(entry, frame->stream, fail_reason(limits.value()));
  }
  // A client whose settings are still the defaults keeps its memory unprocessed: the lazy default processor exists so
  // the header carries the group delay, not to change what a store records.
  bool const configured = !(held->second.settings() == measure::Settings{});
  memory.last = measure::Memory::Slot{.frame = held->second.last_processed(), .processed = configured, .delay = result->delay};
  auto header = measure_header(result.value());
  if(result->corrected) {
    add_correction(held->second.settings(), result->correction_warnings, header["measure"]);
  }
  if(input_extra.is_object()) {
    header.update(input_extra);
  }
  return std::make_shared<std::string const>(device::encode_frame(*result->frame, entry.id, header));
}

// The stop on fail of one stream: writes `false` to the parameter tagged `spectrum.continuous`, the way the Stop
// button does, and does nothing when the device carries no writable boolean parameter of it or its value is false.
void DeviceManager::Impl::stop_continuous_run(DeviceEntry &entry, std::string const &stream, std::string const &reason) {
  if(entry.calibrating != nullptr) {
    return; // the frames are the calibration's standards
  }
  auto const parameter =
      std::ranges::find_if(entry.cache.schema.parameters, [](device::Parameter const &one) { return one.tag == "spectrum.continuous"; });
  if(parameter == entry.cache.schema.parameters.end() || parameter->access == device::Access::read || parameter->type != device::Type::boolean) {
    return;
  }
  auto const value = std::ranges::find_if(entry.cache.values, [&](auto const &one) { return one.first == parameter->id; });
  if(value == entry.cache.values.end() || !std::holds_alternative<bool>(value->second) || !std::get<bool>(value->second)) {
    return;
  }
  std::string const id = entry.id;
  device::Values changes;
  changes.emplace_back(parameter->id, device::Value{false});
  entry.runner->write(std::move(changes), [id, stream, reason](device::Result<device::WriteReport> const &result) {
    logging::server_log(result ? device::Level::info : device::Level::warning,
                        (result ? "" : "the write failed: ") + id + " " + stream + ": " + reason);
  });
}

} // namespace rfbench::server
