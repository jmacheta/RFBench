#include "read_until.hpp"

#include <algorithm>
#include <array>
#include <limits>

namespace rfbench::transport {

Result<std::string> read_until(ReadSome const &read_some, std::string &pending, std::string_view delimiter, std::chrono::milliseconds timeout) {
  constexpr std::chrono::milliseconds longest{std::numeric_limits<int>::max()}; // a longer one would overflow the clock
  auto const deadline = std::chrono::steady_clock::now() + std::min(timeout, longest);
  std::size_t searched = 0; // the bytes of pending that cannot start the delimiter
  auto const late = [&] {
    return std::unexpected{Error{.status = Status::timeout, .message = "no " + std::to_string(delimiter.size()) + "-byte delimiter in time"}};
  };
  while(true) {
    if(auto const found = pending.find(delimiter, searched); found != std::string::npos) {
      std::string reply = pending.substr(0, found + delimiter.size());
      pending.erase(0, reply.size());
      return reply;
    }
    searched = pending.size() >= delimiter.size() ? pending.size() - delimiter.size() + 1 : 0;
    auto const left =
        std::max(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()), std::chrono::milliseconds{0});
    std::array<char, 4096> chunk{};
    auto const count = read_some(chunk, left);
    if(!count.has_value()) {
      return std::unexpected{count.error()};
    }
    if(*count == 0) {
      return late();
    }
    pending.append(chunk.data(), *count);
    // also while bytes keep coming: without the delimiter they would hold the call for ever
    if(std::chrono::steady_clock::now() >= deadline && !pending.substr(searched).contains(delimiter)) {
      return late();
    }
  }
}

} // namespace rfbench::transport
