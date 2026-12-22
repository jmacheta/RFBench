// Fuzz target: the coefficient file parser. The first byte picks the port count and the announced point count.
#include "rfbench/plugins/librecal/librecal_device.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  if (size == 0) {
    return 0;
  }
  std::string const text(data + 1, data + size);
  std::ignore = rfbench::plugins::librecal::parse_coefficients(text, 1 + (data[0] & 1U), data[0] >> 1U);
  return 0;
}
