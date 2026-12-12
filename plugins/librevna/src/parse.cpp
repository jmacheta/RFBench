// The text of the GUI's replies: numbers, lists, the trace data of a sweep, and the tables of the GUI's modes and choices.

#include "librevna_internal.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <string>
#include <string_view>

namespace rfbench::plugins::librevna {

namespace {

constexpr std::string_view spaces = " \t\r\n";

} // namespace

std::string_view mode_command(Mode mode) {
  switch (mode) {
  case Mode::vna:
    return "VNA";
  case Mode::sa:
    return "SA";
  case Mode::gen:
    return "GEN";
  }
  return "";
}

std::string_view mode_id(Mode mode) {
  switch (mode) {
  case Mode::vna:
    return "network_analyzer";
  case Mode::sa:
    return "analyzer";
  case Mode::gen:
    return "generator";
  }
  return "";
}

std::string_view mode_prefix(Mode mode) { return mode == Mode::sa ? "SA" : "VNA"; }

std::optional<Mode> mode_from_command(std::string_view text) {
  for (Mode const mode : {Mode::vna, Mode::sa, Mode::gen}) {
    if (upper(text) == mode_command(mode)) {
      return mode;
    }
  }
  return std::nullopt;
}

std::optional<Mode> mode_from_id(std::string_view id) {
  for (Mode const mode : {Mode::vna, Mode::sa, Mode::gen}) {
    if (id == mode_id(mode)) {
      return mode;
    }
  }
  return std::nullopt;
}

Option const *option_by_id(std::span<Option const> options, std::string_view id) {
  auto const found = std::ranges::find(options, id, &Option::id);
  return found == options.end() ? nullptr : &*found;
}

Option const *option_by_word(std::span<Option const> options, std::string_view word) {
  auto const wanted = upper(trim(word));
  auto const found = std::ranges::find_if(options, [&](Option const &option) { return option.word == wanted; });
  return found == options.end() ? nullptr : &*found;
}

std::string_view trim(std::string_view text) {
  auto const first = text.find_first_not_of(spaces);
  if (first == std::string_view::npos) {
    return {};
  }
  return text.substr(first, text.find_last_not_of(spaces) - first + 1);
}

std::optional<double> parse_number(std::string_view text) {
  text = trim(text);
  double value = 0;
  auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value)) {
    return std::nullopt;
  }
  return value;
}

std::optional<bool> parse_bool(std::string_view text) {
  auto const word = upper(trim(text));
  if (word == "TRUE") {
    return true;
  }
  if (word == "FALSE") {
    return false;
  }
  return std::nullopt;
}

std::vector<std::string> split_list(std::string_view text) {
  std::vector<std::string> parts;
  text = trim(text);
  if (text.empty()) {
    return parts;
  }
  while (true) {
    auto const comma = text.find(',');
    parts.emplace_back(trim(text.substr(0, comma)));
    if (comma == std::string_view::npos) {
      return parts;
    }
    text.remove_prefix(comma + 1);
  }
}

std::string upper(std::string_view text) {
  std::string result{text};
  std::ranges::transform(result, result.begin(), [](unsigned char letter) { return static_cast<char>(std::toupper(letter)); });
  return result;
}

std::string lower(std::string_view text) {
  std::string result{text};
  std::ranges::transform(result, result.begin(), [](unsigned char letter) { return static_cast<char>(std::tolower(letter)); });
  return result;
}

std::string format_integer(double value) { return std::format("{}", std::llround(value)); }

std::string format_general(double value) { return std::format("{:g}", value); }

std::optional<double> number_of(device::Value const &value) {
  if (auto const *number = std::get_if<double>(&value); number != nullptr) {
    return *number;
  }
  if (auto const *integer = std::get_if<std::int64_t>(&value); integer != nullptr) {
    return static_cast<double>(*integer);
  }
  return std::nullopt;
}

std::optional<TracePoints> parse_trace_data(std::string_view text, std::size_t numbers) {
  TracePoints points;
  text = trim(text);
  while (!text.empty()) {
    if (!text.starts_with('[')) {
      return std::nullopt;
    }
    auto const close = text.find(']');
    if (close == std::string_view::npos) {
      return std::nullopt;
    }
    auto const fields = split_list(text.substr(1, close - 1));
    if (fields.size() != numbers) {
      return std::nullopt;
    }
    std::array<double, 3> values{};
    for (auto const &[index, field] : enumerate(fields)) {
      auto const number = parse_number(field);
      if (!number.has_value()) {
        return std::nullopt;
      }
      values.at(static_cast<std::size_t>(index)) = number.value();
    }
    points.frequency_hz.push_back(values.at(0));
    points.first.push_back(static_cast<float>(values.at(1)));
    if (numbers == 3) {
      points.second.push_back(static_cast<float>(values.at(2)));
    }
    text.remove_prefix(close + 1);
    if (text.starts_with(',')) {
      text.remove_prefix(1);
    } else if (!text.empty()) {
      return std::nullopt;
    }
  }
  return points;
}

} // namespace rfbench::plugins::librevna
