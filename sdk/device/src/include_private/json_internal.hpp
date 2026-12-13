#ifndef RFBENCH_DEVICE_JSON_INTERNAL_HPP
#define RFBENCH_DEVICE_JSON_INTERNAL_HPP

#include <nlohmann/json.hpp>
#include <limits>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/json.hpp"

// What the three codec sources share: the error maker, the enum name of a parameter type and the field getters of the
// decoders (a missing field is its default, a wrong JSON type is invalid_argument).

namespace rfbench::device {

using std::views::enumerate;
using std::views::iota;

inline Error invalid(std::string message) {
  return Error{.code = Code::invalid_argument, .message = std::move(message), .id = ""};
}

// The JSON name of a parameter type; the decoders refuse any name they do not know.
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

inline Result<Type> type_from_name(std::string_view name) {
  for (auto type : {Type::boolean, Type::integer, Type::real, Type::text, Type::choice, Type::real_array, Type::integer_array,
                    Type::bytes, Type::table}) {
    if (enum_name(type) == name) {
      return type;
    }
  }
  return std::unexpected(invalid("an unknown parameter type: " + std::string(name)));
}

// A double as the protocol reads it: a number, or one of the three strings NaN and the infinities are written as.
inline Result<double> double_from_json(nlohmann::json const &json, std::string_view what) {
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
  return std::unexpected(invalid(std::string(what) + R"( expects a number or "nan", "inf" or "-inf", found )" +
                                 std::string(json.type_name())));
}

inline Result<std::string> string_element(nlohmann::json const &item, std::string_view what) {
  if (!item.is_string()) {
    return std::unexpected(invalid(std::string(what) + " is a JSON string, found " + std::string(item.type_name())));
  }
  return item.get<std::string>();
}

inline Result<nlohmann::json const *> field(nlohmann::json const &object, std::string_view name) {
  if (!object.is_object()) {
    return std::unexpected(invalid("a JSON object holds the fields, found " + std::string(object.type_name())));
  }
  auto const found = object.find(name);
  if (found == object.end()) {
    return nullptr;
  }
  return &*found;
}

inline Result<nlohmann::json const *> required_field(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if (!found.has_value()) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return std::unexpected(invalid("a JSON object misses the field \"" + std::string(name) + "\""));
  }
  return *found;
}

inline Result<std::string> field_string(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if (!found.has_value()) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return std::string{};
  }
  if (!(*found)->is_string()) {
    return std::unexpected(
        invalid("the field \"" + std::string(name) + "\" is a JSON string, found " + std::string((*found)->type_name())));
  }
  return (*found)->get<std::string>();
}

inline Result<bool> field_bool(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if (!found.has_value()) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return false;
  }
  if (!(*found)->is_boolean()) {
    return std::unexpected(
        invalid("the field \"" + std::string(name) + "\" is a JSON boolean, found " + std::string((*found)->type_name())));
  }
  return (*found)->get<bool>();
}

inline Result<double> field_double(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if (!found.has_value()) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return 0;
  }
  return double_from_json(**found, "the field \"" + std::string(name) + "\"");
}

inline Result<std::uint64_t> field_uint(nlohmann::json const &object, std::string_view name) {
  auto const found = field(object, name);
  if (!found.has_value()) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return 0;
  }
  if (!(*found)->is_number_integer()) {
    return std::unexpected(
        invalid("the field \"" + std::string(name) + "\" is a JSON integer, found " + std::string((*found)->type_name())));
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

template <class T, class F>
inline Result<std::vector<T>> field_array_of(nlohmann::json const &object, std::string_view name, F decode) {
  auto const found = field(object, name);
  if (!found.has_value()) {
    return std::unexpected(found.error());
  }
  if (*found == nullptr) {
    return std::vector<T>{};
  }
  if (!(*found)->is_array()) {
    return std::unexpected(
        invalid("the field \"" + std::string(name) + "\" is a JSON array, found " + std::string((*found)->type_name())));
  }
  std::vector<T> items;
  items.reserve((*found)->size());
  for (auto const &item : **found) {
    auto const decoded = decode(item);
    if (!decoded.has_value()) {
      return std::unexpected(decoded.error());
    }
    items.push_back(std::move(*decoded));
  }
  return items;
}

} // namespace rfbench::device

#endif
