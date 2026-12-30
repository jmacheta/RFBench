#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <string>
#include <string_view>

#include "json_internal.hpp"
#include "rfbench/device/json.hpp"

namespace rfbench::device {
namespace {

// "YYYY-MM-DDTHH:MM:SS.ffffffZ"
constexpr std::string_view layout = "0000-00-00T00:00:00";
constexpr std::size_t fraction_digits = 6;

[[nodiscard]] bool is_digit(char character) { return character >= '0' && character <= '9'; }

// The digits were checked before.
[[nodiscard]] unsigned number(std::string_view digits) {
  unsigned value = 0;
  std::from_chars(digits.data(), digits.data() + digits.size(), value);
  return value;
}

} // namespace

std::string format_iso_utc(std::chrono::system_clock::time_point const &time) {
  return std::format("{:%FT%T}Z", std::chrono::floor<std::chrono::microseconds>(time));
}

Result<std::chrono::system_clock::time_point> parse_iso_utc(std::string_view text) {
  auto const fail = [&text](std::string_view why) {
    return std::unexpected(invalid("a frame time is ISO 8601 UTC with microseconds (" + std::string(why) + "): " + std::string(text)));
  };
  if(text.size() <= layout.size() || text.back() != 'Z') {
    return fail("it must end in Z");
  }
  for(std::size_t i = 0; i < layout.size(); ++i) {
    if(layout[i] == '0' ? !is_digit(text[i]) : text[i] != layout[i]) {
      return fail("it is not YYYY-MM-DDTHH:MM:SS");
    }
  }
  std::chrono::year_month_day const date{std::chrono::year{static_cast<int>(number(text.substr(0, 4)))},
                                         std::chrono::month{number(text.substr(5, 2))}, std::chrono::day{number(text.substr(8, 2))}};
  std::chrono::hours const hour{number(text.substr(11, 2))};
  std::chrono::minutes const minute{number(text.substr(14, 2))};
  std::chrono::seconds const second{number(text.substr(17, 2))};
  if(!date.ok() || hour >= std::chrono::days{1} || minute >= std::chrono::hours{1} || second >= std::chrono::minutes{1}) {
    return fail("its date or time is out of range");
  }
  std::string_view rest = text.substr(layout.size(), text.size() - layout.size() - 1); // the fraction, if any
  std::int64_t micros = 0;
  if(!rest.empty()) {
    if(!rest.starts_with('.') || rest.size() < 2 || rest.size() > fraction_digits + 1) {
      return fail("the seconds are followed by neither a fraction of 1 to 6 digits nor Z");
    }
    rest.remove_prefix(1);
    for(std::size_t i = 0; i < fraction_digits; ++i) {
      char const digit = i < rest.size() ? rest[i] : '0';
      if(!is_digit(digit)) {
        return fail("the fraction holds more than digits");
      }
      micros = (micros * 10) + (digit - '0');
    }
  }
  // Seconds first: days and hours are 32-bit on Windows, and the minutes of a far year overflow them.
  auto const seconds = std::chrono::sys_seconds{std::chrono::sys_days{date}}.time_since_epoch() + hour + minute + second;
  // The system clock holds nanoseconds: a time that cannot convert without overflow is refused.
  constexpr std::int64_t nanos_max = std::numeric_limits<std::int64_t>::max();
  constexpr std::int64_t seconds_limit = nanos_max / std::nano::den;
  if(seconds.count() > seconds_limit || seconds.count() < -seconds_limit ||
     (seconds.count() == seconds_limit && micros * std::milli::den > nanos_max - (seconds_limit * std::nano::den))) {
    return fail("its year is outside the range the system clock can hold");
  }
  return std::chrono::system_clock::time_point{seconds + std::chrono::microseconds(micros)};
}

} // namespace rfbench::device
