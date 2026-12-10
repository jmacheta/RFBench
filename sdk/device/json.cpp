#include "rfbench/device/json.hpp"

#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>
#include <type_traits>

namespace rfbench::device {
namespace {

Error invalid(std::string message) {
  return Error{.code = Code::invalid_argument, .message = std::move(message), .id = ""};
}

// Marks a base64 character that is not in the alphabet.
constexpr std::int8_t no_value = -1;

// The JSON name of an enum value; the decoders refuse any name they do not know.
constexpr std::string_view enum_name(Type type) {
  switch (type) {
  case Type::boolean:
    return "boolean";
  case Type::integer:
    return "integer";
  case Type::real:
    return "real";
  case Type::text:
    return "text";
  case Type::choice:
    return "choice";
  case Type::real_array:
    return "real_array";
  case Type::integer_array:
    return "integer_array";
  case Type::bytes:
    return "bytes";
  case Type::table:
    return "table";
  }
  return "real"; // unreachable: every Type is listed
}

Result<Type> type_from_name(std::string_view name) {
  for (auto type : {Type::boolean, Type::integer, Type::real, Type::text, Type::choice, Type::real_array, Type::integer_array,
                    Type::bytes, Type::table}) {
    if (enum_name(type) == name) {
      return type;
    }
  }
  return std::unexpected(invalid("an unknown parameter type: " + std::string(name)));
}

constexpr std::string_view enum_name(Access access) {
  switch (access) {
  case Access::read:
    return "read";
  case Access::read_write:
    return "read_write";
  case Access::write:
    return "write";
  }
  return "read_write"; // unreachable: every Access is listed
}

Result<Access> access_from_name(std::string_view name) {
  for (auto access : {Access::read, Access::read_write, Access::write}) {
    if (enum_name(access) == name) {
      return access;
    }
  }
  return std::unexpected(invalid("an unknown parameter access: " + std::string(name)));
}

constexpr std::string_view enum_name(StreamKind kind) {
  switch (kind) {
  case StreamKind::trace:
    return "trace";
  case StreamKind::iq:
    return "iq";
  }
  return "trace"; // unreachable: every StreamKind is listed
}

Result<StreamKind> stream_kind_from_name(std::string_view name) {
  for (auto kind : {StreamKind::trace, StreamKind::iq}) {
    if (enum_name(kind) == name) {
      return kind;
    }
  }
  return std::unexpected(invalid("an unknown stream kind: " + std::string(name)));
}

constexpr std::string_view enum_name(Code code) {
  switch (code) {
  case Code::invalid_argument:
    return "invalid_argument";
  case Code::unsupported:
    return "unsupported";
  case Code::busy:
    return "busy";
  case Code::timeout:
    return "timeout";
  case Code::cancelled:
    return "cancelled";
  case Code::device_error:
    return "device_error";
  case Code::disconnected:
    return "disconnected";
  case Code::io_error:
    return "io_error";
  }
  return "invalid_argument"; // unreachable: every Code is listed
}

// Standard base64 with '=' padding; the decoder refuses anything outside the alphabet.
constexpr std::string_view base64_alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(Bytes const &bytes) {
  std::string out;
  out.reserve(((bytes.size() + 2) / 3) * 4);
  std::size_t i = 0;
  for (; i + 3 <= bytes.size(); i += 3) {
    auto const group = (static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(bytes[i])) << 16) |
                       (static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(bytes[i + 1])) << 8) |
                       static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(bytes[i + 2]));
    out.push_back(base64_alphabet[(group >> 18) & 0x3F]);
    out.push_back(base64_alphabet[(group >> 12) & 0x3F]);
    out.push_back(base64_alphabet[(group >> 6) & 0x3F]);
    out.push_back(base64_alphabet[group & 0x3F]);
  }
  auto const left = bytes.size() - i;
  if (left == 1) {
    auto const group = static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(bytes[i])) << 16;
    out.push_back(base64_alphabet[(group >> 18) & 0x3F]);
    out.push_back(base64_alphabet[(group >> 12) & 0x3F]);
    out.append("==");
  } else if (left == 2) {
    auto const group = (static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(bytes[i])) << 16) |
                       (static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(bytes[i + 1])) << 8);
    out.push_back(base64_alphabet[(group >> 18) & 0x3F]);
    out.push_back(base64_alphabet[(group >> 12) & 0x3F]);
    out.push_back(base64_alphabet[(group >> 6) & 0x3F]);
    out.push_back('=');
  }
  return out;
}

Result<Bytes> base64_decode(std::string_view text) {
  if (text.size() % 4 != 0) {
    return std::unexpected(invalid("a base64 string has a length that is a multiple of 4"));
  }
  static constexpr auto reverse = [] {
    std::array<std::int8_t, 256> table{};
    table.fill(no_value);
    for (std::size_t i = 0; i < base64_alphabet.size(); ++i) {
      table[static_cast<unsigned char>(base64_alphabet[i])] = static_cast<std::int8_t>(i);
    }
    return table;
  }();
  std::size_t padding = 0;
  while (padding < 2 && padding < text.size() && text[text.size() - 1 - padding] == '=') {
    ++padding;
  }
  Bytes out;
  out.reserve(text.size() / 4 * 3 - padding);
  std::uint32_t accumulator = 0;
  int bits = 0;
  for (std::size_t i = 0; i + padding < text.size(); ++i) {
    auto const value = reverse[static_cast<unsigned char>(text[i])];
    if (value == no_value) {
      return std::unexpected(invalid("a base64 string holds a character outside the alphabet"));
    }
    accumulator = (accumulator << 6) | static_cast<std::uint32_t>(value);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<std::byte>((accumulator >> bits) & 0xFF));
    }
  }
  return out;
}

// A double as the protocol writes it: a number that reads back as a double, NaN and the infinities as strings.
nlohmann::json double_to_json(double value) {
  if (std::isnan(value)) {
    return nlohmann::json("nan");
  }
  if (std::isinf(value)) {
    return nlohmann::json(value > 0 ? "inf" : "-inf");
  }
  return nlohmann::json(value);
}

Result<double> double_from_json(nlohmann::json const &json, std::string_view what) {
  if (json.is_number()) {
    return json.get<double>();
  }
  if (json.is_string()) {
    auto const text = json.get<std::string>();
    if (text == "nan") {
      return std::numeric_limits<double>::quiet_NaN();
    }
    if (text == "inf") {
      return std::numeric_limits<double>::infinity();
    }
    if (text == "-inf") {
      return -std::numeric_limits<double>::infinity();
    }
  }
  return std::unexpected(
      invalid(std::string(what) + " expects a number or \"nan\", \"inf\" or \"-inf\", found " + std::string(json.type_name())));
}

Result<std::string> string_element(nlohmann::json const &item, std::string_view what) {
  if (!item.is_string()) {
    return std::unexpected(invalid(std::string(what) + " is a JSON string, found " + std::string(item.type_name())));
  }
  return item.get<std::string>();
}

// A JSON integer that fits in std::int64_t; nlohmann stores a larger positive integer unsigned and get<int64_t> would wrap it.
Result<std::int64_t> int64_from_json(nlohmann::json const &json, std::string_view what) {
  if (!json.is_number_integer()) {
    return std::unexpected(invalid(std::string(what) + " expects a JSON integer, found " + std::string(json.type_name())));
  }
  constexpr auto const max_int64 = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
  if (json.is_number_unsigned() && json.get<std::uint64_t>() > max_int64) {
    return std::unexpected(invalid(std::string(what) + " does not fit in 64 bits"));
  }
  return json.get<std::int64_t>();
}

nlohmann::json scalar_to_json(Scalar const &scalar) {
  return std::visit([]<class T>(T const &item) -> nlohmann::json { return to_json(Value{item}); }, scalar);
}

Result<Scalar> scalar_from_json(nlohmann::json const &json) {
  if (json.is_null()) {
    return Scalar{std::monostate{}};
  }
  if (json.is_boolean()) {
    return Scalar{json.get<bool>()};
  }
  if (json.is_number_integer()) {
    auto const value = int64_from_json(json, "a table cell");
    if (!value) {
      return std::unexpected(value.error());
    }
    return Scalar{*value};
  }
  if (json.is_number_float()) {
    return Scalar{json.get<double>()};
  }
  if (json.is_string()) {
    return Scalar{json.get<std::string>()};
  }
  return std::unexpected(invalid("a table cell is a scalar, found " + std::string(json.type_name())));
}

nlohmann::json table_to_json(Table const &table) {
  nlohmann::json rows = nlohmann::json::array();
  for (auto const &row : table.rows) {
    nlohmann::json cells = nlohmann::json::array();
    for (auto const &cell : row) {
      cells.push_back(scalar_to_json(cell));
    }
    rows.push_back(std::move(cells));
  }
  return nlohmann::json{{"columns", table.columns}, {"rows", std::move(rows)}};
}

Result<Table> table_from_json(nlohmann::json const &json) {
  if (!json.is_object()) {
    return std::unexpected(invalid("a table is a JSON object with columns and rows, found " + std::string(json.type_name())));
  }
  Table table;
  auto const columns = json.find("columns");
  if (columns == json.end()) {
    return std::unexpected(invalid("a table misses the field \"columns\""));
  }
  if (!columns->is_array()) {
    return std::unexpected(invalid("a table's columns are a JSON array, found " + std::string(columns->type_name())));
  }
  for (auto const &column : *columns) {
    auto const id = string_element(column, "a column id");
    if (!id) {
      return std::unexpected(id.error());
    }
    table.columns.push_back(std::move(*id));
  }
  auto const rows = json.find("rows");
  if (rows == json.end()) {
    return std::unexpected(invalid("a table misses the field \"rows\""));
  }
  if (!rows->is_array()) {
    return std::unexpected(invalid("a table's rows are a JSON array, found " + std::string(rows->type_name())));
  }
  for (auto const &row : *rows) {
    if (!row.is_array()) {
      return std::unexpected(invalid("a table row is a JSON array, found " + std::string(row.type_name())));
    }
    std::vector<Scalar> cells;
    cells.reserve(row.size());
    for (auto const &cell : row) {
      auto const decoded = scalar_from_json(cell);
      if (!decoded) {
        return std::unexpected(decoded.error());
      }
      cells.push_back(std::move(*decoded));
    }
    table.rows.push_back(std::move(cells));
  }
  return table;
}

// The field getters of the decoders: a missing field is its default, a wrong JSON type is invalid_argument.
Result<nlohmann::json const *> field(nlohmann::json const &object, std::string_view name) {
  if (!object.is_object()) {
    return std::unexpected(invalid("a JSON object holds the fields, found " + std::string(object.type_name())));
  }
  auto const found = object.find(name);
  if (found == object.end()) {
    return nullptr;
  }
  return &*found;
}

Result<nlohmann::json const *> required_field(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if (!found) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return std::unexpected(invalid("a JSON object misses the field \"" + std::string(name) + "\""));
  }
  return *found;
}

Result<std::string> field_string(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if (!found) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return std::string{};
  }
  if (!(*found)->is_string()) {
    return std::unexpected(invalid("the field \"" + std::string(name) + "\" is a JSON string, found " + std::string((*found)->type_name())));
  }
  return (*found)->get<std::string>();
}

Result<bool> field_bool(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if (!found) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return false;
  }
  if (!(*found)->is_boolean()) {
    return std::unexpected(invalid("the field \"" + std::string(name) + "\" is a JSON boolean, found " + std::string((*found)->type_name())));
  }
  return (*found)->get<bool>();
}

Result<double> field_double(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if (!found) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return 0;
  }
  return double_from_json(**found, "the field \"" + std::string(name) + "\"");
}

Result<std::uint64_t> field_uint(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if (!found) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return 0;
  }
  if (!(*found)->is_number_integer()) {
    return std::unexpected(invalid("the field \"" + std::string(name) + "\" is a JSON integer, found " + std::string((*found)->type_name())));
  }
  if ((*found)->is_number_unsigned()) { // the C++ fields are uint64: take the whole unsigned range
    return (*found)->get<std::uint64_t>();
  }
  auto const value = (*found)->get<std::int64_t>();
  if (value < 0) {
    return std::unexpected(invalid("the field \"" + std::string(name) + "\" is a non-negative JSON integer"));
  }
  return static_cast<std::uint64_t>(value);
}

template <class T, class F> Result<std::vector<T>> field_array_of(nlohmann::json const &object, std::string_view name, F decode) {
  auto const found = field(object, name);
  if (!found) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return std::vector<T>{};
  }
  if (!(*found)->is_array()) {
    return std::unexpected(invalid("the field \"" + std::string(name) + "\" is a JSON array, found " + std::string((*found)->type_name())));
  }
  std::vector<T> items;
  items.reserve((*found)->size());
  for (auto const &item : **found) {
    auto const decoded = decode(item);
    if (!decoded) {
      return std::unexpected(decoded.error());
    }
    items.push_back(std::move(*decoded));
  }
  return items;
}

Result<Range> range_from_json(nlohmann::json const &json) {
  Range range;
  auto const min = field_double(json, "min");
  if (!min) {
    return std::unexpected(min.error());
  }
  auto const max = field_double(json, "max");
  if (!max) {
    return std::unexpected(max.error());
  }
  auto const step = field_double(json, "step");
  if (!step) {
    return std::unexpected(step.error());
  }
  range.min = *min;
  range.max = *max;
  range.step = *step;
  return range;
}

Result<Choice> choice_from_json(nlohmann::json const &json) {
  Choice choice;
  auto const id = field_string(json, "id");
  if (!id) {
    return std::unexpected(id.error());
  }
  auto const label = field_string(json, "label");
  if (!label) {
    return std::unexpected(label.error());
  }
  auto const tag_value = field_string(json, "tag_value");
  if (!tag_value) {
    return std::unexpected(tag_value.error());
  }
  choice.id = *id;
  choice.label = *label;
  choice.tag_value = *tag_value;
  return choice;
}

Result<Type> field_type(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if (!found) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return Type::real;
  }
  if (!(*found)->is_string()) {
    return std::unexpected(
        invalid("the field \"" + std::string(name) + "\" is a JSON string naming the type, found " + std::string((*found)->type_name())));
  }
  return type_from_name((*found)->get<std::string>());
}

Result<Access> field_access(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if (!found) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return Access::read_write;
  }
  if (!(*found)->is_string()) {
    return std::unexpected(
        invalid("the field \"" + std::string(name) + "\" is a JSON string naming the access, found " + std::string((*found)->type_name())));
  }
  return access_from_name((*found)->get<std::string>());
}

Result<StreamKind> field_stream_kind(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if (!found) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return StreamKind::trace;
  }
  if (!(*found)->is_string()) {
    return std::unexpected(
        invalid("the field \"" + std::string(name) + "\" is a JSON string naming the stream kind, found " + std::string((*found)->type_name())));
  }
  return stream_kind_from_name((*found)->get<std::string>());
}

Result<Parameter> parameter_from_json(nlohmann::json const &json) {
  Parameter parameter;
  auto const id = field_string(json, "id");
  if (!id) {
    return std::unexpected(id.error());
  }
  auto const label = field_string(json, "label");
  if (!label) {
    return std::unexpected(label.error());
  }
  auto const description = field_string(json, "description");
  if (!description) {
    return std::unexpected(description.error());
  }
  auto const type = field_type(json, "type");
  if (!type) {
    return std::unexpected(type.error());
  }
  auto const access = field_access(json, "access");
  if (!access) {
    return std::unexpected(access.error());
  }
  auto const unit = field_string(json, "unit");
  if (!unit) {
    return std::unexpected(unit.error());
  }
  auto const ranges = field_array_of<Range>(json, "ranges", range_from_json);
  if (!ranges) {
    return std::unexpected(ranges.error());
  }
  auto const allowed = field_array_of<double>(json, "allowed",
                                              [](nlohmann::json const &item) { return double_from_json(item, "an allowed value"); });
  if (!allowed) {
    return std::unexpected(allowed.error());
  }
  auto const choices = field_array_of<Choice>(json, "choices", choice_from_json);
  if (!choices) {
    return std::unexpected(choices.error());
  }
  auto const columns = field_array_of<std::string>(json, "columns",
                                                   [](nlohmann::json const &item) { return string_element(item, "a column id"); });
  if (!columns) {
    return std::unexpected(columns.error());
  }
  auto const shapes_data = field_bool(json, "shapes_data");
  if (!shapes_data) {
    return std::unexpected(shapes_data.error());
  }
  auto const tag = field_string(json, "tag");
  if (!tag) {
    return std::unexpected(tag.error());
  }
  auto const group = field_string(json, "group");
  if (!group) {
    return std::unexpected(group.error());
  }
  auto const auto_of = field_string(json, "auto_of");
  if (!auto_of) {
    return std::unexpected(auto_of.error());
  }
  auto const log_scale = field_bool(json, "log_scale");
  if (!log_scale) {
    return std::unexpected(log_scale.error());
  }
  parameter.id = *id;
  parameter.label = *label;
  parameter.description = *description;
  parameter.type = *type;
  parameter.access = *access;
  parameter.unit = *unit;
  parameter.ranges = std::move(*ranges);
  parameter.allowed = std::move(*allowed);
  parameter.choices = std::move(*choices);
  parameter.columns = std::move(*columns);
  parameter.shapes_data = *shapes_data;
  parameter.tag = *tag;
  parameter.group = *group;
  parameter.auto_of = *auto_of;
  parameter.log_scale = *log_scale;
  return parameter;
}

Result<Action> action_from_json(nlohmann::json const &json) {
  Action action;
  auto const id = field_string(json, "id");
  if (!id) {
    return std::unexpected(id.error());
  }
  auto const label = field_string(json, "label");
  if (!label) {
    return std::unexpected(label.error());
  }
  auto const description = field_string(json, "description");
  if (!description) {
    return std::unexpected(description.error());
  }
  auto const arguments = field_array_of<Parameter>(json, "arguments", parameter_from_json);
  if (!arguments) {
    return std::unexpected(arguments.error());
  }
  auto const results = field_array_of<Parameter>(json, "results", parameter_from_json);
  if (!results) {
    return std::unexpected(results.error());
  }
  auto const prompt = field_string(json, "prompt");
  if (!prompt) {
    return std::unexpected(prompt.error());
  }
  auto const long_running = field_bool(json, "long_running");
  if (!long_running) {
    return std::unexpected(long_running.error());
  }
  auto const cancellable = field_bool(json, "cancellable");
  if (!cancellable) {
    return std::unexpected(cancellable.error());
  }
  auto const tag = field_string(json, "tag");
  if (!tag) {
    return std::unexpected(tag.error());
  }
  auto const group = field_string(json, "group");
  if (!group) {
    return std::unexpected(group.error());
  }
  action.id = *id;
  action.label = *label;
  action.description = *description;
  action.arguments = std::move(*arguments);
  action.results = std::move(*results);
  action.prompt = *prompt;
  action.long_running = *long_running;
  action.cancellable = *cancellable;
  action.tag = *tag;
  action.group = *group;
  return action;
}

Result<Stream> stream_from_json(nlohmann::json const &json) {
  Stream stream;
  auto const id = field_string(json, "id");
  if (!id) {
    return std::unexpected(id.error());
  }
  auto const label = field_string(json, "label");
  if (!label) {
    return std::unexpected(label.error());
  }
  auto const kind = field_stream_kind(json, "kind");
  if (!kind) {
    return std::unexpected(kind.error());
  }
  auto const channels = field_array_of<Id>(json, "channels", [](nlohmann::json const &item) {
    return string_element(item, "a channel id");
  });
  if (!channels) {
    return std::unexpected(channels.error());
  }
  auto const group = field_string(json, "group");
  if (!group) {
    return std::unexpected(group.error());
  }
  stream.id = *id;
  stream.label = *label;
  stream.kind = *kind;
  stream.channels = std::move(*channels);
  stream.group = *group;
  return stream;
}

Result<Group> group_from_json(nlohmann::json const &json) {
  Group group;
  auto const id = field_string(json, "id");
  if (!id) {
    return std::unexpected(id.error());
  }
  auto const label = field_string(json, "label");
  if (!label) {
    return std::unexpected(label.error());
  }
  auto const parent = field_string(json, "parent");
  if (!parent) {
    return std::unexpected(parent.error());
  }
  group.id = *id;
  group.label = *label;
  group.parent = *parent;
  return group;
}

// Frame times: ISO 8601 UTC with microseconds, "2026-12-10T10:42:54.123456Z"; the civil-date arithmetic is Hinnant's.
std::string format_iso_utc(std::chrono::system_clock::time_point const &time) {
  auto const total_micros = std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count();
  auto const floor_div = [](std::int64_t value, std::int64_t divisor) {
    auto const quotient = value / divisor;
    return value % divisor != 0 && (value < 0) != (divisor < 0) ? quotient - 1 : quotient;
  };
  auto const days = floor_div(total_micros, 86400000000LL);
  auto const rest = total_micros - days * 86400000000LL; // [0, 86400 s) in microseconds
  std::int64_t year = 0;
  std::int64_t month = 0;
  std::int64_t day = 0;
  {
    auto const z = days + 719468;
    auto const era = floor_div(z, 146097);
    auto const day_of_era = z - era * 146097;
    auto const year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
    year = year_of_era + era * 400;
    auto const day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    auto const mp = (5 * day_of_year + 2) / 153;
    day = day_of_year - (153 * mp + 2) / 5 + 1;
    month = mp + (mp < 10 ? 3 : -9);
    year += month <= 2;
  }
  char text[96]; // wide enough for any int64 field, so snprintf cannot truncate
  std::snprintf(text, sizeof(text), "%04lld-%02lld-%02lldT%02lld:%02lld:%02lld.%06lldZ",
                static_cast<long long>(year), static_cast<long long>(month), static_cast<long long>(day),
                static_cast<long long>(rest / 3600000000LL), static_cast<long long>((rest / 60000000LL) % 60),
                static_cast<long long>((rest / 1000000LL) % 60), static_cast<long long>(rest % 1000000LL));
  return text;
}

std::int64_t days_from_civil(std::int64_t year, std::int64_t month, std::int64_t day) {
  year -= month <= 2;
  auto const era = (year >= 0 ? year : year - 399) / 400;
  auto const year_of_era = year - era * 400;
  auto const day_of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  auto const day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  return era * 146097 + day_of_era - 719468;
}

Result<std::chrono::system_clock::time_point> parse_iso_utc(std::string_view text) {
  auto const fail = [&text](std::string_view why) {
    return std::unexpected(invalid("a frame time is ISO 8601 UTC with microseconds (" + std::string(why) + "): " +
                                   std::string(text)));
  };
  if (text.size() < 20 || text.back() != 'Z') {
    return fail("it must end in Z");
  }
  auto const read_int = [&text, &fail](std::size_t pos, std::size_t width) -> Result<std::int64_t> {
    if (pos + width > text.size()) {
      return fail("it is too short");
    }
    std::int64_t value = 0;
    auto const [last, error] = std::from_chars(text.data() + static_cast<std::ptrdiff_t>(pos),
                                               text.data() + static_cast<std::ptrdiff_t>(pos + width), value);
    if (error != std::errc{} || last != text.data() + static_cast<std::ptrdiff_t>(pos + width)) {
      return fail("it holds a number where digits belong");
    }
    return value;
  };
  auto const year = read_int(0, 4);
  auto const month = read_int(5, 2);
  auto const day = read_int(8, 2);
  auto const hour = read_int(11, 2);
  auto const minute = read_int(14, 2);
  auto const second = read_int(17, 2);
  if (!year || !month || !day || !hour || !minute || !second) {
    return fail("its date or time is not a number");
  }
  if (*month < 1 || *month > 12 || *day < 1 || *day > 31 || *hour > 23 || *minute > 59 || *second > 59) {
    return fail("its date or time is out of range");
  }
  if (text[4] != '-' || text[7] != '-' || text[10] != 'T' || text[13] != ':' || text[16] != ':') {
    return fail("it is not YYYY-MM-DDTHH:MM:SS");
  }
  std::int64_t micros = 0;
  std::size_t pos = 19;
  if (text[pos] == '.') {
    ++pos;
    std::int64_t value = 0;
    std::size_t digits = 0;
    while (pos < text.size() - 1 && digits < 6 && text[pos] >= '0' && text[pos] <= '9') {
      value = value * 10 + (text[pos] - '0');
      ++pos;
      ++digits;
    }
    if (digits == 0) {
      return fail("the fraction holds no digits");
    }
    if (pos != text.size() - 1) {
      return fail("the fraction is not followed by Z");
    }
    static constexpr std::int64_t powers_of_ten[] = {1, 10, 100, 1000, 10000, 100000};
    micros = value * powers_of_ten[6 - digits];
  } else if (pos != text.size() - 1) {
    return fail("the seconds are not followed by Z");
  }
  auto const seconds = days_from_civil(*year, *month, *day) * 86400 + *hour * 3600 + *minute * 60 + *second;
  // The system clock holds nanoseconds: refuse a time whose seconds and fraction cannot convert without overflow.
  constexpr std::int64_t const nanos_max = std::numeric_limits<std::int64_t>::max();
  constexpr std::int64_t const seconds_limit = nanos_max / 1000000000LL;
  if (seconds > seconds_limit || seconds < -seconds_limit
      || (seconds == seconds_limit && micros * 1000LL > nanos_max - seconds_limit * 1000000000LL)) {
    return fail("its year is outside the range the system clock can hold");
  }
  return std::chrono::system_clock::time_point{std::chrono::seconds(seconds) + std::chrono::microseconds(micros)};
}

nlohmann::json axis_to_json(Axis const &axis) {
  nlohmann::json out;
  std::visit([&axis, &out](auto const &form) {
    using form_t = std::decay_t<decltype(form)>;
    if constexpr (std::is_same_v<form_t, Grid>) {
      out["start"] = form.start;
      out["stop"] = form.stop;
      out["count"] = form.count;
    } else {
      out["points"] = form;
    }
  }, axis.points);
  out["unit"] = axis.unit;
  return out;
}

Result<Axis> axis_from_json(nlohmann::json const &json) {
  if (!json.is_object()) {
    return std::unexpected(invalid("a frame axis is a JSON object with start/stop/count/unit or points/unit, found " +
                                   std::string(json.type_name())));
  }
  Axis axis;
  if (json.contains("start") && json.contains("stop")) { // both or neither: at("stop") alone would throw
    auto const start = double_from_json(json.at("start"), "an axis's start");
    if (!start) {
      return std::unexpected(start.error());
    }
    auto const stop = double_from_json(json.at("stop"), "an axis's stop");
    if (!stop) {
      return std::unexpected(stop.error());
    }
    auto const count = field_uint(json, "count");
    if (!count) {
      return std::unexpected(count.error());
    }
    if (*count > std::numeric_limits<std::uint32_t>::max()) {
      return std::unexpected(invalid("an axis count does not fit in 32 bits"));
    }
    axis.points = Grid{.start = *start, .stop = *stop, .count = static_cast<std::uint32_t>(*count)};
  } else if (json.contains("points")) {
    if (!json.at("points").is_array()) {
      return std::unexpected(invalid("an axis's points are a JSON array, found " + std::string(json.at("points").type_name())));
    }
    std::vector<double> points;
    points.reserve(json.at("points").size());
    for (auto const &point : json.at("points")) {
      auto const value = double_from_json(point, "an axis point");
      if (!value) {
        return std::unexpected(value.error());
      }
      points.push_back(*value);
    }
    axis.points = std::move(points);
  } else {
    return std::unexpected(invalid("a frame axis holds start/stop/count or points"));
  }
  auto const unit = field_string(json, "unit");
  if (!unit) {
    return std::unexpected(unit.error());
  }
  axis.unit = *unit;
  return axis;
}

std::uint64_t axis_count(Axis const &axis) {
  return std::visit([]<class T>(T const &form) -> std::uint64_t {
    if constexpr (std::is_same_v<T, Grid>) {
      return form.count;
    } else {
      return form.size();
    }
  }, axis.points);
}

void append_float32_le(std::string &out, float value) {
  auto const bits = std::bit_cast<std::uint32_t>(value);
  out.push_back(static_cast<char>(bits & 0xFF));
  out.push_back(static_cast<char>((bits >> 8) & 0xFF));
  out.push_back(static_cast<char>((bits >> 16) & 0xFF));
  out.push_back(static_cast<char>((bits >> 24) & 0xFF));
}

float read_float32_le(std::string_view bytes, std::size_t offset) {
  auto const bits = static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset])) |
                    (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 1])) << 8) |
                    (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 2])) << 16) |
                    (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 3])) << 24);
  return std::bit_cast<float>(bits);
}

nlohmann::json parameter_to_json(Parameter const &parameter) {
  nlohmann::json ranges = nlohmann::json::array();
  for (auto const &range : parameter.ranges) {
    ranges.push_back(nlohmann::json{{"min", range.min}, {"max", range.max}, {"step", range.step}});
  }
  nlohmann::json choices = nlohmann::json::array();
  for (auto const &choice : parameter.choices) {
    choices.push_back(nlohmann::json{{"id", choice.id}, {"label", choice.label}, {"tag_value", choice.tag_value}});
  }
  return nlohmann::json{
      {"id", parameter.id},
      {"label", parameter.label},
      {"description", parameter.description},
      {"type", std::string(enum_name(parameter.type))},
      {"access", std::string(enum_name(parameter.access))},
      {"unit", parameter.unit},
      {"ranges", std::move(ranges)},
      {"allowed", parameter.allowed},
      {"choices", std::move(choices)},
      {"columns", parameter.columns},
      {"shapes_data", parameter.shapes_data},
      {"tag", parameter.tag},
      {"group", parameter.group},
      {"auto_of", parameter.auto_of},
      {"log_scale", parameter.log_scale},
  };
}

} // namespace

nlohmann::json to_json(Value const &value) {
  return std::visit(
      [](auto const &item) -> nlohmann::json {
        using item_t = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<item_t, std::monostate>) {
          return nlohmann::json{};
        } else if constexpr (std::is_same_v<item_t, bool>) {
          return nlohmann::json(item);
        } else if constexpr (std::is_same_v<item_t, std::int64_t>) {
          return nlohmann::json(item);
        } else if constexpr (std::is_same_v<item_t, double>) {
          return double_to_json(item);
        } else if constexpr (std::is_same_v<item_t, std::string>) {
          return nlohmann::json(item);
        } else if constexpr (std::is_same_v<item_t, std::vector<double>>) {
          nlohmann::json out = nlohmann::json::array();
          for (auto const &element : item) {
            out.push_back(double_to_json(element));
          }
          return out;
        } else if constexpr (std::is_same_v<item_t, std::vector<std::int64_t>>) {
          return nlohmann::json(item);
        } else if constexpr (std::is_same_v<item_t, Bytes>) {
          return nlohmann::json{{"base64", base64_encode(item)}};
        } else {
          return table_to_json(item);
        }
      },
      value);
}

Result<Value> value_from_json(nlohmann::json const &json, Type type) {
  if (json.is_null()) {
    return Value{std::monostate{}};
  }
  auto const wrong_type = [&json, type](std::string_view expected) {
    return invalid("a value of type " + std::string(enum_name(type)) + " expects " + std::string(expected) + ", found " +
                   std::string(json.type_name()));
  };
  switch (type) {
  case Type::boolean:
    if (!json.is_boolean()) {
      return std::unexpected(wrong_type("a JSON boolean"));
    }
    return Value{json.get<bool>()};
  case Type::integer: {
    auto const value = int64_from_json(json, "a value of type integer");
    if (!value) {
      return std::unexpected(value.error());
    }
    return Value{*value};
  }
  case Type::real: {
    auto const value = double_from_json(json, "a value of type real");
    if (!value) {
      return std::unexpected(value.error());
    }
    return Value{*value};
  }
  case Type::text:
  case Type::choice:
    if (!json.is_string()) {
      return std::unexpected(wrong_type("a JSON string"));
    }
    return Value{json.get<std::string>()};
  case Type::real_array: {
    if (!json.is_array()) {
      return std::unexpected(wrong_type("a JSON array of numbers"));
    }
    std::vector<double> elements;
    elements.reserve(json.size());
    for (auto const &element : json) {
      auto const value = double_from_json(element, "a real_array element");
      if (!value) {
        return std::unexpected(value.error());
      }
      elements.push_back(*value);
    }
    return Value{std::move(elements)};
  }
  case Type::integer_array: {
    if (!json.is_array()) {
      return std::unexpected(wrong_type("a JSON array of integers"));
    }
    std::vector<std::int64_t> elements;
    elements.reserve(json.size());
    for (auto const &element : json) {
      auto const value = int64_from_json(element, "an integer_array element");
      if (!value) {
        return std::unexpected(value.error());
      }
      elements.push_back(*value);
    }
    return Value{std::move(elements)};
  }
  case Type::bytes: {
    if (!json.is_object()) {
      return std::unexpected(wrong_type("a JSON object {\"base64\": ...}"));
    }
    auto const text = json.find("base64");
    if (text == json.end()) {
      return std::unexpected(invalid("a bytes value is an object with the field \"base64\""));
    }
    if (!text->is_string()) {
      return std::unexpected(wrong_type("a JSON object with the string field \"base64\""));
    }
    auto const decoded = base64_decode(text->get<std::string>());
    if (!decoded) {
      return std::unexpected(decoded.error());
    }
    return Value{std::move(*decoded)};
  }
  case Type::table: {
    auto const table = table_from_json(json);
    if (!table) {
      return std::unexpected(table.error());
    }
    return Value{std::move(*table)};
  }
  }
  return std::unexpected(wrong_type("a value")); // unreachable: every Type is listed
}

Result<Value> value_from_json(nlohmann::json const &json) {
  if (json.is_null()) {
    return Value{std::monostate{}};
  }
  if (json.is_boolean()) {
    return Value{json.get<bool>()};
  }
  if (json.is_number_integer()) {
    auto const value = int64_from_json(json, "a value");
    if (!value) {
      return std::unexpected(value.error());
    }
    return Value{*value};
  }
  if (json.is_number_float()) {
    return Value{json.get<double>()};
  }
  if (json.is_string()) {
    return Value{json.get<std::string>()};
  }
  if (json.is_array()) {
    if (json.empty()) {
      return Value{std::vector<double>{}};
    }
    bool all_integers = true;
    for (auto const &element : json) {
      if (!element.is_number()) {
        return std::unexpected(invalid("an array value holds numbers only, found " + std::string(element.type_name())));
      }
      all_integers = all_integers && element.is_number_integer();
    }
    if (all_integers) {
      std::vector<std::int64_t> integers;
      integers.reserve(json.size());
      for (auto const &element : json) {
        auto const value = int64_from_json(element, "an array element");
        if (!value) {
          return std::unexpected(value.error());
        }
        integers.push_back(*value);
      }
      return Value{std::move(integers)};
    }
    std::vector<double> doubles;
    doubles.reserve(json.size());
    for (auto const &element : json) {
      doubles.push_back(element.get<double>());
    }
    return Value{std::move(doubles)};
  }
  if (json.is_object()) {
    if (json.contains("base64")) {
      return value_from_json(json, Type::bytes);
    }
    if (json.contains("columns")) {
      return value_from_json(json, Type::table);
    }
    return std::unexpected(invalid("an object value is {\"base64\": ...} or a table"));
  }
  return std::unexpected(invalid("an unexpected JSON value"));
}

nlohmann::json to_json(Values const &values) {
  nlohmann::json out = nlohmann::json::object();
  for (auto const &[id, value] : values) {
    out[id] = to_json(value);
  }
  return out;
}

Result<Values> values_from_json(nlohmann::json const &json) {
  if (!json.is_object()) {
    return std::unexpected(invalid("values are a JSON object {id: value}, found " + std::string(json.type_name())));
  }
  Values values;
  for (auto const &[id, value] : json.items()) {
    auto const decoded = value_from_json(value);
    if (!decoded) {
      return std::unexpected(decoded.error());
    }
    values.emplace_back(id, std::move(*decoded));
  }
  return values;
}

nlohmann::json to_json(Schema const &schema) {
  nlohmann::json groups = nlohmann::json::array();
  for (auto const &group : schema.groups) {
    groups.push_back(nlohmann::json{{"id", group.id}, {"label", group.label}, {"parent", group.parent}});
  }
  nlohmann::json parameters = nlohmann::json::array();
  for (auto const &parameter : schema.parameters) {
    parameters.push_back(parameter_to_json(parameter));
  }
  nlohmann::json actions = nlohmann::json::array();
  for (auto const &action : schema.actions) {
    nlohmann::json arguments = nlohmann::json::array();
    for (auto const &argument : action.arguments) {
      arguments.push_back(parameter_to_json(argument));
    }
    nlohmann::json results = nlohmann::json::array();
    for (auto const &result : action.results) {
      results.push_back(parameter_to_json(result));
    }
    actions.push_back(nlohmann::json{
        {"id", action.id},
        {"label", action.label},
        {"description", action.description},
        {"arguments", std::move(arguments)},
        {"results", std::move(results)},
        {"prompt", action.prompt},
        {"long_running", action.long_running},
        {"cancellable", action.cancellable},
        {"tag", action.tag},
        {"group", action.group},
    });
  }
  nlohmann::json streams = nlohmann::json::array();
  for (auto const &stream : schema.streams) {
    streams.push_back(
        nlohmann::json{{"id", stream.id}, {"label", stream.label}, {"kind", std::string(enum_name(stream.kind))},
                       {"channels", stream.channels}, {"group", stream.group}});
  }
  return nlohmann::json{
      {"device_label", schema.device_label},
      {"groups", std::move(groups)},
      {"parameters", std::move(parameters)},
      {"actions", std::move(actions)},
      {"streams", std::move(streams)},
  };
}

Result<Schema> schema_from_json(nlohmann::json const &json) {
  if (!json.is_object()) {
    return std::unexpected(invalid("a schema is a JSON object, found " + std::string(json.type_name())));
  }
  Schema schema;
  auto const device_label = field_string(json, "device_label");
  if (!device_label) {
    return std::unexpected(device_label.error());
  }
  auto const groups = field_array_of<Group>(json, "groups", group_from_json);
  if (!groups) {
    return std::unexpected(groups.error());
  }
  auto const parameters = field_array_of<Parameter>(json, "parameters", parameter_from_json);
  if (!parameters) {
    return std::unexpected(parameters.error());
  }
  auto const actions = field_array_of<Action>(json, "actions", action_from_json);
  if (!actions) {
    return std::unexpected(actions.error());
  }
  auto const streams = field_array_of<Stream>(json, "streams", stream_from_json);
  if (!streams) {
    return std::unexpected(streams.error());
  }
  schema.device_label = *device_label;
  schema.groups = std::move(*groups);
  schema.parameters = std::move(*parameters);
  schema.actions = std::move(*actions);
  schema.streams = std::move(*streams);
  return schema;
}

nlohmann::json to_json(Error const &error) {
  nlohmann::json out{{"code", std::string(enum_name(error.code))}, {"message", error.message}};
  if (!error.id.empty()) {
    out["target"] = error.id;
  }
  return out;
}

std::string encode_frame(Frame const &frame, std::string_view device) {
  nlohmann::json channels = nlohmann::json::array();
  for (auto const &channel : frame.channels) {
    channels.push_back(nlohmann::json{{"id", channel.id}, {"unit", channel.unit},
                                      {"complex", std::holds_alternative<std::vector<std::complex<float>>>(channel.data)}});
  }
  nlohmann::json header;
  header["device"] = std::string(device);
  header["stream"] = frame.stream;
  header["sequence"] = frame.sequence;
  header["settings_sequence"] = frame.settings_sequence;
  header["time_start"] = format_iso_utc(frame.time_start);
  header["time"] = format_iso_utc(frame.time);
  header["device_sweep_count"] =
      frame.device_sweep_count ? nlohmann::json(*frame.device_sweep_count) : nlohmann::json(nullptr);
  header["x"] = axis_to_json(frame.x);
  header["y"] = frame.y ? nlohmann::json(axis_to_json(*frame.y)) : nlohmann::json(nullptr);
  header["channels"] = std::move(channels);
  header["provenance"] = to_json(frame.provenance);
  header["info"] = to_json(frame.info);
  header["complete"] = frame.complete;
  header["gap"] = frame.gap;
  header["uncalibrated"] = frame.uncalibrated;
  header["overload"] = frame.overload;
  auto const text = header.dump();

  std::string message;
  auto const length = static_cast<std::uint32_t>(text.size());
  message.reserve(4 + text.size() + 3 + frame.channels.size() * axis_count(frame.x) * 8 + 8);
  for (std::uint32_t shift = 0; shift < 32; shift += 8) {
    message.push_back(static_cast<char>((length >> shift) & 0xFF));
  }
  message.append(text);
  message.append((4 - (length % 4)) % 4, '\0');
  for (auto const &channel : frame.channels) {
    std::visit(
        [&message](auto const &data) {
          using data_t = std::decay_t<decltype(data)>;
          if constexpr (std::is_same_v<data_t, std::vector<float>>) {
            for (auto const &value : data) {
              append_float32_le(message, value);
            }
          } else {
            for (auto const &value : data) {
              append_float32_le(message, value.real());
              append_float32_le(message, value.imag());
            }
          }
        },
        channel.data);
  }
  return message;
}

Result<std::pair<std::string, Frame>> decode_frame(std::string_view bytes) {
  if (bytes.size() < 4) {
    return std::unexpected(invalid("a frame message starts with a 4-byte little-endian header length"));
  }
  std::uint32_t length = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    length |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i])) << (8 * i);
  }
  if (static_cast<std::uint64_t>(4) + length > bytes.size()) {
    return std::unexpected(invalid("a frame message holds fewer bytes than its header length names"));
  }
  auto const header = nlohmann::json::parse(bytes.substr(4, length), nullptr, false);
  if (header.is_discarded() || !header.is_object()) {
    return std::unexpected(invalid("a frame header is a JSON object"));
  }

  Frame frame;
  auto const device = field_string(header, "device");
  if (!device) {
    return std::unexpected(device.error());
  }
  auto const stream = field_string(header, "stream");
  if (!stream) {
    return std::unexpected(stream.error());
  }
  auto const sequence = field_uint(header, "sequence");
  if (!sequence) {
    return std::unexpected(sequence.error());
  }
  auto const settings_sequence = field_uint(header, "settings_sequence");
  if (!settings_sequence) {
    return std::unexpected(settings_sequence.error());
  }
  auto const time_start_text = field_string(header, "time_start");
  if (!time_start_text) {
    return std::unexpected(time_start_text.error());
  }
  auto const time_text = field_string(header, "time");
  if (!time_text) {
    return std::unexpected(time_text.error());
  }
  auto const time_start = parse_iso_utc(*time_start_text);
  if (!time_start) {
    return std::unexpected(time_start.error());
  }
  auto const time = parse_iso_utc(*time_text);
  if (!time) {
    return std::unexpected(time.error());
  }
  auto const x_member = required_field(header, "x");
  if (!x_member) {
    return std::unexpected(x_member.error());
  }
  auto const x = axis_from_json(**x_member);
  if (!x) {
    return std::unexpected(x.error());
  }
  frame.x = std::move(*x);
  auto const y_member = required_field(header, "y");
  if (!y_member) {
    return std::unexpected(y_member.error());
  }
  if (!(*y_member)->is_null()) {
    auto const y = axis_from_json(**y_member);
    if (!y) {
      return std::unexpected(y.error());
    }
    frame.y = std::move(*y);
  }
  auto const channels_member = required_field(header, "channels");
  if (!channels_member) {
    return std::unexpected(channels_member.error());
  }
  if (!(*channels_member)->is_array()) {
    return std::unexpected(invalid("a frame's channels are a JSON array, found " + std::string((*channels_member)->type_name())));
  }
  std::vector<bool> complex_channels;
  for (auto const &channel : **channels_member) {
    if (!channel.is_object()) {
      return std::unexpected(
          invalid("a frame channel is a JSON object with id, unit and complex, found " + std::string(channel.type_name())));
    }
    auto const id = field_string(channel, "id");
    if (!id) {
      return std::unexpected(id.error());
    }
    auto const unit = field_string(channel, "unit");
    if (!unit) {
      return std::unexpected(unit.error());
    }
    auto const is_complex = field_bool(channel, "complex");
    if (!is_complex) {
      return std::unexpected(is_complex.error());
    }
    if (*is_complex) {
      frame.channels.push_back(Channel{.id = *id, .unit = *unit, .data = std::vector<std::complex<float>>{}});
    } else {
      frame.channels.push_back(Channel{.id = *id, .unit = *unit, .data = std::vector<float>{}});
    }
    complex_channels.push_back(*is_complex);
  }
  auto const provenance_member = required_field(header, "provenance");
  if (!provenance_member) {
    return std::unexpected(provenance_member.error());
  }
  auto const provenance = values_from_json(**provenance_member);
  if (!provenance) {
    return std::unexpected(provenance.error());
  }
  frame.provenance = std::move(*provenance);
  auto const info_member = required_field(header, "info");
  if (!info_member) {
    return std::unexpected(info_member.error());
  }
  auto const info = values_from_json(**info_member);
  if (!info) {
    return std::unexpected(info.error());
  }
  frame.info = std::move(*info);
  auto const complete = field_bool(header, "complete");
  if (!complete) {
    return std::unexpected(complete.error());
  }
  auto const gap = field_bool(header, "gap");
  if (!gap) {
    return std::unexpected(gap.error());
  }
  auto const uncalibrated = field_bool(header, "uncalibrated");
  if (!uncalibrated) {
    return std::unexpected(uncalibrated.error());
  }
  auto const overload = field_bool(header, "overload");
  if (!overload) {
    return std::unexpected(overload.error());
  }
  frame.complete = header.contains("complete") ? *complete : true; // missing: the C++ default, a frame that is whole
  frame.gap = *gap;
  frame.uncalibrated = *uncalibrated;
  frame.overload = *overload;
  frame.stream = *stream;
  frame.sequence = *sequence;
  frame.settings_sequence = *settings_sequence;
  frame.time_start = *time_start;
  frame.time = *time;
  auto const sweep_member = required_field(header, "device_sweep_count");
  if (!sweep_member) {
    return std::unexpected(sweep_member.error());
  }
  if (!(*sweep_member)->is_null()) {
    auto const count = field_uint(header, "device_sweep_count");
    if (!count) {
      return std::unexpected(count.error());
    }
    frame.device_sweep_count = *count;
  }

  auto const x_count = axis_count(frame.x);
  auto const y_count = frame.y ? axis_count(*frame.y) : 1;
  auto const pad = (4 - (length % 4)) % 4;
  auto const data_start = static_cast<std::size_t>(4) + length + pad;
  if (bytes.size() < data_start) {
    return std::unexpected(invalid("a frame message is truncated before its data"));
  }
  // The data size is checked against the message while it accumulates, so no product of the axis counts can wrap.
  auto const available = bytes.size() - data_start;
  constexpr std::uint64_t uint64_max = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t expected = 0;
  for (auto const is_complex : complex_channels) {
    if (x_count != 0 && y_count > uint64_max / x_count) {
      return std::unexpected(invalid("a frame's axis counts do not fit in 64 bits"));
    }
    auto const values = x_count * y_count;
    std::uint64_t const stride = is_complex ? 8 : 4;
    if (values > available / stride) {
      return std::unexpected(invalid("a frame holds fewer data bytes than its channels name"));
    }
    expected += values * stride;
    if (expected > available) {
      return std::unexpected(invalid("a frame holds more data bytes than the message carries"));
    }
  }
  if (expected != available) {
    return std::unexpected(invalid("a frame holds " + std::to_string(expected) + " data bytes, found " +
                                   std::to_string(available)));
  }
  std::size_t offset = data_start;
  for (std::size_t i = 0; i < frame.channels.size(); ++i) {
    auto const count = x_count * y_count;
    if (complex_channels[i]) {
      auto &data = std::get<std::vector<std::complex<float>>>(frame.channels[i].data);
      data.reserve(count);
      for (std::uint64_t n = 0; n < count; ++n) {
        data.emplace_back(read_float32_le(bytes, offset), read_float32_le(bytes, offset + 4));
        offset += 8;
      }
    } else {
      auto &data = std::get<std::vector<float>>(frame.channels[i].data);
      data.reserve(count);
      for (std::uint64_t n = 0; n < count; ++n) {
        data.push_back(read_float32_le(bytes, offset));
        offset += 4;
      }
    }
  }
  return std::pair<std::string, Frame>{*device, std::move(frame)};
}

} // namespace rfbench::device