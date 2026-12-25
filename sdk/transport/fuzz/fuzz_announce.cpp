// Fuzz target: the discovery packets, which arrive from anyone on the network.
#include "rfbench/transport/announce.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  std::string const packet(data, data + size);
  static_cast<void>(rfbench::transport::is_discovery_query(packet));
  if(auto const parsed = rfbench::transport::parse_announcement(packet); parsed.has_value()) {
    if(rfbench::transport::encode_announcement(*parsed) != packet) {
      std::abort(); // a packet that parses is exactly what its content encodes to
    }
  }
  return 0;
}
