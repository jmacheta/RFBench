// Fuzz target: the bytes of a Touchstone file.
#include "rfbench/measure/measure.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size);
  [[maybe_unused]] auto const parsed = rfbench::measure::parse_touchstone(text, 2);
  return 0;
}
