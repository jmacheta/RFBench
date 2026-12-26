#include "rfbench/device/device.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size);
  auto const parsed = rfbench::device::parse_address(text);
  if(parsed.has_value()) {
    if(parsed->plugin.empty() || parsed->locator.empty()) {
      std::abort();
    }
  }
  return 0;
}
