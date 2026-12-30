// The first byte picks the parser, the rest is the reply.
#include "esr_parse.hpp"
#include "rfbench/device/scpi_instrument.hpp"
#include "rfbench/plugins/esr/esr_device.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>

using namespace rfbench::plugins::esr;

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  if(size == 0) {
    return 0;
  }
  std::string const text(data, data + size);
  std::string_view const reply(text.data() + 1, size - 1);
  switch(data[0] % 4) {
  case 0:
    std::ignore = rfbench::device::scpi::parse_endpoint(reply);
    break;
  case 1:
    std::ignore = parse_esr_identity(reply);
    break;
  case 2:
    std::ignore = parse_esr_block(reply);
    break;
  default:
    std::ignore = parse_esr_list(reply);
    break;
  }
  return 0;
}
