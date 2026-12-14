// The NMEA 0183 GGA sentence of the rsa plugin (doc/plugins/rsa.md §4 Position): the position the GNSS receiver reports in
// the message buffer of GNSS_GetNavMessageData.

#include "rsa_internal.hpp"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace rfbench::plugins::rsa {

namespace {

constexpr int max_quality = 8;
constexpr double minutes_per_degree = 60.0;
constexpr std::size_t talker_sentence_size = 5; // "GPGGA", "GNGGA", ...

// The fields of a sentence body, split at every comma (empty fields stay).
std::vector<std::string_view> split_fields(std::string_view body) {
  std::vector<std::string_view> fields;
  std::size_t begin = 0;
  for (;;) {
    std::size_t const end = body.find(',', begin);
    if (end == std::string_view::npos) {
      fields.push_back(body.substr(begin));
      return fields;
    }
    fields.push_back(body.substr(begin, end - begin));
    begin = end + 1;
  }
}

template <class Number> std::optional<Number> number_of(std::string_view field) {
  Number number{};
  auto const [end, error] = std::from_chars(field.data(), field.data() + field.size(), number);
  if (error != std::errc{} || end != field.data() + field.size()) {
    return std::nullopt;
  }
  return number;
}

// ddmm.mmmm (dddmm.mmmm) and its hemisphere letter as signed degrees, no value outside the axis's range.
std::optional<double> degrees_of(std::pair<std::string_view, std::string_view> const &field_and_hemisphere, double limit_deg, char positive,
                                 char negative) {
  auto const &[field, hemisphere] = field_and_hemisphere;
  auto const value = number_of<double>(field);
  if (!value.has_value() || hemisphere.size() != 1 || (hemisphere[0] != positive && hemisphere[0] != negative)) {
    return std::nullopt;
  }
  double const whole_degrees = std::floor(*value / 100.0);
  double const minutes = *value - (whole_degrees * 100.0);
  double const degrees = whole_degrees + (minutes / minutes_per_degree);
  if (*value < 0 || minutes >= minutes_per_degree || degrees > limit_deg) {
    return std::nullopt;
  }
  return hemisphere[0] == positive ? degrees : -degrees;
}

constexpr std::size_t gga_field_count = 10; // up to the altitude

} // namespace

std::optional<Gga> parse_gga(std::string_view line) {
  while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
    line.remove_suffix(1);
  }
  if (line.empty() || line.front() != '$') {
    return std::nullopt;
  }
  line.remove_prefix(1);
  std::string_view body = line;
  if (std::size_t const star = line.find('*'); star != std::string_view::npos) {
    body = line.substr(0, star);
    unsigned expected = 0;
    for (char const character : body) {
      expected ^= static_cast<unsigned char>(character);
    }
    std::string_view const digits = line.substr(star + 1); // two hexadecimal digits
    unsigned given = 0;
    auto const [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), given, 16);
    if (digits.size() != 2 || error != std::errc{} || end != digits.data() + digits.size() || given != expected) {
      return std::nullopt;
    }
  }
  auto const fields = split_fields(body);
  if (fields.size() < gga_field_count || fields[0].size() != talker_sentence_size || !fields[0].ends_with("GGA")) {
    return std::nullopt;
  }
  auto const quality = number_of<int>(fields[6]);
  if (!quality.has_value() || *quality < 0 || *quality > max_quality) {
    return std::nullopt;
  }
  Gga gga;
  gga.quality = *quality;
  if (*quality == 0) {
    return gga; // no fix: the coordinate fields are empty or stale
  }
  auto const latitude = degrees_of({fields[2], fields[3]}, max_latitude_deg, 'N', 'S');
  auto const longitude = degrees_of({fields[4], fields[5]}, max_longitude_deg, 'E', 'W');
  auto const satellites = number_of<int>(fields[7]);
  auto const altitude = number_of<double>(fields[9]);
  if (!latitude.has_value() || !longitude.has_value() || !satellites.has_value() || !altitude.has_value()) {
    return std::nullopt;
  }
  gga.latitude_deg = *latitude;
  gga.longitude_deg = *longitude;
  gga.satellites = *satellites;
  gga.altitude_m = *altitude;
  return gga;
}

} // namespace rfbench::plugins::rsa
