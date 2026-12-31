#include <algorithm>
#include <array>
#include <limits>
#include <string>

#include "udp_platform.hpp"

// after winsock2.h, whose types it needs
#include <iphlpapi.h>

#include "win32_io.hpp"

namespace rfbench::transport {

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

namespace udp {

// Once, for as long as the process lives.
void start() {
  static int const started = [] {
    WSADATA data{};
    return WSAStartup(MAKEWORD(2, 2), &data); // a failure shows in the first socket call
  }();
  static_cast<void>(started);
}

std::unexpected<Error> last_error(std::string const &what) { return win32::system_error(what, static_cast<unsigned long>(WSAGetLastError())); }

Result<Handle> open_datagram_socket() {
  SOCKET const descriptor = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if(descriptor == INVALID_SOCKET) {
    return last_error("socket");
  }
  return descriptor;
}

void close_socket(Handle descriptor) { closesocket(descriptor); }

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the order of setsockopt
bool set_option(Handle descriptor, int level, int name, void const *value, int size) {
  return setsockopt(descriptor, level, name, static_cast<char const *>(value), size) == 0;
}

Result<std::optional<Datagram>> receive_one(Handle descriptor, std::chrono::milliseconds timeout) {
  constexpr std::chrono::milliseconds longest{std::numeric_limits<int>::max()};
  WSAPOLLFD request{.fd = descriptor, .events = POLLRDNORM, .revents = 0};
  int const ready = WSAPoll(&request, 1, static_cast<int>(std::clamp(timeout, std::chrono::milliseconds{0}, longest).count()));
  if(ready < 0) {
    return last_error("cannot receive");
  }
  if(ready == 0) {
    return std::nullopt;
  }
  std::array<char, 512> buffer{};
  sockaddr_in from{};
  int size = sizeof(from);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API's address types
  int length = recvfrom(descriptor, buffer.data(), static_cast<int>(buffer.size()), 0, reinterpret_cast<sockaddr *>(&from), &size);
  if(length < 0) {
    int const code = WSAGetLastError();
    if(code == WSAECONNRESET || code == WSAENETRESET || code == WSAEWOULDBLOCK) {
      return std::nullopt; // the reset an earlier send without an answer leaves behind
    }
    if(code != WSAEMSGSIZE) {
      return last_error("cannot receive");
    }
    length = static_cast<int>(buffer.size()); // the start of a longer datagram
  }
  return Datagram{
      .data = std::string(buffer.data(), static_cast<std::size_t>(length)), .address = ntohl(from.sin_addr.s_addr), .port = ntohs(from.sin_port)};
}

} // namespace udp
} // namespace rfbench::transport
