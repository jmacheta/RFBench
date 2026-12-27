#include "rfbench/plugins/librevna/librevna_device.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size);
  auto const parsed = rfbench::plugins::librevna::parse_librevna_locator(text);
  if(parsed.has_value() && parsed->serial.empty()) {
    std::abort();
  }
  return 0;
}
