#ifndef RFBENCH_SERVER_HTTP_SERVER_HPP
#define RFBENCH_SERVER_HTTP_SERVER_HPP

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include "rfbench/device/device.hpp"
#include "rfbench/server/device_manager.hpp"

// The server's network face (doc/server.md#layout): civetweb in-process, the protocol on the WebSocket /ws over the
// DeviceManager and the web UI's files from the webui directory.

namespace rfbench::server {

class HttpServer {
public:
  /**
   * Starts civetweb on bind:port; port 0 picks a free one.
   *
   * @param manager the device manager the /ws clients talk to
   * @param bind the address to listen on
   * @param port the port to listen on
   * @param webui the directory of the web UI's files
   *
   * @return the running server, or the error when civetweb could not listen
   */
  [[nodiscard]] static device::Result<HttpServer> start(DeviceManager &manager, std::string const &bind,
                                                        std::uint16_t port, std::filesystem::path const &webui);
  ~HttpServer(); // stops civetweb, joins the sender threads
  HttpServer(HttpServer const &) = delete;
  HttpServer &operator=(HttpServer const &) = delete;
  HttpServer(HttpServer &&) noexcept;
  HttpServer &operator=(HttpServer &&) noexcept;

  /**
   * The bound port; the bound port, also when start was given port 0.
   *
   * @return the port civetweb listens on
   */
  [[nodiscard]] std::uint16_t port() const;

private:
  class Impl;

  explicit HttpServer(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
};

} // namespace rfbench::server

#endif