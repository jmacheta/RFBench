// Fuzz target: the LibreVNA packet decoder over arbitrary bytes, fed in pieces of 1-16 bytes, and the payload parsers on
// every packet it returns. A decoded packet encodes again to a packet that decodes to the same type and payload.
#include "rfbench/plugins/librevna/librevna_protocol.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <tuple>
#include <vector>

using namespace rfbench::plugins::librevna;

namespace {

// Decodes the packet of its own encoding; aborts when the packet does not come back unchanged.
void check_round_trip(Packet const &packet) {
  auto const encoded = encode_packet(packet.type, packet.payload);
  if (!encoded.has_value()) {
    return;
  }
  PacketDecoder decoder;
  decoder.feed(*encoded);
  auto const again = decoder.next_packet();
  if (!again.has_value() || again->type != packet.type || again->payload != packet.payload) {
    std::abort();
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  if (size == 0) {
    return 0;
  }
  std::size_t const piece = 1 + (data[0] % 16);
  std::span<std::uint8_t const> const bytes(data + 1, size - 1);
  PacketDecoder decoder;
  for (std::size_t offset = 0; offset < bytes.size(); offset += piece) {
    decoder.feed(bytes.subspan(offset, std::min(piece, bytes.size() - offset)));
    while (auto const packet = decoder.next_packet()) {
      auto const payload = std::span<std::uint8_t const>(packet->payload);
      std::ignore = parse_device_info(payload);
      std::ignore = parse_device_status(payload);
      std::ignore = parse_vna_datapoint(payload);
      std::ignore = parse_spectrum_analyzer_result(payload);
      check_round_trip(*packet);
    }
  }
  return 0;
}
