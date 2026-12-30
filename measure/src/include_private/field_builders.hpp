// How the fields of a description are written down.
#pragma once

#include <array>
#include <cstddef>
#include <string_view>

#include "rfbench/measure/measurements.hpp"

namespace rfbench::measure {

inline constexpr Field number(std::string_view id, std::string_view label, std::string_view unit) { return {.id = id, .label = label, .unit = unit}; }

inline constexpr Field optional(Field field) {
  field.optional = true;
  return field;
}

inline constexpr Field with_default(Field field, double value) {
  field.value = value;
  return field;
}

inline constexpr Field at_least(Field field, double min) {
  field.min = min;
  return field;
}

inline constexpr Field above(Field field, double limit) {
  field.above = limit;
  return field;
}

inline constexpr Field placed(Field field, double place) {
  field.default_at = place;
  return field;
}

inline constexpr Field wide(Field field, double share) {
  field.default_width = share;
  return field;
}

inline constexpr Field role(Field field, std::string_view name) {
  field.role = name;
  return field;
}

inline constexpr Field when(Field field, std::string_view other, std::string_view value) {
  field.when_field = other;
  field.when_value = value;
  return field;
}

template <std::size_t N> constexpr Field choice(std::string_view id, std::string_view label, std::array<Option, N> const &options) {
  return {.id = id, .label = label, .kind = FieldKind::choice, .choice = options.front().value, .options = options.data(), .option_count = N};
}

inline constexpr Field count(std::string_view id, std::string_view label, double min, double max, double value) {
  return {.id = id, .label = label, .kind = FieldKind::integer, .min = min, .max = max, .value = value};
}

struct Rows {
  std::size_t min = 0;
  std::size_t max = 0;
  std::string_view defaults;
};

template <std::size_t N> constexpr Field table(std::string_view id, std::string_view label, std::array<Field, N> const &columns, Rows rows) {
  return {.id = id,
          .label = label,
          .kind = FieldKind::table,
          .columns = columns.data(),
          .column_count = N,
          .min_rows = rows.min,
          .max_rows = rows.max,
          .default_rows = rows.defaults};
}

} // namespace rfbench::measure
