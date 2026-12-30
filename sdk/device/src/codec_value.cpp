#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "json_internal.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/json.hpp"

namespace rfbench::device {
namespace {

// not in the alphabet
constexpr std::int8_t no_value = -1;

constexpr std::string_view base64_alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr std::uint32_t base64_bits = 6;
constexpr std::uint32_t base64_mask = 0x3FU;
constexpr std::uint32_t byte_bits = 8;
constexpr std::uint32_t byte_mask = 0xFFU;

void append_base64_char(std::string &out, std::uint32_t group, std::uint32_t shift) {
  out.push_back(base64_alphabet[(group >> shift) & base64_mask]);
}

std::string base64_encode(Bytes const &bytes) {
  std::string out;
  out.reserve(((bytes.size() + 2) / 3) * 4);
  std::size_t offset = 0;
  for(; offset + 3 <= bytes.size(); offset += 3) {
    auto const group = (static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(bytes[offset])) << 16U) |
                       (static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(bytes[offset + 1])) << 8U) |
                       static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(bytes[offset + 2]));
    append_base64_char(out, group, base64_bits * 3);
    append_base64_char(out, group, base64_bits * 2);
    append_base64_char(out, group, base64_bits);
    append_base64_char(out, group, 0);
  }
  auto const left = bytes.size() - offset;
  if(left == 1) {
    auto const group = static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(bytes[offset])) << 16U;
    append_base64_char(out, group, base64_bits * 3);
    append_base64_char(out, group, base64_bits * 2);
    out.append("==");
  } else if(left == 2) {
    auto const group = (static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(bytes[offset])) << 16U) |
                       (static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(bytes[offset + 1])) << 8U);
    append_base64_char(out, group, base64_bits * 3);
    append_base64_char(out, group, base64_bits * 2);
    append_base64_char(out, group, base64_bits);
    out.push_back('=');
  }
  return out;
}

Result<Bytes> base64_decode(std::string_view text) {
  if(text.size() % 4 != 0) {
    return std::unexpected(invalid("a base64 string has a length that is a multiple of 4"));
  }
  static constexpr auto reverse = [] {
    std::array<std::int8_t, 256> table{};
    table.fill(no_value);
    for(std::size_t index = 0; index < base64_alphabet.size(); ++index) {
      table[static_cast<unsigned char>(base64_alphabet[index])] = static_cast<std::int8_t>(index);
    }
    return table;
  }();
  std::size_t padding = 0;
  while(padding < 2 && padding < text.size() && text[text.size() - 1 - padding] == '=') {
    ++padding;
  }
  Bytes out;
  out.reserve(((text.size() / 4) * 3) - padding);
  std::uint32_t accumulator = 0;
  std::uint32_t bits = 0;
  for(auto const index : iota(std::size_t{0}, text.size() - padding)) {
    auto const value = reverse[static_cast<unsigned char>(text[index])];
    if(value == no_value) {
      return std::unexpected(invalid("a base64 string holds a character outside the alphabet"));
    }
    accumulator = (accumulator << base64_bits) | static_cast<std::uint32_t>(value);
    bits += base64_bits;
    if(bits >= byte_bits) {
      bits -= byte_bits;
      out.push_back(static_cast<std::byte>((accumulator >> bits) & byte_mask));
    }
  }
  return out;
}

// NaN and the infinities go as strings.
nlohmann::json double_to_json(double value) {
  if(std::isnan(value)) {
    return nlohmann::json("nan"); // NOLINT(modernize-return-braced-init-list): a braced list would build an array, not the string
  }
  if(std::isinf(value)) {
    // NOLINTNEXTLINE(modernize-return-braced-init-list): a braced list would build an array, not the string
    return nlohmann::json(value > 0 ? "inf" : "-inf");
  }
  return nlohmann::json(value); // NOLINT(modernize-return-braced-init-list): a braced list would build an array, not the number
}

// nlohmann stores a larger positive integer unsigned, and get<int64_t> would wrap it.
Result<std::int64_t> int64_from_json(nlohmann::json const &json, std::string_view what) {
  if(!json.is_number_integer()) {
    return std::unexpected(invalid(std::string(what) + " expects a JSON integer, found " + std::string(json.type_name())));
  }
  constexpr auto const max_int64 = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
  if(json.is_number_unsigned() && json.get<std::uint64_t>() > max_int64) {
    return std::unexpected(invalid(std::string(what) + " does not fit in 64 bits"));
  }
  return json.get<std::int64_t>();
}

nlohmann::json scalar_to_json(Scalar const &scalar) {
  return std::visit(
      []<class T>(T const &item) -> nlohmann::json {
        using Item = std::decay_t<T>;
        if constexpr(std::is_same_v<Item, std::monostate>) {
          return nlohmann::json{};
        } else if constexpr(std::is_same_v<Item, double>) {
          return double_to_json(item);
        } else {
          return nlohmann::json(item);
        }
      },
      scalar);
}

Result<Scalar> scalar_from_json(nlohmann::json const &json) {
  if(json.is_null()) {
    return Scalar{std::monostate{}};
  }
  if(json.is_boolean()) {
    return Scalar{json.get<bool>()};
  }
  if(json.is_number_integer()) {
    auto const value = int64_from_json(json, "a table cell");
    if(!value.has_value()) {
      return std::unexpected(value.error());
    }
    return Scalar{*value};
  }
  if(json.is_number_float()) {
    return Scalar{json.get<double>()};
  }
  if(json.is_string()) {
    return Scalar{json.get<std::string>()};
  }
  return std::unexpected(invalid("a table cell is a scalar, found " + std::string(json.type_name())));
}

nlohmann::json table_to_json(Table const &table) {
  nlohmann::json rows = nlohmann::json::array();
  for(auto const &row : table.rows) {
    nlohmann::json cells = nlohmann::json::array();
    for(auto const &cell : row) {
      cells.push_back(scalar_to_json(cell));
    }
    rows.push_back(std::move(cells));
  }
  return nlohmann::json{{"columns", table.columns}, {"rows", std::move(rows)}};
}

Result<Table> table_from_json(nlohmann::json const &json) {
  if(!json.is_object()) {
    return std::unexpected(invalid("a table is a JSON object with columns and rows, found " + std::string(json.type_name())));
  }
  Table table;
  auto const columns = json.find("columns");
  if(columns == json.end()) {
    return std::unexpected(invalid("a table misses the field \"columns\""));
  }
  if(!columns->is_array()) {
    return std::unexpected(invalid("a table's columns are a JSON array, found " + std::string(columns->type_name())));
  }
  for(auto const &column : *columns) {
    auto id = string_element(column, "a column id");
    if(!id.has_value()) {
      return std::unexpected(id.error());
    }
    table.columns.push_back(std::move(*id));
  }
  auto const rows = json.find("rows");
  if(rows == json.end()) {
    return std::unexpected(invalid("a table misses the field \"rows\""));
  }
  if(!rows->is_array()) {
    return std::unexpected(invalid("a table's rows are a JSON array, found " + std::string(rows->type_name())));
  }
  for(auto const &row : *rows) {
    if(!row.is_array()) {
      return std::unexpected(invalid("a table row is a JSON array, found " + std::string(row.type_name())));
    }
    if(row.size() != table.columns.size()) {
      return std::unexpected(invalid("a table row has another number of cells than columns"));
    }
    std::vector<Scalar> cells;
    cells.reserve(row.size());
    for(auto const &cell : row) {
      auto decoded = scalar_from_json(cell);
      if(!decoded.has_value()) {
        return std::unexpected(decoded.error());
      }
      cells.push_back(std::move(*decoded));
    }
    table.rows.push_back(std::move(cells));
  }
  return table;
}

template <class T, class Decode> Result<std::vector<T>> array_elements(nlohmann::json const &json, Decode decode) {
  std::vector<T> elements;
  elements.reserve(json.size());
  for(auto const &element : json) {
    auto value = decode(element);
    if(!value.has_value()) {
      return std::unexpected(value.error());
    }
    elements.push_back(std::move(*value));
  }
  return elements;
}

// Empty: a vector<double>; all integers: a vector<int64>; else a vector<double>.
Result<Value> untyped_array_from_json(nlohmann::json const &json) {
  if(json.empty()) {
    return Value{std::vector<double>{}};
  }
  bool all_integers = true;
  for(auto const &element : json) {
    if(!element.is_number()) {
      return std::unexpected(invalid("an array value holds numbers only, found " + std::string(element.type_name())));
    }
    all_integers = all_integers && element.is_number_integer();
  }
  if(all_integers) {
    auto integers = array_elements<std::int64_t>(json, [](nlohmann::json const &item) { return int64_from_json(item, "an array element"); });
    if(!integers.has_value()) {
      return std::unexpected(integers.error());
    }
    return Value{std::move(*integers)};
  }
  std::vector<double> doubles;
  doubles.reserve(json.size());
  for(auto const &element : json) {
    doubles.push_back(element.get<double>());
  }
  return Value{std::move(doubles)};
}

} // namespace

std::string_view enum_name(Code code) {
  switch(code) {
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

std::optional<Code> code_from_name(std::string_view name) {
  for(Code const code : {Code::invalid_argument, Code::unsupported, Code::busy, Code::timeout, Code::cancelled, Code::device_error,
                         Code::disconnected, Code::io_error}) {
    if(enum_name(code) == name) {
      return code;
    }
  }
  return std::nullopt;
}

std::string_view outcome_name(Outcome outcome) {
  switch(outcome) {
  case Outcome::applied:
    return "applied";
  case Outcome::coerced:
    return "coerced";
  case Outcome::rejected:
    return "rejected";
  }
  return "rejected"; // unreachable: every Outcome is listed
}

std::string json_text(nlohmann::json const &message) { return message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace); }

std::optional<Outcome> outcome_from_name(std::string_view name) {
  for(auto const outcome : {Outcome::applied, Outcome::coerced, Outcome::rejected}) {
    if(outcome_name(outcome) == name) {
      return outcome;
    }
  }
  return std::nullopt;
}

nlohmann::json to_json(Error const &error) {
  nlohmann::json out{{"code", std::string(enum_name(error.code))}, {"message", error.message}};
  if(!error.id.empty()) {
    out["target"] = error.id;
  }
  return out;
}

nlohmann::json to_json(Value const &value) {
  return std::visit(
      [](auto const &item) -> nlohmann::json {
        using Item = std::decay_t<decltype(item)>;
        if constexpr(std::is_same_v<Item, std::monostate>) {
          return nlohmann::json{};
        } else if constexpr(std::is_same_v<Item, bool> || std::is_same_v<Item, std::int64_t> || std::is_same_v<Item, std::string> ||
                            std::is_same_v<Item, std::vector<std::int64_t>>) {
          return nlohmann::json(item);
        } else if constexpr(std::is_same_v<Item, double>) {
          return double_to_json(item);
        } else if constexpr(std::is_same_v<Item, std::vector<double>>) {
          nlohmann::json out = nlohmann::json::array();
          for(auto const &element : item) {
            out.push_back(double_to_json(element));
          }
          return out;
        } else if constexpr(std::is_same_v<Item, Bytes>) {
          return nlohmann::json{{"base64", base64_encode(item)}};
        } else {
          return table_to_json(item);
        }
      },
      value);
}

Result<Value> value_from_json(nlohmann::json const &json, Type type) {
  if(json.is_null()) {
    return Value{std::monostate{}};
  }
  auto const wrong_type = [&json, type](std::string_view expected) {
    return invalid("a value of type " + std::string(enum_name(type)) + " expects " + std::string(expected) + ", found " +
                   std::string(json.type_name()));
  };
  switch(type) {
  case Type::boolean:
    if(!json.is_boolean()) {
      return std::unexpected(wrong_type("a JSON boolean"));
    }
    return Value{json.get<bool>()};
  case Type::integer: {
    auto const value = int64_from_json(json, "a value of type integer");
    if(!value.has_value()) {
      return std::unexpected(value.error());
    }
    return Value{*value};
  }
  case Type::real: {
    auto const value = double_from_json(json, "a value of type real");
    if(!value.has_value()) {
      return std::unexpected(value.error());
    }
    return Value{*value};
  }
  case Type::text:
  case Type::choice:
    if(!json.is_string()) {
      return std::unexpected(wrong_type("a JSON string"));
    }
    return Value{json.get<std::string>()};
  case Type::real_array: {
    if(!json.is_array()) {
      return std::unexpected(wrong_type("a JSON array of numbers"));
    }
    auto elements = array_elements<double>(json, [](nlohmann::json const &item) { return double_from_json(item, "a real_array element"); });
    if(!elements.has_value()) {
      return std::unexpected(elements.error());
    }
    return Value{std::move(*elements)};
  }
  case Type::integer_array: {
    if(!json.is_array()) {
      return std::unexpected(wrong_type("a JSON array of integers"));
    }
    auto elements = array_elements<std::int64_t>(json, [](nlohmann::json const &item) { return int64_from_json(item, "an integer_array element"); });
    if(!elements.has_value()) {
      return std::unexpected(elements.error());
    }
    return Value{std::move(*elements)};
  }
  case Type::bytes: {
    if(!json.is_object()) {
      return std::unexpected(wrong_type("a JSON object {\"base64\": ...}"));
    }
    auto const text = json.find("base64");
    if(text == json.end()) {
      return std::unexpected(invalid("a bytes value is an object with the field \"base64\""));
    }
    if(!text->is_string()) {
      return std::unexpected(wrong_type("a JSON object with the string field \"base64\""));
    }
    auto decoded = base64_decode(text->get<std::string>());
    if(!decoded.has_value()) {
      return std::unexpected(decoded.error());
    }
    return Value{std::move(*decoded)};
  }
  case Type::table: {
    auto table = table_from_json(json);
    if(!table.has_value()) {
      return std::unexpected(table.error());
    }
    return Value{std::move(*table)};
  }
  }
  return std::unexpected(wrong_type("a value")); // unreachable: every Type is listed
}

Result<Value> value_from_json(nlohmann::json const &json) {
  if(json.is_null()) {
    return Value{std::monostate{}};
  }
  if(json.is_boolean()) {
    return Value{json.get<bool>()};
  }
  if(json.is_number_integer()) {
    auto const value = int64_from_json(json, "a value");
    if(!value.has_value()) {
      return std::unexpected(value.error());
    }
    return Value{*value};
  }
  if(json.is_number_float()) {
    return Value{json.get<double>()};
  }
  if(json.is_string()) {
    return Value{json.get<std::string>()};
  }
  if(json.is_array()) {
    return untyped_array_from_json(json);
  }
  if(json.is_object()) {
    if(json.contains("base64")) {
      return value_from_json(json, Type::bytes);
    }
    if(json.contains("columns")) {
      return value_from_json(json, Type::table);
    }
    return std::unexpected(invalid("an object value is {\"base64\": ...} or a table"));
  }
  return std::unexpected(invalid("an unexpected JSON value"));
}

nlohmann::json to_json(Values const &values) {
  nlohmann::json out = nlohmann::json::object();
  for(auto const &[id, value] : values) {
    out[id] = to_json(value);
  }
  return out;
}

Result<Values> values_from_json(nlohmann::json const &json, std::vector<Parameter> const &parameters) {
  if(!json.is_object()) {
    return std::unexpected(invalid("values are a JSON object {id: value}, found " + std::string(json.type_name())));
  }
  Values values;
  for(auto const &[id, value] : json.items()) {
    Parameter const *const parameter = find_parameter(parameters, id);
    auto decoded = parameter != nullptr ? value_from_json(value, parameter->type) : value_from_json(value);
    if(!decoded.has_value()) {
      return std::unexpected(invalid("a value of " + id + " that does not decode: " + decoded.error().message));
    }
    values.emplace_back(id, std::move(*decoded));
  }
  return values;
}

bool nested_too_deep(std::string_view text) {
  constexpr int max_nesting = 32;
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  for(char const character : text) {
    if(in_string) {
      in_string = escaped || character != '"';
      escaped = !escaped && character == '\\';
    } else if(character == '"') {
      in_string = true;
    } else if(character == '[' || character == '{') {
      if(++depth > max_nesting) {
        return true;
      }
    } else if(character == ']' || character == '}') {
      --depth;
    }
  }
  return false;
}

Result<Values> values_from_json(nlohmann::json const &json) {
  if(!json.is_object()) {
    return std::unexpected(invalid("values are a JSON object {id: value}, found " + std::string(json.type_name())));
  }
  Values values;
  for(auto const &[id, value] : json.items()) {
    auto decoded = value_from_json(value);
    if(!decoded.has_value()) {
      return std::unexpected(decoded.error());
    }
    values.emplace_back(id, std::move(*decoded));
  }
  return values;
}

} // namespace rfbench::device
