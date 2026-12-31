#include <array>
#include <memory>
#include <string>
#include <utility>

#include "udp_platform.hpp"

namespace rfbench::transport {
namespace {

sockaddr_in socket_address(std::uint32_t address, std::uint16_t port) {
  sockaddr_in out{};
  out.sin_family = AF_INET;
  out.sin_port = htons(port);
  out.sin_addr.s_addr = htonl(address);
  return out;
}

} // namespace

std::optional<std::uint32_t> parse_ipv4(std::string const &text) {
  udp::start();
  in_addr address{};
  if(inet_pton(AF_INET, text.c_str(), &address) != 1) {
    return std::nullopt;
  }
  return ntohl(address.s_addr);
}

std::string format_ipv4(std::uint32_t address) {
  udp::start();
  in_addr network{};
  network.s_addr = htonl(address);
  std::array<char, INET_ADDRSTRLEN> text{};
  return inet_ntop(AF_INET, &network, text.data(), text.size()) == nullptr ? std::string{} : std::string{text.data()};
}

std::string host_name() {
  udp::start();
  std::array<char, 256> text{};
  return gethostname(text.data(), static_cast<udp::Size>(text.size() - 1)) == 0 ? std::string{text.data()} : std::string{};
}

struct UdpSocket::Impl {
  udp::Handle descriptor;
  explicit Impl(udp::Handle descriptor) : descriptor{descriptor} {}
  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  Impl(Impl &&) = delete;
  Impl &operator=(Impl &&) = delete;
  ~Impl() { udp::close_socket(descriptor); }
};

UdpSocket::UdpSocket(std::unique_ptr<Impl> impl) noexcept : impl{std::move(impl)} {}
UdpSocket::UdpSocket(UdpSocket &&other) noexcept = default;
UdpSocket &UdpSocket::operator=(UdpSocket &&other) noexcept = default;
UdpSocket::~UdpSocket() = default;

Result<UdpSocket> UdpSocket::open(std::uint32_t address, std::uint16_t port) {
  udp::start();
  auto const descriptor = udp::open_datagram_socket();
  if(!descriptor.has_value()) {
    return std::unexpected{descriptor.error()};
  }
  auto impl = std::make_unique<Impl>(*descriptor);
  int const yes = 1;
  if(!udp::set_option(*descriptor, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) ||
     !udp::set_option(*descriptor, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes))) {
    return udp::last_error("configure a UDP socket");
  }
  sockaddr_in const local = socket_address(address, port);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
  if(bind(*descriptor, reinterpret_cast<sockaddr const *>(&local), sizeof(local)) != 0) {
    return udp::last_error("bind UDP port " + std::to_string(port));
  }
  return UdpSocket{std::move(impl)};
}

std::uint16_t UdpSocket::port() const {
  sockaddr_in local{};
  udp::AddressSize size = sizeof(local);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
  return getsockname(impl->descriptor, reinterpret_cast<sockaddr *>(&local), &size) == 0 ? ntohs(local.sin_port) : 0;
}

void UdpSocket::join(std::uint32_t group, std::uint32_t interface_address) {
  ip_mreq membership{};
  membership.imr_multiaddr.s_addr = htonl(group);
  membership.imr_interface.s_addr = htonl(interface_address);
  // an interface without multicast still hears broadcast
  static_cast<void>(udp::set_option(impl->descriptor, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership)));
}

void UdpSocket::multicast_from(std::uint32_t interface_address) {
  in_addr address{};
  address.s_addr = htonl(interface_address);
  static_cast<void>(udp::set_option(impl->descriptor, IPPROTO_IP, IP_MULTICAST_IF, &address, sizeof(address)));
}

bool UdpSocket::send_to(std::string_view data, std::uint32_t address, std::uint16_t port) {
  sockaddr_in const target = socket_address(address, port);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
  auto const *const receiver = reinterpret_cast<sockaddr const *>(&target);
  // UDP raises no SIGPIPE, so no flags
  auto const sent = sendto(impl->descriptor, data.data(), static_cast<udp::Size>(data.size()), 0, receiver, sizeof(target));
  return sent >= 0 && static_cast<std::size_t>(sent) == data.size();
}

Result<std::optional<Datagram>> UdpSocket::receive(std::chrono::milliseconds timeout) { return udp::receive_one(impl->descriptor, timeout); }

} // namespace rfbench::transport
