// Fuzz target: decode_frame on arbitrary bytes. A decoded frame holds x.count (× y.count) values per channel, and
// encoding it again gives a message that decodes to the same encoding.
#include "rfbench/device/json.hpp"

#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {

using rfbench::device::Axis;
using rfbench::device::Frame;
using rfbench::device::Grid;

std::uint64_t axis_size(Axis const &axis) {
  if(std::holds_alternative<Grid>(axis.points)) {
    return std::get<Grid>(axis.points).count;
  }
  return std::get<std::vector<double>>(axis.points).size();
}

// Aborts (a fuzzer finding) when a channel holds other than x.count (× y.count) values.
void check_channel_sizes(Frame const &frame) {
  auto const values = axis_size(frame.x) * (frame.y.has_value() ? axis_size(*frame.y) : 1U);
  for(auto const &channel : frame.channels) {
    auto const size = std::holds_alternative<std::vector<float>>(channel.data) ? std::get<std::vector<float>>(channel.data).size()
                                                                               : std::get<std::vector<std::complex<float>>>(channel.data).size();
    if(size != values) {
      std::abort();
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const text(data, data + size); // the input as bytes of text
  std::string_view const bytes(text.data(), size);
  auto const decoded = rfbench::device::decode_frame(bytes);
  if(!decoded.has_value()) {
    return 0;
  }
  check_channel_sizes(decoded->second);
  std::string const first = rfbench::device::encode_frame(decoded->second, decoded->first);
  auto const again = rfbench::device::decode_frame(first);
  if(!again.has_value()) {
    std::abort();
  }
  if(rfbench::device::encode_frame(again->second, again->first) != first) {
    std::abort();
  }
  return 0;
}
