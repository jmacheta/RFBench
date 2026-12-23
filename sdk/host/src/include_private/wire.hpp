#ifndef RFBENCH_HOST_WIRE_HPP
#define RFBENCH_HOST_WIRE_HPP

// What the two processes send each other: [uint32 length][kind][payload], the payload a JSON object or a frame as
// device::encode_frame writes it. Each side treats the other as untrusted input.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "rfbench/transport/process.hpp"

namespace rfbench::host {

constexpr std::size_t max_message_bytes = 64U << 20U;
constexpr std::size_t header_bytes = 5; // the length and the kind
// How long the host waits for the sessions its driver closed; the server's patience with it follows from this.
constexpr std::chrono::milliseconds release_patience{30000};

struct Message {
  bool is_frame = false;
  std::string payload;
};

class Wire {
public:
  explicit Wire(transport::Channel channel) : channel(std::move(channel)) {}

  // May be called from any thread; false when the other end is gone or does not read.
  bool send(char kind, std::string_view payload, std::chrono::milliseconds timeout);
  bool send_json(nlohmann::json const &message, std::chrono::milliseconds timeout = std::chrono::milliseconds::max()) {
    return send('J', message.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace), timeout);
  }

  // The next whole message, waiting up to `timeout` whenever nothing has arrived; nullopt when none is complete yet; an
  // error when the other end is gone or broke the format. One thread only.
  std::expected<std::optional<Message>, std::string> receive(std::chrono::milliseconds timeout);

private:
  transport::Channel channel;
  std::mutex writing;
  std::array<char, header_bytes> header{};
  std::string payload;
  std::size_t received = 0; // of the header, then of the payload
  bool in_payload = false;
};

// The JSON object of a message; an error for anything else, or one nested too deep to walk.
std::expected<nlohmann::json, std::string> parse(std::string const &payload);

} // namespace rfbench::host

#endif
