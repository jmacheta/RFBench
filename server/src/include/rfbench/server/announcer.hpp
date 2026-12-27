#ifndef RFBENCH_SERVER_ANNOUNCER_HPP
#define RFBENCH_SERVER_ANNOUNCER_HPP

#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include "rfbench/transport/announce.hpp"

namespace rfbench::server {

// Answers the discovery queries of other servers (rfbench/transport/announce.hpp) while it lives.
class Announcer {
public:
  /**
   * @param target the local network, or a loopback port
   * @param bind the address the HTTP server listens on
   * @param announcement what to answer: this process's instance, the HTTP port, the host name
   *
   * @return null when nothing is announced: in the local network an address that is loopback or no IPv4 address, or a
   * discovery port that cannot be bound
   */
  [[nodiscard]] static std::unique_ptr<Announcer> start(transport::DiscoveryTarget const &target, std::string const &bind,
                                                        transport::Announcement const &announcement);

private:
  Announcer() = default;
  std::jthread thread;
};

} // namespace rfbench::server

#endif
