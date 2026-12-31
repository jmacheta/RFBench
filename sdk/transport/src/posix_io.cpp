#include "posix_io.hpp"

#include <algorithm>
#include <cerrno>
#include <limits>
#include <system_error>

#include <poll.h>
#include <unistd.h>

#include "read_until.hpp"

namespace rfbench::transport::posix {

std::unexpected<Error> system_error(std::string const &what) {
  int const code = errno;
  Status status = Status::failed;
  if(code == EBUSY || code == EWOULDBLOCK) { // EWOULDBLOCK: another program holds the flock
    status = Status::in_use;
  } else if(code == ENODEV || code == EIO || code == ENXIO || code == ECONNRESET || code == EPIPE) {
    status = Status::disconnected;
  }
  return std::unexpected{Error{.status = status, .message = what + ": " + std::generic_category().message(code)}};
}

std::unexpected<Error> connection_error(std::string const &what) {
  int const code = errno;
  auto error = system_error(what);
  if(code == ETIMEDOUT || code == ENOTCONN || code == EHOSTUNREACH || code == ENETUNREACH || code == ENETDOWN || code == ECONNABORTED) {
    error.error().status = Status::disconnected;
  }
  return error;
}

Result<bool> wait_for(int descriptor, short events, std::chrono::milliseconds timeout) {
  constexpr std::chrono::milliseconds longest{std::numeric_limits<int>::max()};
  auto const deadline = std::chrono::steady_clock::now() + std::min(timeout, longest); // a longer wait would overflow poll's int
  pollfd request{.fd = descriptor, .events = events, .revents = 0};
  int ready = 0;
  for(;;) {
    auto const left =
        std::max(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()), std::chrono::milliseconds{0});
    ready = ::poll(&request, 1, static_cast<int>(left.count()));
    if(ready >= 0 || errno != EINTR) {
      break; // only an interrupted poll is repeated
    }
  }
  if(ready < 0) {
    return system_error("poll");
  }
  auto const revents = static_cast<unsigned>(request.revents);
  auto const failure_events = static_cast<unsigned>(POLLERR) | static_cast<unsigned>(POLLHUP) | static_cast<unsigned>(POLLNVAL);
  if(ready > 0 && (revents & failure_events) != 0 && (revents & static_cast<unsigned>(events)) == 0) {
    return std::unexpected{Error{.status = Status::disconnected, .message = "the connection is gone"}};
  }
  return ready > 0;
}

Result<std::string> read_until(int descriptor, std::string &pending, std::string_view delimiter, std::chrono::milliseconds timeout) {
  return transport::read_until(
      [descriptor](std::span<char> buffer, std::chrono::milliseconds left) -> Result<std::size_t> {
        while(true) {
          auto const ready = wait_for(descriptor, POLLIN, left);
          if(!ready.has_value()) {
            return std::unexpected{ready.error()};
          }
          if(!ready.value()) {
            return 0;
          }
          ssize_t const count = ::read(descriptor, buffer.data(), buffer.size());
          if(count > 0) {
            return static_cast<std::size_t>(count);
          }
          if(count == 0) { // readable and empty: the other end hung up
            return std::unexpected{Error{.status = Status::disconnected, .message = "the connection was closed"}};
          }
          if(errno != EAGAIN && errno != EINTR) {
            return connection_error("read");
          }
        }
      },
      pending, delimiter, timeout);
}

} // namespace rfbench::transport::posix
