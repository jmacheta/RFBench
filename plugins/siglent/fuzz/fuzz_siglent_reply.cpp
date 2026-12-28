#include "rfbench/plugins/siglent/siglent_device.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <tuple>

using namespace rfbench::plugins::siglent;

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const reply(data, data + size);
  std::ignore = parse_siglent_identity(reply);
  std::ignore = parse_siglent_trace(reply);
  return 0;
}
