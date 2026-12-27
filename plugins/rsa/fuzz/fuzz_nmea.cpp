// One NMEA line per input.
#include "rsa_internal.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <tuple>

using namespace rfbench::plugins::rsa;

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size);
  std::string_view const line(text.data(), size);
  std::ignore = parse_gga(line);
  return 0;
}
