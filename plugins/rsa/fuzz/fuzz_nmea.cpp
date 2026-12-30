// One NMEA line per input.
#include "nmea.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <tuple>

using namespace rfbench::plugins::rsa;

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size);
  std::string_view const line(text.data(), size);
  if(auto const gga = parse_gga(line); gga.has_value()) {
    bool const inside = std::isfinite(gga->altitude_m) && std::abs(gga->latitude_deg) <= max_latitude_deg &&
                        std::abs(gga->longitude_deg) <= max_longitude_deg && gga->satellites >= 0;
    if(!inside) {
      std::abort();
    }
  }
  return 0;
}
