#ifndef RFBENCH_TRANSPORT_UDP_SOCKET_HPP
#define RFBENCH_TRANSPORT_UDP_SOCKET_HPP

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/transport/stream.hpp"

namespace rfbench::transport {

// IPv4 addresses are in host byte order here.

struct Ipv4Interface {
  std::uint32_t address = 0;
  std::uint32_t netmask = 0;
  std::uint32_t broadcast = 0; // 0: the interface has none
};

// The interfaces that are up, without the loopback ones.
[[nodiscard]] std::vector<Ipv4Interface> ipv4_interfaces();
[[nodiscard]] std::optional<std::uint32_t> parse_ipv4(std::string const &text);
[[nodiscard]] std::string format_ipv4(std::uint32_t address);
[[nodiscard]] constexpr bool is_loopback(std::uint32_t address) { return (address >> 24U) == 127; }
// This machine's name as far as it is printable without blanks, cut at 63 characters; "rfbench" when there is none.
[[nodiscard]] std::string host_name();

struct Datagram {
  std::string data; // cut at 512 bytes
  std::uint32_t address = 0;
  std::uint16_t port = 0;
};

// A UDP socket that may broadcast and shares its port with other sockets that do the same, so that every one of them
// receives a multicast or broadcast datagram (a unicast one reaches only one of them).
class UdpSocket {
public:
  // Binds to an address (0: every one) and a port (0: any).
  [[nodiscard]] static Result<UdpSocket> open(std::uint32_t address, std::uint16_t port);

  UdpSocket(UdpSocket &&other) noexcept;
  UdpSocket &operator=(UdpSocket &&other) noexcept;
  ~UdpSocket();

  [[nodiscard]] std::uint16_t port() const;
  // Receives the group's datagrams arriving on the interface with that address.
  void join(std::uint32_t group, std::uint32_t interface_address);
  // Sends the multicast datagrams from now on through the interface with that address.
  void multicast_from(std::uint32_t interface_address);
  // False when the datagram could not be sent.
  bool send_to(std::string_view data, std::uint32_t address, std::uint16_t port);
  // The next datagram, or nullopt when none came within the timeout.
  [[nodiscard]] std::optional<Datagram> receive(std::chrono::milliseconds timeout);

private:
  struct Impl;
  explicit UdpSocket(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl;
};

} // namespace rfbench::transport

#endif
