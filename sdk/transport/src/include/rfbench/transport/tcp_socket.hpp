#ifndef RFBENCH_TRANSPORT_TCP_SOCKET_HPP
#define RFBENCH_TRANSPORT_TCP_SOCKET_HPP

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

#include "rfbench/transport/stream.hpp"

namespace rfbench::transport {

// A TCP connection, as a raw socket instrument (SCPI on port 5025) or a local server program offers it.
class TcpSocket final : public Stream {
public:
  /**
   * Connects.
   *
   * @param host a host name or an IP address
   * @param port the port
   * @param timeout how long the connection may take; resolving a host name may take longer
   *
   * @return the connection, or why there is none (Status::timeout when the host did not answer in time)
   */
  [[nodiscard]] static Result<TcpSocket> connect(std::string const &host, std::uint16_t port, std::chrono::milliseconds timeout);

  TcpSocket(TcpSocket &&other) noexcept;
  TcpSocket &operator=(TcpSocket &&other) noexcept;
  ~TcpSocket() override;

  [[nodiscard]] Result<void> write(std::string_view data) override;
  [[nodiscard]] Result<std::string> read_until(std::string_view delimiter, std::chrono::milliseconds timeout) override;
  void discard_input() override;

private:
  struct Impl;
  explicit TcpSocket(std::unique_ptr<Impl> impl) noexcept;

  std::unique_ptr<Impl> impl;
};

} // namespace rfbench::transport

#endif
