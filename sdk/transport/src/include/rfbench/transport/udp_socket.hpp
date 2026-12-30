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

/** @return the interfaces that are up, without the loopback ones */
[[nodiscard]] std::vector<Ipv4Interface> ipv4_interfaces();
/**
 * @param text a dotted address
 *
 * @return the address, or nullopt
 */
[[nodiscard]] std::optional<std::uint32_t> parse_ipv4(std::string const &text);
/**
 * @param address to write
 *
 * @return the dotted text
 */
[[nodiscard]] std::string format_ipv4(std::uint32_t address);
[[nodiscard]] constexpr bool is_loopback(std::uint32_t address) { return (address >> 24U) == 127; }
/** @return this machine's name as the system gives it, "" when it gives none */
[[nodiscard]] std::string host_name();

struct Datagram {
  std::string data; // cut at 512 bytes
  std::uint32_t address = 0;
  std::uint16_t port = 0;
};

/**
 * A UDP socket that may broadcast and shares its port with other sockets that do the same, so that every one of them
 * receives a multicast or broadcast datagram (a unicast one reaches only one of them).
 */
class UdpSocket {
public:
  /**
   * @param address to bind to, 0: every one
   * @param port to bind to, 0: any
   *
   * @return the socket, or why it cannot be bound
   */
  [[nodiscard]] static Result<UdpSocket> open(std::uint32_t address, std::uint16_t port);

  UdpSocket(UdpSocket &&other) noexcept;
  UdpSocket &operator=(UdpSocket &&other) noexcept;
  ~UdpSocket();

  /** @return the bound port */
  [[nodiscard]] std::uint16_t port() const;
  /**
   * Receives the group's datagrams arriving on an interface.
   *
   * @param group the multicast group
   * @param interface_address of the interface
   */
  void join(std::uint32_t group, std::uint32_t interface_address);
  /**
   * Sends the multicast datagrams from now on through an interface.
   *
   * @param interface_address of the interface
   */
  void multicast_from(std::uint32_t interface_address);
  /**
   * @param data of one datagram
   * @param address of the receiver
   * @param port of the receiver
   *
   * @return false when it could not be sent
   */
  bool send_to(std::string_view data, std::uint32_t address, std::uint16_t port);
  /**
   * @param timeout how long to wait
   *
   * @return the next datagram, nullopt when none came in time, an error when the socket failed
   */
  [[nodiscard]] Result<std::optional<Datagram>> receive(std::chrono::milliseconds timeout);

private:
  struct Impl;
  explicit UdpSocket(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl;
};

} // namespace rfbench::transport

#endif
