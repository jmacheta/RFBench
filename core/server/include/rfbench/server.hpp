#ifndef RFBENCH_SERVER_HPP
#define RFBENCH_SERVER_HPP

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

// The API server: JSON-RPC 2.0 in WebSocket text frames at ws://<address>:<port>/api, and the GUI's files over HTTP on the same
// port, both over TLS when it has a certificate. One event loop thread does the networking and answers; the instruments' control
// threads post their results into it, and discovering, opening and closing run on a worker thread.

namespace rfbench {

struct ServerOptions {
  std::string address = "127.0.0.1";   // an IP address; one that is not a loopback address needs TLS
  std::uint16_t port = 7350;           // 0 picks a free port
  std::string token;                   // the operator token of local clients
  std::filesystem::path gui_directory; // the files served at http://<address>:<port>/, index.html at /; empty serves none
  std::filesystem::path token_file;    // the token store that session.hello also accepts tokens of; empty for none
  std::filesystem::path certificate;   // the PEM certificate for TLS; empty for no TLS
  std::filesystem::path private_key;   // its private key in PEM
  double max_output_level_dbm = -10.0; // the maximum output level of every instrument until an operator sets another one
  bool remote_outputs = false;         // agent and remote clients may switch outputs on, until an operator sets otherwise
};

class Server {
public:
  /**
   * Listens and starts the event loop.
   *
   * @param options where to listen, the tokens and the certificate
   *
   * @throws std::invalid_argument for an address that is no IP address, one that is not a loopback address without a
   * certificate, or a certificate in a build without TLS
   * @throws std::runtime_error when it cannot listen there or load the certificate
   */
  explicit Server(ServerOptions const &options);

  Server(Server const &) = delete;
  Server &operator=(Server const &) = delete;
  Server(Server &&) = delete;
  Server &operator=(Server &&) = delete;

  /** Closes the connections, stops the event loop and closes every instrument. */
  ~Server();

  /**
   * Tells the port it listens on.
   *
   * @return the port, also when the options asked for 0
   */
  [[nodiscard]] std::uint16_t port() const noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl;
};

} // namespace rfbench

#endif
