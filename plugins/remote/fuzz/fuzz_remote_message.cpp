// Fuzz target: lines of text, each a message of a remote server, taken into the mirror of a relayed device and decoded
// as the answer of a write.
#include "remote_internal.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <tuple>

extern "C" int LLVMFuzzerTestOneInput(std::uint8_t const *data, std::size_t size) {
  rfbench::plugins::remote::Mirror mirror;
  mirror.device = "d";
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): libFuzzer hands over bytes
  std::string_view text{reinterpret_cast<char const *>(data), size};
  while (!text.empty()) {
    auto const end = text.find('\n');
    auto const message = nlohmann::json::parse(text.substr(0, end), nullptr, false);
    text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    if (!message.is_object()) {
      continue;
    }
    std::ignore = mirror.apply(message);
    std::ignore = rfbench::plugins::remote::decode_report(message, mirror.schema.parameters);
    std::ignore = rfbench::plugins::remote::decode_error(message);
  }
  return 0;
}
