#ifndef RFBENCH_PLUGIN_RSA_NMEA_HPP
#define RFBENCH_PLUGIN_RSA_NMEA_HPP

#include <optional>
#include <string_view>

namespace rfbench::plugins::rsa {

constexpr double max_latitude_deg = 90.0;
constexpr double max_longitude_deg = 180.0;

// South and west are negative, the altitude is above mean sea level in m.
struct Gga {
  int quality = 0;
  double latitude_deg = 0;
  double longitude_deg = 0;
  double altitude_m = 0;
  int satellites = 0;
};

// Without the line end; no value for another sentence or a malformed one.
[[nodiscard]] std::optional<Gga> parse_gga(std::string_view line);

} // namespace rfbench::plugins::rsa

#endif
