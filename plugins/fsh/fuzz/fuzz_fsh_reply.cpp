// The first byte picks the parser, the rest is the reply.
#include "fsh_parse.hpp"
#include "rfbench/plugins/fsh/fsh_device.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>

using namespace rfbench::plugins::fsh;

namespace {

enum class Parser : std::uint8_t { settings, gps_state, gps_position, flags, trace, charge, catalog, real32_trace, nan_settings, nan_poll, count };

} // namespace

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size);
  if(size == 0) {
    return 0;
  }
  std::string_view const reply(text.data() + 1, size - 1);
  switch(static_cast<Parser>(data[0] % static_cast<std::uint8_t>(Parser::count))) {
  case Parser::settings:
    std::ignore = parse_fsh_settings(reply);
    break;
  case Parser::gps_state:
    std::ignore = parse_fsh_gps_state(reply);
    break;
  case Parser::gps_position:
    std::ignore = parse_fsh_gps_position(reply);
    break;
  case Parser::flags:
    std::ignore = fsh_flags(reply);
    break;
  case Parser::trace:
    std::ignore = parse_fsh_trace(reply);
    break;
  case Parser::charge:
    std::ignore = parse_fsh_charge(reply);
    break;
  case Parser::catalog:
    std::ignore = parse_fsh_transducer_catalog(reply);
    break;
  case Parser::real32_trace:
    std::ignore = parse_fsh_real32_trace(reply);
    break;
  case Parser::nan_settings:
    std::ignore = parse_fsh_nan_settings(reply);
    break;
  case Parser::nan_poll:
    std::ignore = parse_fsh_nan_poll(reply);
    break;
  case Parser::count:
    break;
  }
  return 0;
}
