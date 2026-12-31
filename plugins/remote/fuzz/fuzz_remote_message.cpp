// Lines of text, each a message of a remote server.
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
  while(!text.empty()) {
    auto const end = text.find('\n');
    auto const message = nlohmann::json::parse(text.substr(0, end), nullptr, false);
    text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    if(!message.is_object()) {
      continue;
    }
    std::ignore = mirror.apply(message);
    rfbench::device::Values changes; // the ids the answer names, so that its values are decoded
    if(auto const results = message.find("results"); results != message.end() && results->is_array()) {
      for(auto const &entry : *results) {
        changes.emplace_back(rfbench::plugins::remote::text_of(entry, "id"), rfbench::device::Value{});
      }
    }
    std::ignore = rfbench::plugins::remote::decode_report(message, changes, mirror.schema.parameters);
    std::ignore = rfbench::plugins::remote::decode_error(message);
  }
  return 0;
}
