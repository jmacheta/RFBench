// Fuzz target: parse_address on arbitrary text; a parsed address has a plugin and a locator.
#include "rfbench/device/device.hpp"

#include <cstddef>
#include <cstdlib>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size); // the input as bytes of text
  auto const parsed = rfbench::device::parse_address(text);
  if (parsed.has_value()) {
    if (parsed->plugin.empty() || parsed->locator.empty()) {
      std::abort();
    }
  }
  return 0;
}
