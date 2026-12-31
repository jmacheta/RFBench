#ifndef RFBENCH_DEVICE_JSON_INTERNAL_HPP
#define RFBENCH_DEVICE_JSON_INTERNAL_HPP

#include <cmath>
#include <initializer_list>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/json.hpp"

// A missing field is its default, a wrong JSON type is invalid_argument.

namespace rfbench::device {

using std::views::enumerate;
using std::views::iota;

inline Error invalid(std::string message) { return Error{.code = Code::invalid_argument, .message = std::move(message), .id = ""}; }

constexpr std::string_view enum_name(Type type) {
  switch(type) {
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

constexpr std::string_view enum_name(Access access) {
  switch(access) {
  case Access::read:
    return "read";
  case Access::read_write:
    return "read_write";
  case Access::write:
    return "write";
  }
  return "read_write"; // unreachable: every Access is listed
}

constexpr std::string_view enum_name(StreamKind kind) {
  switch(kind) {
  case StreamKind::trace:
    return "trace";
  case StreamKind::iq:
    return "iq";
  case StreamKind::reading:
    return "reading";
  }
  return "trace"; // unreachable: every StreamKind is listed
}

// A number, or one of the three strings for NaN and the infinities.
inline Result<double> double_from_json(nlohmann::json const &json, std::string_view what) {
  if(json.is_number()) {
    return json.get<double>();
  }
  if(json.is_string()) {
    auto const text = json.get<std::string>();
    if(text == "nan") {
      return std::numeric_limits<double>::quiet_NaN();
    }
    if(text == "inf") {
      return std::numeric_limits<double>::infinity();
    }
    if(text == "-inf") {
      return -std::numeric_limits<double>::infinity();
    }
  }
  return std::unexpected(invalid(std::string(what) + R"( expects a number or "nan", "inf" or "-inf", found )" + std::string(json.type_name())));
}

// An axis and a range: a JSON number cannot hold NaN or an infinity, so they are written as null.
inline Result<double> finite_from_json(nlohmann::json const &json, std::string_view what) {
  auto value = double_from_json(json, what);
  if(value.has_value() && !std::isfinite(*value)) {
    return std::unexpected(invalid(std::string(what) + " is finite"));
  }
  return value;
}

inline Result<std::string> string_element(nlohmann::json const &item, std::string_view what) {
  if(!item.is_string()) {
    return std::unexpected(invalid(std::string(what) + " is a JSON string, found " + std::string(item.type_name())));
  }
  return item.get<std::string>();
}

// Each element of a JSON array, or the first error.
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

// Reads the fields of one JSON object and keeps the first error. A missing field leaves what `into` holds.
class FieldReader {
public:
  explicit FieldReader(nlohmann::json const &object) : object{&object} {
    if(!object.is_object()) {
      fail("a JSON object holds the fields, found " + std::string(object.type_name()));
    }
  }

  // nullptr when missing
  [[nodiscard]] nlohmann::json const *optional(std::string_view name) const {
    if(!object->is_object()) {
      return nullptr;
    }
    auto const found = object->find(name);
    return found == object->end() ? nullptr : &*found;
  }

  [[nodiscard]] nlohmann::json const *required(std::string_view name) {
    auto const *const found = optional(name);
    if(found == nullptr) {
      fail("a JSON object misses the field \"" + std::string(name) + "\"");
    }
    return found;
  }

  template <class T, class Into> void take(Result<T> result, Into &into) {
    if(result.has_value()) {
      into = std::move(*result);
    } else {
      keep(result.error());
    }
  }

  void read(std::string_view name, std::string &into) {
    if(auto const *const found = optional(name); found != nullptr) {
      if(found->is_string()) {
        into = found->get<std::string>();
      } else {
        wrong_type(name, "string", *found);
      }
    }
  }

  void read(std::string_view name, bool &into) {
    if(auto const *const found = optional(name); found != nullptr) {
      if(found->is_boolean()) {
        into = found->get<bool>();
      } else {
        wrong_type(name, "boolean", *found);
      }
    }
  }

  void read(std::string_view name, double &into) {
    if(auto const *const found = optional(name); found != nullptr) {
      take(finite_from_json(*found, "the field \"" + std::string(name) + "\""), into);
    }
  }

  // the C++ fields are uint64: the whole unsigned range
  void read(std::string_view name, std::uint64_t &into) {
    if(auto const *const found = optional(name); found != nullptr) {
      if(found->is_number_unsigned()) {
        into = found->get<std::uint64_t>();
      } else if(!found->is_number_integer()) {
        wrong_type(name, "integer", *found);
      } else if(found->get<std::int64_t>() < 0) {
        fail("the field \"" + std::string(name) + "\" is a non-negative JSON integer");
      } else {
        into = static_cast<std::uint64_t>(found->get<std::int64_t>());
      }
    }
  }

  template <class E> void read_enum(std::string_view name, E &into, std::initializer_list<E> all) {
    auto const *const found = optional(name);
    if(found == nullptr) {
      return;
    }
    if(!found->is_string()) {
      wrong_type(name, "string", *found);
      return;
    }
    for(E const value : all) {
      if(enum_name(value) == found->template get<std::string>()) {
        into = value;
        return;
      }
    }
    fail("an unknown " + std::string(name) + ": " + found->template get<std::string>());
  }

  template <class T, class F> void read_all(std::string_view name, std::vector<T> &into, F decode) {
    auto const *const found = optional(name);
    if(found == nullptr) {
      return;
    }
    if(!found->is_array()) {
      wrong_type(name, "array", *found);
      return;
    }
    take(array_elements<T>(*found, decode), into);
  }

  // the value, or the first error
  template <class T> [[nodiscard]] Result<T> finish(T value) const {
    if(error.has_value()) {
      return std::unexpected(*error);
    }
    return value;
  }

private:
  void keep(Error const &first) {
    if(!error.has_value()) {
      error = first;
    }
  }

  void fail(std::string message) { keep(invalid(std::move(message))); }

  void wrong_type(std::string_view name, std::string_view expected, nlohmann::json const &found) {
    fail("the field \"" + std::string(name) + "\" is a JSON " + std::string(expected) + ", found " + std::string(found.type_name()));
  }

  nlohmann::json const *object;
  std::optional<Error> error;
};

} // namespace rfbench::device

#endif
