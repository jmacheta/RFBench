#include <chrono>
#include <memory>
#include <stop_token>
#include <string>
#include <utility>

#include "rfbench/server/announcer.hpp"
#include "rfbench/server/logging.hpp"
#include "rfbench/transport/udp_socket.hpp"

namespace rfbench::server {

std::unique_ptr<Announcer> Announcer::start(transport::DiscoveryTarget const &target, std::string const &bind,
                                            transport::Announcement const &announcement) {
  std::uint32_t listening = 0; // every interface
  if(target.lan) {
    auto const parsed = transport::parse_ipv4(bind);
    if(!parsed.has_value() || transport::is_loopback(*parsed)) {
      return nullptr;
    }
    listening = *parsed;
  }
  auto opened = transport::UdpSocket::open(target.lan ? 0 : target.address, target.port);
  if(!opened.has_value()) {
    logging::server_log(device::Level::warning, "this server is not announced: " + opened.error().message);
    return nullptr;
  }
  // A server bound to one address answers only its own subnet.
  std::uint32_t netmask = 0;
  if(target.lan) {
    for(auto const &interface : transport::ipv4_interfaces()) {
      if(listening == 0 || interface.address == listening) {
        opened->join(transport::discovery_group, interface.address);
        netmask = listening == 0 ? 0 : interface.netmask;
      }
    }
  }
  std::unique_ptr<Announcer> announcer{new Announcer};
  announcer->thread = std::jthread{
      [socket = std::move(*opened), answer = transport::encode_announcement(announcement), listening, netmask](std::stop_token const &stop) mutable {
        while(!stop.stop_requested()) {
          auto const received = socket.receive(std::chrono::milliseconds(200));
          if(!received.has_value()) {
            logging::server_log(device::Level::warning, "this server is no longer announced: " + received.error().message);
            return;
          }
          auto const &query = *received;
          if(query.has_value() && transport::is_discovery_query(query->data) && (query->address & netmask) == (listening & netmask)) {
            static_cast<void>(socket.send_to(answer, query->address, query->port));
          }
        }
      }};
  logging::server_log(device::Level::info, "announced as " + announcement.name + " on UDP port " + std::to_string(target.port));
  return announcer;
}

} // namespace rfbench::server
