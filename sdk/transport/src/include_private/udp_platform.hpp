#ifndef RFBENCH_TRANSPORT_UDP_PLATFORM_HPP
#define RFBENCH_TRANSPORT_UDP_PLATFORM_HPP

// What udp_socket.cpp needs from each system, and the socket API's headers.

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "rfbench/transport/udp_socket.hpp"

namespace rfbench::transport::udp {

#ifdef _WIN32
using Handle = SOCKET;
using Size = int; // of a buffer or an address
using AddressSize = int;
#else
using Handle = int;
using Size = std::size_t;
using AddressSize = socklen_t;
#endif

/** Once, before the first socket call. */
void start();

/** Why the socket call that just failed did. */
[[nodiscard]] std::unexpected<Error> last_error(std::string const &what);

[[nodiscard]] Result<Handle> open_datagram_socket();

void close_socket(Handle descriptor);

[[nodiscard]] bool set_option(Handle descriptor, int level, int name, void const *value, int size);

/** As UdpSocket::receive. */
[[nodiscard]] Result<std::optional<Datagram>> receive_one(Handle descriptor, std::chrono::milliseconds timeout);

} // namespace rfbench::transport::udp

#endif
