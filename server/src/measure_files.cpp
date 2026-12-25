// The limit, ripple and transducer files: one line, table or factor from its JSON or CSV, the files of a list, and their
// JSON and CSV exports.

#include <algorithm>
#include <array>
#include <format>
#include <sstream>

#include "measure_requests_internal.hpp"

namespace rfbench::server {
namespace {

// The protocol names of the limit line kinds and interpolations.
constexpr std::array<std::pair<std::string_view, measure::LimitKind>, 2> limit_kinds{{
    {"upper", measure::LimitKind::upper},
    {"lower", measure::LimitKind::lower},
}};
constexpr std::array<std::pair<std::string_view, measure::LimitInterp>, 2> limit_interps{{
    {"lin", measure::LimitInterp::lin},
    {"log", measure::LimitInterp::log},
}};

/**
 * Numbers separated by commas.
 *
 * @param row the text
 *
 * @return exactly N numbers, or nullopt for another count or a field that is no number
 */
template <std::size_t N> std::optional<std::array<double, N>> numbers_of(std::string_view row) {
  std::array<double, N> numbers{};
  for(auto const index : iota(std::size_t{0}, N)) {
    auto const comma = row.find(',');
    bool const last = index + 1 == N;
    if((!last && comma == std::string_view::npos) || !parse_number(last ? row : row.substr(0, comma), numbers[index])) {
      return std::nullopt;
    }
    row.remove_prefix(last ? row.size() : comma + 1);
  }
  return numbers;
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
 *
 * @return the line without an id, or why it is refused
 */
Parsed<measure::LimitSpec> parse_limit_csv(std::string const &text) {
  measure::LimitSpec line;
  std::vector<std::string> const rows = csv_rows(text);
  if(rows.empty() || !rows.front().starts_with("#")) {
    return std::unexpected("the CSV needs a header row");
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
    return std::unexpected("the CSV needs a header row");
  }
  auto const interp_found = lookup(limit_interps, interp);
  if(!interp_found.has_value()) {
    return std::unexpected("the CSV header's interp is not lin or log");
  }
  line.interp = interp_found.value();
  auto const kind_found = lookup(limit_kinds, kind);
  if(!kind_found.has_value()) {
    return std::unexpected("the CSV header's kind is not upper or lower");
  }
  line.kind = kind_found.value();
  auto const format_found = measure::s_format(format);
  if(!format_found.has_value()) {
    return std::unexpected("the CSV header's format is not logmag, phase, delay, swr, mag, re, im or unwrap");
  }
  line.format = format_found.value();
  if(rows.size() < 2 || rows[1] != "x,y") {
    return std::unexpected("the CSV row is not x,y");
  }
  for(auto it = rows.begin() + 2; it != rows.end(); ++it) {
    auto const point = numbers_of<2>(*it);
    if(!point.has_value()) {
      return std::unexpected("the CSV row is not x,y");
    }
    line.points.push_back(measure::LimitPoint{.x = (*point)[0], .y = (*point)[1]});
  }
  return line;
}

/**
 * One CSV ripple table: a `#` header row with the trace and the format, the `f1,f2,max` row and one row per band.
 *
 * @param text the file
 *
 * @return the table without an id, or why it is refused
 */
Parsed<measure::RippleTableSpec> parse_ripple_csv(std::string const &text) {
  measure::RippleTableSpec table;
  std::vector<std::string> const rows = csv_rows(text);
  if(rows.empty() || !rows.front().starts_with("#")) {
    return std::unexpected("the CSV needs a header row");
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
          return std::unexpected("the CSV header's trace is not within 1-12");
        }
        table.trace_no = static_cast<std::uint8_t>(number);
        has_trace = true;
      } else if(key == "format") {
        format = value;
      }
    }
  }
  if(!has_trace) {
    return std::unexpected("the CSV needs a header row");
  }
  auto const format_found = measure::s_format(format);
  if(!format_found.has_value()) {
    return std::unexpected("the CSV header's format is not logmag, phase, delay, swr, mag, re, im or unwrap");
  }
  table.format = format_found.value();
  if(rows.size() < 2 || rows[1] != "f1,f2,max") {
    return std::unexpected("the CSV row is not f1,f2,max");
  }
  for(auto it = rows.begin() + 2; it != rows.end(); ++it) {
    auto const band = numbers_of<3>(*it);
    if(!band.has_value()) {
      return std::unexpected("the CSV row is not f1,f2,max");
    }
    table.bands.push_back(measure::RippleBandSpec{.f1 = (*band)[0], .f2 = (*band)[1], .max = (*band)[2]});
  }
  return table;
}

/**
 * One CSV transducer factor; the header's `name=` takes the rest of its row.
 *
 * @param text the file
 *
 * @return the factor, or why it is refused
 */
Parsed<measure::TransducerSpec> parse_transducer_csv(std::string const &text) {
  measure::TransducerSpec factor;
  std::vector<std::string> const rows = csv_rows(text);
  if(rows.empty() || !rows.front().starts_with("#")) {
    return std::unexpected("the CSV needs a header row");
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
    return std::unexpected("the CSV header's kind is not loss, gain or antenna");
  }
  factor.kind = kind_found.value();
  if(rows.size() < 2 || rows[1] != "f,db") {
    return std::unexpected("the CSV row is not f,db");
  }
  for(auto it = rows.begin() + 2; it != rows.end(); ++it) {
    auto const point = numbers_of<2>(*it);
    if(!point.has_value()) {
      return std::unexpected("the CSV row is not f,db");
    }
    factor.points.push_back({.f = (*point)[0], .db = (*point)[1]});
  }
  return factor;
}

/**
 * Gives every imported spec without an id the lowest free one among the stream's specs and the imported ones.
 *
 * @param imported the imported specs, given their ids in place
 * @param existing the stream's specs the ids must stay free of
 * @param id the member that holds the id
 * @param prefix the id's prefix
 */
template <typename Spec>
void fill_free_ids(std::vector<Spec> &imported, std::vector<Spec> const &existing, std::string Spec::*id, std::string_view prefix) {
  auto const used = [&](std::string const &wanted) {
    return std::ranges::contains(existing, wanted, id) || std::ranges::contains(imported, wanted, id);
  };
  for(auto &spec : imported) {
    for(std::size_t number = 1; (spec.*id).empty(); ++number) {
      if(std::string free = std::string{prefix} + std::to_string(number); !used(free)) {
        spec.*id = std::move(free);
      }
    }
  }
}

// The specs of a file: a JSON object or an array of them when the first non-blank byte opens one, else one CSV.
template <typename Spec>
Parsed<std::vector<Spec>> parse_specs(std::string const &text, std::string_view scope, Parsed<Spec> (*from_json)(Fields const &),
                                      Parsed<Spec> (*from_csv)(std::string const &)) {
  std::vector<Spec> imported;
  auto const first = text.find_first_not_of(" \t\r\n");
  if(first == std::string::npos || (text[first] != '{' && text[first] != '[')) {
    auto spec = from_csv(text);
    if(!spec.has_value()) {
      return std::unexpected(std::move(spec.error()));
    }
    imported.push_back(std::move(*spec));
    return imported;
  }
  auto const json = nlohmann::json::parse(text, nullptr, false);
  if(json.is_discarded()) {
    return std::unexpected("the file is not JSON");
  }
  for(auto const &entry : json.is_array() ? json : nlohmann::json::array({json})) {
    auto spec = from_json({.json = entry, .scope = scope});
    if(!spec.has_value()) {
      return std::unexpected(std::move(spec.error()));
    }
    imported.push_back(std::move(*spec));
  }
  return imported;
}

} // namespace

Parsed<std::vector<measure::LimitSpec>> parse_file(std::string const &text, std::vector<measure::LimitSpec> const &existing) {
  auto imported = parse_specs<measure::LimitSpec>(text, "limits.", parse_limit, parse_limit_csv);
  if(imported.has_value()) {
    fill_free_ids(*imported, existing, &measure::LimitSpec::id, "L");
  }
  return imported;
}

Parsed<std::vector<measure::RippleTableSpec>> parse_file(std::string const &text, std::vector<measure::RippleTableSpec> const &existing) {
  auto imported = parse_specs<measure::RippleTableSpec>(text, "ripple.", parse_ripple, parse_ripple_csv);
  if(imported.has_value()) {
    fill_free_ids(*imported, existing, &measure::RippleTableSpec::id, "R");
  }
  return imported;
}

Parsed<std::vector<measure::TransducerSpec>> parse_file(std::string const &text, std::vector<measure::TransducerSpec> const &existing) {
  auto imported = parse_specs<measure::TransducerSpec>(text, "transducers.", parse_transducer, parse_transducer_csv);
  if(imported.has_value()) {
    fill_free_ids(*imported, existing, &measure::TransducerSpec::name, "T");
  }
  return imported;
}

/**
 * One limit line of a measure.set `limits` list or a limit file's JSON.
 *
 * @param json the line object
 *
 * @return the line, or why it is refused
 */
Parsed<measure::LimitSpec> parse_limit(Fields const &json) {
  measure::LimitSpec line;
  std::string kind;
  std::string interp = "lin";    // the absent field reads as its default
  std::string format = "logmag"; // the absent field reads as its default
  if(!json.is_object() || !read_string(json, "id", line.id) || !read_string(json, "kind", kind) || !read_string(json, "interp", interp) ||
     !read_string(json, "format", format) || !read_string(json, "name", line.name) || !read_string(json, "unit", line.unit) ||
     !read_string(json, "channel", line.channel) || !read_string(json, "reference", line.reference) || !read_bool(json, "relative", line.relative)) {
    return std::unexpected("a limit must be an object with the limit fields");
  }
  auto const kind_found = lookup(limit_kinds, kind);
  if(!kind_found.has_value()) {
    return std::unexpected("limit " + line.id + ": kind is not upper or lower");
  }
  line.kind = kind_found.value();
  auto const interp_found = lookup(limit_interps, interp);
  if(!interp_found.has_value()) {
    return std::unexpected("limit " + line.id + ": interp is not lin or log");
  }
  line.interp = interp_found.value();
  auto const format_found = measure::s_format(format);
  if(!format_found.has_value()) {
    return std::unexpected("limit " + line.id + ": format is not logmag, phase, delay, swr, mag, re, im or unwrap");
  }
  line.format = format_found.value();
  if(auto const points = json.find("points"); points != json.end()) {
    if(!points->is_array()) {
      return std::unexpected("limit " + line.id + ": points are not {x, y} numbers");
    }
    for(auto const &point : *points) {
      double point_x = 0;
      double point_y = 0;
      Fields const nested{.json = point, .scope = "limits.points."};
      if(!nested.is_object() || !nested.contains("x") || !nested.contains("y") || !read_number(nested, "x", point_x) ||
         !read_number(nested, "y", point_y)) {
        return std::unexpected("limit " + line.id + ": points are not {x, y} numbers");
      }
      line.points.push_back(measure::LimitPoint{.x = point_x, .y = point_y});
    }
  }
  if(auto const read = read_trace_no(json, "limit " + line.id, line.trace_no); !read.has_value()) {
    return std::unexpected(read.error());
  }
  return line;
}

/**
 * One ripple table of a measure.set `ripple` list or a ripple file's JSON.
 *
 * @param json the table object
 *
 * @return the table, or why it is refused
 */
Parsed<measure::RippleTableSpec> parse_ripple(Fields const &json) {
  measure::RippleTableSpec table;
  std::string format = "logmag"; // the absent field reads as its default
  if(!json.is_object() || !read_string(json, "id", table.id) || !read_string(json, "name", table.name) || !read_string(json, "format", format)) {
    return std::unexpected("a ripple table must be an object with the ripple table fields");
  }
  auto const format_found = measure::s_format(format);
  if(!format_found.has_value()) {
    return std::unexpected("ripple " + table.id + ": format is not logmag, phase, delay, swr, mag, re, im or unwrap");
  }
  table.format = format_found.value();
  if(auto const read = read_trace_no(json, "ripple " + table.id, table.trace_no); !read.has_value()) {
    return std::unexpected(read.error());
  }
  if(auto const bands = json.find("bands"); bands != json.end()) {
    if(!bands->is_array()) {
      return std::unexpected("ripple " + table.id + ": bands are not {f1, f2, max} numbers");
    }
    for(auto const &band : *bands) {
      double band_from = 0;
      double band_to = 0;
      double max = 0;
      Fields const nested{.json = band, .scope = "ripple.bands."};
      if(!nested.is_object() || !nested.contains("f1") || !nested.contains("f2") || !nested.contains("max") ||
         !read_number(nested, "f1", band_from) || !read_number(nested, "f2", band_to) || !read_number(nested, "max", max)) {
        return std::unexpected("ripple " + table.id + ": bands are not {f1, f2, max} numbers");
      }
      table.bands.push_back(measure::RippleBandSpec{.f1 = band_from, .f2 = band_to, .max = max});
    }
  }
  return table;
}

/**
 * One transducer factor of a measure.set `transducers` list or a factor file's JSON.
 *
 * @param json the factor object
 *
 * @return the factor, or why it is refused
 */
Parsed<measure::TransducerSpec> parse_transducer(Fields const &json) {
  measure::TransducerSpec factor;
  std::string kind;
  if(!json.is_object() || !read_string(json, "name", factor.name) || !read_string(json, "kind", kind) ||
     !read_bool(json, "enabled", factor.enabled)) {
    return std::unexpected("a transducer must be an object with the transducer fields");
  }
  auto const kind_found = lookup(transducer_kinds, kind);
  if(!kind_found.has_value()) {
    return std::unexpected("transducer " + factor.name + ": kind is not loss, gain or antenna");
  }
  factor.kind = kind_found.value();
  if(auto const points = json.find("points"); points != json.end()) {
    if(!points->is_array()) {
      return std::unexpected("transducer " + factor.name + ": points are not [Hz, dB] pairs");
    }
    for(auto const &point : *points) {
      if(!point.is_array() || point.size() != 2 || !point[0].is_number() || !point[1].is_number()) {
        return std::unexpected("transducer " + factor.name + ": points are not [Hz, dB] pairs");
      }
      factor.points.push_back(measure::TransducerPoint{.f = point[0].get<double>(), .db = point[1].get<double>()});
    }
  }
  return factor;
}

/**
 * The JSON of one limit line: its `measure.set` fields, as the `measure.limit.import` answer and the JSON export
 * carry it.
 *
 * @param line the line
 *
 * @return the object
 */
nlohmann::json file_json(measure::LimitSpec const &line) {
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
std::string file_csv(measure::LimitSpec const &line) {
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
 * The JSON of one ripple table: its `measure.set` fields, as the `measure.ripple.import` answer and the JSON export
 * carry it.
 *
 * @param table the table
 *
 * @return the object
 */
nlohmann::json file_json(measure::RippleTableSpec const &table) {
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
std::string file_csv(measure::RippleTableSpec const &table) {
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
 * The JSON of one transducer factor: its `measure.set` fields, as the import answer and the JSON export carry them.
 *
 * @param factor the factor
 *
 * @return the object
 */
nlohmann::json file_json(measure::TransducerSpec const &factor) {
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
std::string file_csv(measure::TransducerSpec const &factor) {
  std::string out = "# kind=" + kind_name(factor.kind) + " name=" + factor.name + "\nf,db\n";
  for(auto const &point : factor.points) {
    out += std::format("{},{}\n", point.f, point.db);
  }
  return out;
}

} // namespace rfbench::server
