#include "wire.hpp"

#include <cstring>
#include <utility>

#include "rfbench/device/json.hpp"

namespace rfbench::host {

bool Wire::send(Kind kind, std::string_view payload, std::chrono::milliseconds timeout) {
  if(payload.size() > max_message_bytes) {
    return false;
  }
  std::array<char, header_bytes> head{};
  auto const length = static_cast<std::uint32_t>(payload.size());
  std::memcpy(head.data(), &length, sizeof(length)); // both ends run on the same machine
  head[4] = static_cast<char>(kind);
  std::scoped_lock const lock{writing};
  return channel.write_all({head.data(), head.size()}, timeout).has_value() && channel.write_all(payload, timeout).has_value();
}

std::expected<std::optional<Message>, std::string> Wire::receive(std::chrono::milliseconds timeout) {
  while(true) {
    char *const target = in_payload ? payload.data() : header.data();
    std::size_t const wanted = in_payload ? payload.size() : header.size();
    if(received < wanted) {
      auto const count = channel.read_some({target + received, wanted - received}, timeout);
      if(!count.has_value()) {
        return std::unexpected(count.error().message);
      }
      if(*count == 0) {
        return std::nullopt;
      }
      received += *count;
      continue;
    }
    received = 0;
    if(!in_payload) {
      std::uint32_t length = 0;
      std::memcpy(&length, header.data(), sizeof(length));
      if(length > max_message_bytes || (header[4] != static_cast<char>(Kind::json) && header[4] != static_cast<char>(Kind::frame))) {
        return std::unexpected("a message of an unknown kind or beyond the limit");
      }
      payload.resize(length);
      in_payload = true;
      continue;
    }
    in_payload = false;
    return Message{.kind = static_cast<Kind>(header[4]), .payload = std::exchange(payload, {})};
  }
}

std::expected<nlohmann::json, std::string> parse(std::string const &payload) {
  if(!device::nested_too_deep(payload)) {
    auto parsed = nlohmann::json::parse(payload, nullptr, false);
    if(parsed.is_object()) {
      return parsed;
    }
  }
  return std::unexpected("a malformed message");
}

} // namespace rfbench::host
