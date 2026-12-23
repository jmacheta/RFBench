// TcpSocket on Windows: a non-blocking Winsock socket without Nagle's delay, WSAPoll for the timeouts.
#include <algorithm>
#include <array>
#include <chrono>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#include <winsock2.h>
#include <ws2tcpip.h>

#include "rfbench/transport/tcp_socket.hpp"
#include "win32_io.hpp"

namespace rfbench::transport {

namespace {

constexpr std::chrono::milliseconds write_timeout{1000};

// Winsock is started once and lasts as long as the process.
void start_winsock() {
  static int const started = [] {
    WSADATA data{};
    return WSAStartup(MAKEWORD(2, 2), &data); // a failure shows in the first socket call
  }();
  static_cast<void>(started);
}

std::unexpected<Error> socket_error(std::string const &what, int code = WSAGetLastError()) {
  return win32::system_error(what, static_cast<unsigned long>(code));
}

// True when the socket is ready for `events`, false on a timeout.
[[nodiscard]] Result<bool> wait_for(SOCKET descriptor, short events, std::chrono::milliseconds timeout) {
  constexpr std::chrono::milliseconds longest{std::numeric_limits<int>::max()};
  WSAPOLLFD request{.fd = descriptor, .events = events, .revents = 0};
  int const ready = WSAPoll(&request, 1, static_cast<int>(std::clamp(timeout, std::chrono::milliseconds{0}, longest).count()));
  if(ready < 0) {
    return socket_error("poll");
  }
  if(ready > 0 && (request.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 && (request.revents & events) == 0) {
    return std::unexpected{Error{.status = Status::disconnected, .message = "the connection is gone"}};
  }
  return ready > 0;
}

} // namespace

struct TcpSocket::Impl {
  SOCKET descriptor;
  std::string pending; // bytes read and not returned yet

  explicit Impl(SOCKET descriptor) : descriptor{descriptor} {}
  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  Impl(Impl &&) = delete;
  Impl &operator=(Impl &&) = delete;
  ~Impl() { closesocket(descriptor); }
};

TcpSocket::TcpSocket(std::unique_ptr<Impl> impl) noexcept : impl{std::move(impl)} {}
TcpSocket::TcpSocket(TcpSocket &&other) noexcept = default;
TcpSocket &TcpSocket::operator=(TcpSocket &&other) noexcept = default;
TcpSocket::~TcpSocket() = default;

Result<TcpSocket> TcpSocket::connect(std::string const &host, std::uint16_t port, std::chrono::milliseconds timeout) {
  start_winsock();
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *found = nullptr;
  if(int const code = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found); code != 0) {
    return socket_error("cannot resolve " + host, code);
  }
  std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> const addresses{found, freeaddrinfo};
  std::string const where = host + ":" + std::to_string(port);
  // Connects to one address in the time left; a host name can resolve to an IPv6 address the service does not listen on.
  auto const connect_to = [&where](addrinfo const &address, std::chrono::milliseconds left) -> Result<std::unique_ptr<Impl>> {
    SOCKET const descriptor = socket(address.ai_family, SOCK_STREAM, IPPROTO_TCP);
    if(descriptor == INVALID_SOCKET) {
      return socket_error("socket");
    }
    auto impl = std::make_unique<Impl>(descriptor); // closes the socket on every error return below
    BOOL const nodelay = TRUE;
    u_long non_blocking = 1;
    if(ioctlsocket(descriptor, static_cast<long>(FIONBIO), &non_blocking) != 0 ||
       // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Winsock's signature
       setsockopt(descriptor, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char const *>(&nodelay), sizeof(nodelay)) != 0) {
      return socket_error("configure the connection to " + where);
    }
    if(::connect(descriptor, address.ai_addr, static_cast<int>(address.ai_addrlen)) != 0) {
      if(int const code = WSAGetLastError(); code != WSAEWOULDBLOCK) {
        return socket_error("connect to " + where, code);
      }
      auto const ready = wait_for(descriptor, POLLWRNORM, left);
      int code = 0;
      int size = sizeof(code);
      // a refused connection is POLLERR and POLLHUP, and its reason is SO_ERROR
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Winsock's signature
      if(getsockopt(descriptor, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&code), &size) != 0 || code != 0) {
        return socket_error("connect to " + where, code);
      }
      if(!ready.has_value()) {
        return std::unexpected{ready.error()};
      }
      if(!ready.value()) {
        return std::unexpected{Error{.status = Status::timeout, .message = where + " does not answer"}};
      }
    }
    return impl;
  };
  auto const deadline = std::chrono::steady_clock::now() + timeout;
  Result<std::unique_ptr<Impl>> connected = std::unexpected{Error{.status = Status::timeout, .message = where + " does not answer"}};
  for(addrinfo const *address = found; address != nullptr; address = address->ai_next) {
    auto const left = std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    if(left <= std::chrono::milliseconds::zero()) {
      break;
    }
    connected = connect_to(*address, left);
    if(connected.has_value()) {
      return TcpSocket{std::move(connected.value())};
    }
  }
  return std::unexpected{connected.error()};
}

Result<void> TcpSocket::write(std::string_view data) {
  while(!data.empty()) {
    int const written = send(impl->descriptor, data.data(), static_cast<int>(data.size()), 0);
    if(written >= 0) {
      data.remove_prefix(static_cast<std::size_t>(written));
    } else if(int const code = WSAGetLastError(); code == WSAEWOULDBLOCK) {
      auto const ready = wait_for(impl->descriptor, POLLWRNORM, write_timeout);
      if(!ready.has_value()) {
        return std::unexpected{ready.error()};
      }
      if(!ready.value()) {
        return std::unexpected{Error{.status = Status::timeout, .message = "the connection does not accept data"}};
      }
    } else {
      return socket_error("send", code);
    }
  }
  return {};
}

Result<std::string> TcpSocket::read_until(std::string_view delimiter, std::chrono::milliseconds timeout) {
  return win32::read_until(
      [this](std::span<char> buffer, std::chrono::milliseconds left) -> Result<std::size_t> {
        auto const ready = wait_for(impl->descriptor, POLLRDNORM, left);
        if(!ready.has_value()) {
          return std::unexpected{ready.error()};
        }
        if(!ready.value()) {
          return 0U;
        }
        int const count = recv(impl->descriptor, buffer.data(), static_cast<int>(buffer.size()), 0);
        if(count == 0) { // readable and empty: the other end hung up
          return std::unexpected{Error{.status = Status::disconnected, .message = "the connection was closed"}};
        }
        if(count < 0) {
          return socket_error("read");
        }
        return static_cast<std::size_t>(count);
      },
      impl->pending, delimiter, timeout);
}

void TcpSocket::discard_input() {
  impl->pending.clear();
  std::array<char, 4096> chunk{};
  while(recv(impl->descriptor, chunk.data(), static_cast<int>(chunk.size()), 0) > 0) { // a closed connection fails the next read anyway
  }
}

} // namespace rfbench::transport
