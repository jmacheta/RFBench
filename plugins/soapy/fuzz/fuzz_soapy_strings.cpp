// Fuzz target: the number and integer parsers of the driver's text (sensor values, setting strings). The first byte
// picks the parser, the rest is the text.
#include "soapy_internal.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>

using namespace rfbench::plugins::soapy;

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size); // the input as bytes of text
  if (size == 0) {
    return 0;
  }
  std::string const value = text.substr(1);
  if (data[0] % 2 == 0) {
    std::ignore = parse_number(value);
  } else {
    std::ignore = parse_int(value);
  }
  return 0;
}
