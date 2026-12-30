// The first byte picks the parser, the rest is the reply.
#include "rfbench/plugins/tinysa/tinysa_device.hpp"
#include "tinysa_internal.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <tuple>

using namespace rfbench::plugins::tinysa;

namespace {

constexpr std::size_t decoder_count = 9;
enum class Decoder : std::uint8_t { trace, scan, unit, window, echo, range, channels, line, sized_scan };
constexpr std::size_t reply_points_modulus = 300;

} // namespace

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size);
  if(size == 0) {
    return 0;
  }
  std::string_view const reply(text.data() + 1, size - 1);
  switch(static_cast<Decoder>(data[0] % decoder_count)) {
  case Decoder::trace:
    std::ignore = parse_trace(reply);
    break;
  case Decoder::scan:
    // the point count is the reply length, so the block length check meets counts that match and that do not
    std::ignore = parse_scanraw(reply, static_cast<std::int64_t>(reply.size() % reply_points_modulus) + 1);
    break;
  case Decoder::unit:
    std::ignore = parse_with_unit(reply);
    break;
  case Decoder::window:
    std::ignore = parse_window(reply);
    break;
  case Decoder::echo:
    std::ignore = after_echo(reply, reply.substr(0, data[0] / decoder_count));
    break;
  case Decoder::range:
    std::ignore = parse_range(reply);
    break;
  case Decoder::channels:
    std::ignore = parse_channels(reply);
    break;
  case Decoder::line:
    std::ignore = value_line(reply);
    break;
  default:
    std::ignore = parse_scanraw(reply, static_cast<std::int64_t>(data[0]));
    break;
  }
  return 0;
}
