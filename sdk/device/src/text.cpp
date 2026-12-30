#include "rfbench/device/text.hpp"

#include <charconv>
#include <cmath>
#include <ranges>
#include <system_error>

namespace rfbench::device {

std::string_view trim(std::string_view text) {
  constexpr std::string_view blanks = " \t\r\n";
  auto const first = text.find_first_not_of(blanks);
  return first == std::string_view::npos ? std::string_view{} : text.substr(first, text.find_last_not_of(blanks) - first + 1);
}

std::vector<std::string_view> split(std::string_view text, char separator) {
  std::vector<std::string_view> parts;
  for(auto const part : std::views::split(text, separator)) {
    parts.push_back(trim(std::string_view{part.begin(), part.end()}));
  }
  return parts;
}

std::optional<double> parse_number(std::string_view text) {
  text = trim(text);
  if(text.starts_with('+')) {
    text.remove_prefix(1);
  }
  double number = 0;
  auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
  if(error != std::errc{} || end != text.data() + text.size() || !std::isfinite(number)) {
    return std::nullopt;
  }
  return number;
}

} // namespace rfbench::device
