#include <array>
#include <cerrno>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "posix_io.hpp"
#include "rfbench/transport/udp_socket.hpp"

namespace rfbench::transport {
namespace {

sockaddr_in socket_address(std::uint32_t address, std::uint16_t port) {
  sockaddr_in out{};
  out.sin_family = AF_INET;
  out.sin_port = htons(port);
  out.sin_addr.s_addr = htonl(address);
  return out;
}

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

std::optional<std::uint32_t> parse_ipv4(std::string const &text) {
  in_addr address{};
  if(::inet_pton(AF_INET, text.c_str(), &address) != 1) {
    return std::nullopt;
  }
  return ntohl(address.s_addr);
}

std::string format_ipv4(std::uint32_t address) {
  in_addr const network{.s_addr = htonl(address)};
  std::array<char, INET_ADDRSTRLEN> text{};
  return ::inet_ntop(AF_INET, &network, text.data(), text.size()) == nullptr ? std::string{} : std::string{text.data()};
}

std::string host_name() {
  std::array<char, 256> text{};
  return ::gethostname(text.data(), text.size() - 1) == 0 ? std::string{text.data()} : std::string{};
}

struct UdpSocket::Impl {
  int descriptor;
  explicit Impl(int descriptor) : descriptor{descriptor} {}
  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  Impl(Impl &&) = delete;
  Impl &operator=(Impl &&) = delete;
  ~Impl() { ::close(descriptor); }
};

UdpSocket::UdpSocket(std::unique_ptr<Impl> impl) noexcept : impl{std::move(impl)} {}
UdpSocket::UdpSocket(UdpSocket &&other) noexcept = default;
UdpSocket &UdpSocket::operator=(UdpSocket &&other) noexcept = default;
UdpSocket::~UdpSocket() = default;

Result<UdpSocket> UdpSocket::open(std::uint32_t address, std::uint16_t port) {
  int const descriptor = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if(descriptor < 0) {
    return posix::system_error("socket");
  }
  auto impl = std::make_unique<Impl>(descriptor);
  int const yes = 1;
  if(::setsockopt(descriptor, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) != 0 ||
     ::setsockopt(descriptor, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes)) != 0) {
    return posix::system_error("configure a UDP socket");
  }
  sockaddr_in const local = socket_address(address, port);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
  if(::bind(descriptor, reinterpret_cast<sockaddr const *>(&local), sizeof(local)) != 0) {
    return posix::system_error("bind UDP port " + std::to_string(port));
  }
  return UdpSocket{std::move(impl)};
}

std::uint16_t UdpSocket::port() const {
  sockaddr_in local{};
  socklen_t size = sizeof(local);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
  return ::getsockname(impl->descriptor, reinterpret_cast<sockaddr *>(&local), &size) == 0 ? ntohs(local.sin_port) : 0;
}

void UdpSocket::join(std::uint32_t group, std::uint32_t interface_address) {
  ip_mreq membership{};
  membership.imr_multiaddr.s_addr = htonl(group);
  membership.imr_interface.s_addr = htonl(interface_address);
  // an interface without multicast still hears broadcast
  static_cast<void>(::setsockopt(impl->descriptor, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership)));
}

void UdpSocket::multicast_from(std::uint32_t interface_address) {
  in_addr const address{.s_addr = htonl(interface_address)};
  static_cast<void>(::setsockopt(impl->descriptor, IPPROTO_IP, IP_MULTICAST_IF, &address, sizeof(address)));
}

bool UdpSocket::send_to(std::string_view data, std::uint32_t address, std::uint16_t port) {
  sockaddr_in const target = socket_address(address, port);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
  return ::sendto(impl->descriptor, data.data(), data.size(), MSG_NOSIGNAL, reinterpret_cast<sockaddr const *>(&target), sizeof(target)) ==
         static_cast<ssize_t>(data.size());
}

Result<std::optional<Datagram>> UdpSocket::receive(std::chrono::milliseconds timeout) {
  auto const ready = posix::wait_for(impl->descriptor, POLLIN, timeout);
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
  ssize_t const length = ::recvfrom(impl->descriptor, buffer.data(), buffer.size(), MSG_DONTWAIT, reinterpret_cast<sockaddr *>(&from), &size);
  if(length < 0) {
    if(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
      return std::nullopt;
    }
    return std::unexpected{Error{.status = Status::failed, .message = "cannot receive: " + std::system_category().message(errno)}};
  }
  return Datagram{
      .data = std::string(buffer.data(), static_cast<std::size_t>(length)), .address = ntohl(from.sin_addr.s_addr), .port = ntohs(from.sin_port)};
}

} // namespace rfbench::transport
