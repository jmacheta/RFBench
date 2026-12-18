// TcpSocket on POSIX: a non-blocking socket without Nagle's delay, poll for the timeouts.
#include <array>
#include <cerrno>
#include <chrono>
#include <memory>
#include <string>
#include <utility>

#include <netdb.h>
#include <netinet/in.h> // IPPROTO_TCP
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "posix_io.hpp"
#include "rfbench/transport/tcp_socket.hpp"

namespace rfbench::transport {

namespace {

constexpr std::chrono::milliseconds write_timeout{1000};

} // namespace

struct TcpSocket::Impl {
  int descriptor;
  std::string pending; // bytes read and not returned yet

  explicit Impl(int descriptor) : descriptor{descriptor} {}
  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  Impl(Impl &&) = delete;
  Impl &operator=(Impl &&) = delete;
  ~Impl() { ::close(descriptor); }
};

TcpSocket::TcpSocket(std::unique_ptr<Impl> impl) noexcept : impl{std::move(impl)} {}
TcpSocket::TcpSocket(TcpSocket &&other) noexcept = default;
TcpSocket &TcpSocket::operator=(TcpSocket &&other) noexcept = default;
TcpSocket::~TcpSocket() = default;

Result<TcpSocket> TcpSocket::connect(std::string const &host, std::uint16_t port, std::chrono::milliseconds timeout) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *found = nullptr;
  if(int const code = ::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found); code != 0) {
    return std::unexpected{Error{.status = Status::failed, .message = "cannot resolve " + host + ": " + ::gai_strerror(code)}};
  }
  std::unique_ptr<addrinfo, decltype(&::freeaddrinfo)> const addresses{found, ::freeaddrinfo};
  std::string const where = host + ":" + std::to_string(port);
  // Connects to one address in the time left; a host name can resolve to an IPv6 address the service does not listen on.
  auto const connect_to = [&where](addrinfo const &address, std::chrono::milliseconds left) -> Result<std::unique_ptr<Impl>> {
    int const descriptor = ::socket(address.ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if(descriptor < 0) {
      return posix::system_error("socket");
    }
    auto impl = std::make_unique<Impl>(descriptor); // closes the socket on every error return below
    int const nodelay = 1;
    if(::setsockopt(descriptor, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay)) != 0) {
      return posix::system_error("configure the connection to " + where);
    }
    if(::connect(descriptor, address.ai_addr, address.ai_addrlen) != 0) {
      if(errno != EINPROGRESS) {
        return posix::system_error("connect to " + where);
      }
      auto const ready = posix::wait_for(descriptor, POLLOUT, left);
      if(!ready.has_value()) {
        return std::unexpected{ready.error()};
      }
      if(!ready.value()) {
        return std::unexpected{Error{.status = Status::timeout, .message = where + " does not answer"}};
      }
      int code = 0;
      socklen_t size = sizeof(code);
      if(::getsockopt(descriptor, SOL_SOCKET, SO_ERROR, &code, &size) != 0 || code != 0) {
        errno = code;
        return posix::system_error("connect to " + where);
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
    ssize_t const written = ::send(impl->descriptor, data.data(), data.size(), MSG_NOSIGNAL); // a closed peer is an error, not SIGPIPE
    if(written >= 0) {
      data.remove_prefix(static_cast<std::size_t>(written));
    } else if(errno == EAGAIN || errno == EINTR) {
      auto const ready = posix::wait_for(impl->descriptor, POLLOUT, write_timeout);
      if(!ready.has_value()) {
        return std::unexpected{ready.error()};
      }
      if(!ready.value()) {
        return std::unexpected{Error{.status = Status::timeout, .message = "the connection does not accept data"}};
      }
    } else {
      return posix::system_error("send");
    }
  }
  return {};
}

Result<std::string> TcpSocket::read_until(std::string_view delimiter, std::chrono::milliseconds timeout) {
  return posix::read_until(impl->descriptor, impl->pending, delimiter, timeout);
}

void TcpSocket::discard_input() {
  impl->pending.clear();
  std::array<char, 4096> chunk{};
  while(::recv(impl->descriptor, chunk.data(), chunk.size(), MSG_DONTWAIT) > 0) { // a closed connection fails the next read anyway
  }
}

} // namespace rfbench::transport
