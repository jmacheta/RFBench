// "RFBQ" and the version, padded with zeros; "RFBA", the version, the instance (8 bytes), the port (2 bytes), the length of
// the name and the name. Integers are big-endian.
#include "rfbench/transport/announce.hpp"

#include <algorithm>
#include <charconv>
#include <limits>

#include "rfbench/transport/udp_socket.hpp"

namespace rfbench::transport {
namespace {

constexpr char version = 1;
constexpr std::string_view query_head{"RFBQ\x01", 5};
constexpr std::string_view answer_head{"RFBA\x01", 5};
static_assert(query_head[4] == version && answer_head[4] == version);
constexpr std::size_t instance_at = answer_head.size();
constexpr std::size_t port_at = instance_at + sizeof(Announcement::instance);
constexpr std::size_t name_at = port_at + sizeof(Announcement::port) + 1; // one byte of length before the name

std::uint64_t big_endian(std::string_view bytes) {
  std::uint64_t value = 0;
  for(char const byte : bytes) {
    value = (value << 8U) | static_cast<std::uint8_t>(byte);
  }
  return value;
}

} // namespace

std::string announced_name() {
  std::string out;
  for(char const letter : host_name()) {
    if(letter > ' ' && letter <= '~' && out.size() < max_announced_name) {
      out += letter;
    }
  }
  return out.empty() ? "rfbench" : out;
}

std::string discovery_query() {
  std::string packet{query_head};
  packet.resize(discovery_query_size, '\0');
  return packet;
}

bool is_discovery_query(std::string_view packet) { return packet.size() == discovery_query_size && packet.starts_with(query_head); }

std::string encode_announcement(Announcement const &announcement) {
  std::string packet{answer_head};
  for(int shift = std::numeric_limits<std::uint64_t>::digits - 8; shift >= 0; shift -= 8) {
    packet += static_cast<char>(announcement.instance >> static_cast<unsigned>(shift));
  }
  packet += static_cast<char>(announcement.port >> 8U);
  packet += static_cast<char>(announcement.port & 0xFFU);
  packet += static_cast<char>(announcement.name.size());
  return packet + announcement.name;
}

std::optional<Announcement> parse_announcement(std::string_view packet) {
  if(packet.size() <= name_at || packet.size() > name_at + max_announced_name || !packet.starts_with(answer_head)) {
    return std::nullopt;
  }
  Announcement parsed{.instance = big_endian(packet.substr(instance_at, sizeof(Announcement::instance))),
                      .port = static_cast<std::uint16_t>(big_endian(packet.substr(port_at, sizeof(Announcement::port)))),
                      .name = std::string{packet.substr(name_at)}};
  bool const printable = std::ranges::all_of(parsed.name, [](char character) { return character > ' ' && character <= '~'; });
  if(parsed.port == 0 || static_cast<std::uint8_t>(packet[name_at - 1]) != parsed.name.size() || !printable) {
    return std::nullopt;
  }
  return parsed;
}

std::optional<DiscoveryTarget> discovery_target(char const *value) {
  std::string_view const text = value == nullptr ? std::string_view{} : std::string_view{value};
  if(text == "lan") {
    return DiscoveryTarget{};
  }
  auto const colon = text.rfind(':');
  if(colon == std::string_view::npos) {
    return std::nullopt;
  }
  auto const address = parse_ipv4(std::string{text.substr(0, colon)});
  std::uint16_t port = 0;
  std::string_view const digits = text.substr(colon + 1);
  auto const [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), port);
  if(!address.has_value() || !is_loopback(*address) || error != std::errc{} || end != digits.data() + digits.size() || port == 0) {
    return std::nullopt;
  }
  return DiscoveryTarget{.lan = false, .address = *address, .port = port};
}

} // namespace rfbench::transport
