#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#include <winsock2.h>
#include <ws2tcpip.h>

// after winsock2.h, whose types it needs
#include <iphlpapi.h>

#include "rfbench/transport/udp_socket.hpp"
#include "win32_io.hpp"

namespace rfbench::transport {
namespace {

// Once, for as long as the process lives.
void start_winsock() {
  static int const started = [] {
    WSADATA data{};
    return WSAStartup(MAKEWORD(2, 2), &data); // a failure shows in the first socket call
  }();
  static_cast<void>(started);
}

std::unexpected<Error> socket_error(std::string const &what) { return win32::system_error(what, static_cast<unsigned long>(WSAGetLastError())); }

sockaddr_in socket_address(std::uint32_t address, std::uint16_t port) {
  sockaddr_in out{};
  out.sin_family = AF_INET;
  out.sin_port = htons(port);
  out.sin_addr.s_addr = htonl(address);
  return out;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the order of setsockopt
bool set_option(SOCKET descriptor, int level, int name, void const *value, int size) {
  return setsockopt(descriptor, level, name, static_cast<char const *>(value), size) == 0;
}

} // namespace

std::vector<Ipv4Interface> ipv4_interfaces() {
  std::vector<Ipv4Interface> out;
  ULONG size = 16 * 1024;
  std::vector<unsigned char> buffer;
  ULONG code = ERROR_BUFFER_OVERFLOW;
  for(int attempt = 0; attempt < 3 && code == ERROR_BUFFER_OVERFLOW; ++attempt) {
    buffer.resize(size);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the API fills the buffer with its records
    code = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()), &size);
  }
  if(code != NO_ERROR) {
    return out;
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): as above
  for(auto const *adapter = reinterpret_cast<IP_ADAPTER_ADDRESSES const *>(buffer.data()); adapter != nullptr; adapter = adapter->Next) {
    if(adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) {
      continue;
    }
    for(auto const *unicast = adapter->FirstUnicastAddress; unicast != nullptr; unicast = unicast->Next) {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
      auto const *address = reinterpret_cast<sockaddr_in const *>(unicast->Address.lpSockaddr);
      std::uint32_t const host = ntohl(address->sin_addr.s_addr);
      constexpr unsigned bits = std::numeric_limits<std::uint32_t>::digits;
      unsigned const prefix = std::min<unsigned>(unicast->OnLinkPrefixLength, bits);
      std::uint32_t const netmask = prefix == 0 ? 0 : ~std::uint32_t{0} << (bits - prefix);
      out.push_back(Ipv4Interface{.address = host, .netmask = netmask, .broadcast = prefix < bits - 1 ? host | ~netmask : 0});
    }
  }
  return out;
}

std::optional<std::uint32_t> parse_ipv4(std::string const &text) {
  start_winsock();
  in_addr address{};
  if(inet_pton(AF_INET, text.c_str(), &address) != 1) {
    return std::nullopt;
  }
  return ntohl(address.s_addr);
}

std::string format_ipv4(std::uint32_t address) {
  start_winsock();
  in_addr network{};
  network.s_addr = htonl(address);
  std::array<char, INET_ADDRSTRLEN> text{};
  return inet_ntop(AF_INET, &network, text.data(), text.size()) == nullptr ? std::string{} : std::string{text.data()};
}

std::string host_name() {
  start_winsock();
  std::array<char, 256> text{};
  return gethostname(text.data(), static_cast<int>(text.size() - 1)) == 0 ? std::string{text.data()} : std::string{};
}

struct UdpSocket::Impl {
  SOCKET descriptor;
  explicit Impl(SOCKET descriptor) : descriptor{descriptor} {}
  Impl(Impl const &) = delete;
  Impl &operator=(Impl const &) = delete;
  Impl(Impl &&) = delete;
  Impl &operator=(Impl &&) = delete;
  ~Impl() { closesocket(descriptor); }
};

UdpSocket::UdpSocket(std::unique_ptr<Impl> impl) noexcept : impl{std::move(impl)} {}
UdpSocket::UdpSocket(UdpSocket &&other) noexcept = default;
UdpSocket &UdpSocket::operator=(UdpSocket &&other) noexcept = default;
UdpSocket::~UdpSocket() = default;

Result<UdpSocket> UdpSocket::open(std::uint32_t address, std::uint16_t port) {
  start_winsock();
  SOCKET const descriptor = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if(descriptor == INVALID_SOCKET) {
    return socket_error("socket");
  }
  auto impl = std::make_unique<Impl>(descriptor);
  BOOL const yes = TRUE;
  if(!set_option(descriptor, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) || !set_option(descriptor, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes))) {
    return socket_error("configure a UDP socket");
  }
  sockaddr_in const local = socket_address(address, port);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
  if(bind(descriptor, reinterpret_cast<sockaddr const *>(&local), sizeof(local)) != 0) {
    return socket_error("bind UDP port " + std::to_string(port));
  }
  return UdpSocket{std::move(impl)};
}

std::uint16_t UdpSocket::port() const {
  sockaddr_in local{};
  int size = sizeof(local);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
  return getsockname(impl->descriptor, reinterpret_cast<sockaddr *>(&local), &size) == 0 ? ntohs(local.sin_port) : 0;
}

void UdpSocket::join(std::uint32_t group, std::uint32_t interface_address) {
  ip_mreq membership{};
  membership.imr_multiaddr.s_addr = htonl(group);
  membership.imr_interface.s_addr = htonl(interface_address);
  // an interface without multicast still hears broadcast
  static_cast<void>(set_option(impl->descriptor, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership)));
}

void UdpSocket::multicast_from(std::uint32_t interface_address) {
  in_addr address{};
  address.s_addr = htonl(interface_address);
  static_cast<void>(set_option(impl->descriptor, IPPROTO_IP, IP_MULTICAST_IF, &address, sizeof(address)));
}

bool UdpSocket::send_to(std::string_view data, std::uint32_t address, std::uint16_t port) {
  sockaddr_in const target = socket_address(address, port);
  int const length = static_cast<int>(data.size());
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
  return sendto(impl->descriptor, data.data(), length, 0, reinterpret_cast<sockaddr const *>(&target), sizeof(target)) == length;
}

Result<std::optional<Datagram>> UdpSocket::receive(std::chrono::milliseconds timeout) {
  constexpr std::chrono::milliseconds longest{std::numeric_limits<int>::max()};
  WSAPOLLFD request{.fd = impl->descriptor, .events = POLLRDNORM, .revents = 0};
  int const ready = WSAPoll(&request, 1, static_cast<int>(std::clamp(timeout, std::chrono::milliseconds{0}, longest).count()));
  if(ready < 0) {
    return socket_error("cannot receive");
  }
  if(ready == 0) {
    return std::nullopt;
  }
  std::array<char, 512> buffer{};
  sockaddr_in from{};
  int size = sizeof(from);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
  int length = recvfrom(impl->descriptor, buffer.data(), static_cast<int>(buffer.size()), 0, reinterpret_cast<sockaddr *>(&from), &size);
  if(length < 0) {
    int const code = WSAGetLastError();
    if(code == WSAECONNRESET || code == WSAENETRESET || code == WSAEWOULDBLOCK) {
      return std::nullopt; // the reset an earlier send without an answer leaves behind
    }
    if(code != WSAEMSGSIZE) {
      return socket_error("cannot receive");
    }
    length = static_cast<int>(buffer.size()); // the start of a longer datagram
  }
  return Datagram{
      .data = std::string(buffer.data(), static_cast<std::size_t>(length)), .address = ntohl(from.sin_addr.s_addr), .port = ntohs(from.sin_port)};
}

} // namespace rfbench::transport
