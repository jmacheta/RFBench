#include <array>
#include <cerrno>
#include <memory>
#include <string>
#include <system_error>

#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>

#include "posix_io.hpp"
#include "udp_platform.hpp"

namespace rfbench::transport {
namespace {

std::uint32_t ipv4_of(sockaddr const *address) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
  return address == nullptr ? 0 : ntohl(reinterpret_cast<sockaddr_in const *>(address)->sin_addr.s_addr);
}

} // namespace

std::vector<Ipv4Interface> ipv4_interfaces() {
  std::vector<Ipv4Interface> out;
  ifaddrs *found = nullptr;
  if(::getifaddrs(&found) != 0) {
    return out;
  }
  std::unique_ptr<ifaddrs, decltype(&::freeifaddrs)> const list{found, ::freeifaddrs};
  for(ifaddrs const *item = found; item != nullptr; item = item->ifa_next) {
    if(item->ifa_addr == nullptr || item->ifa_addr->sa_family != AF_INET || (item->ifa_flags & IFF_UP) == 0 ||
       (item->ifa_flags & IFF_LOOPBACK) != 0) {
      continue;
    }
    out.push_back(Ipv4Interface{.address = ipv4_of(item->ifa_addr),
                                .netmask = ipv4_of(item->ifa_netmask),
                                .broadcast = (item->ifa_flags & IFF_BROADCAST) != 0 ? ipv4_of(item->ifa_broadaddr) : 0});
  }
  return out;
}

namespace udp {

void start() {}

std::unexpected<Error> last_error(std::string const &what) { return posix::system_error(what); }

Result<Handle> open_datagram_socket() {
  int const descriptor = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if(descriptor < 0) {
    return posix::system_error("socket");
  }
  return descriptor;
}

void close_socket(Handle descriptor) { ::close(descriptor); }

bool set_option(Handle descriptor, int level, int name, void const *value, int size) {
  return ::setsockopt(descriptor, level, name, value, static_cast<socklen_t>(size)) == 0;
}

Result<std::optional<Datagram>> receive_one(Handle descriptor, std::chrono::milliseconds timeout) {
  auto const ready = posix::wait_for(descriptor, POLLIN, timeout);
  if(!ready.has_value()) {
    return std::unexpected{ready.error()};
  }
  if(!*ready) {
    return std::nullopt;
  }
  std::array<char, 512> buffer{};
  sockaddr_in from{};
  socklen_t size = sizeof(from);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
  ssize_t const length = ::recvfrom(descriptor, buffer.data(), buffer.size(), MSG_DONTWAIT, reinterpret_cast<sockaddr *>(&from), &size);
  if(length < 0) {
    if(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
      return std::nullopt;
    }
    return std::unexpected{Error{.status = Status::failed, .message = "cannot receive: " + std::system_category().message(errno)}};
  }
  return Datagram{
      .data = std::string(buffer.data(), static_cast<std::size_t>(length)), .address = ntohl(from.sin_addr.s_addr), .port = ntohs(from.sin_port)};
}

} // namespace udp
} // namespace rfbench::transport
