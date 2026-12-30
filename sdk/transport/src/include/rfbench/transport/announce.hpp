#ifndef RFBENCH_TRANSPORT_ANNOUNCE_HPP
#define RFBENCH_TRANSPORT_ANNOUNCE_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "rfbench/transport/contract.hpp"

// The packets by which RFBench servers find each other: a query to a multicast group and to broadcast, and one answer
// per server, sent back to where the query came from. Everything received is untrusted.

namespace rfbench::transport {

inline constexpr std::uint16_t discovery_port = 48650;
inline constexpr std::uint32_t discovery_group = 0xEFFF5246; // 239.255.82.70
// The query is longer than any answer, so that a forged sender gains nothing by it.
inline constexpr std::size_t discovery_query_size = 80;
inline constexpr std::size_t max_announced_name = 63;

struct Announcement {
  std::uint64_t instance = 0; // random per server process
  std::uint16_t port = 0;     // of its HTTP server, not 0
  std::string name;           // its host name: 1 to max_announced_name printable ASCII characters without blanks
};

/** @return this machine's name as an announcement carries it: printable without blanks, cut at max_announced_name; "rfbench" when there is none */
[[nodiscard]] std::string announced_name();
/** @return the query packet */
[[nodiscard]] std::string discovery_query();
/**
 * @param packet what arrived
 *
 * @return whether it is a query
 */
[[nodiscard]] bool is_discovery_query(std::string_view packet);
/**
 * @param announcement its fields within their limits
 *
 * @return the answer packet
 */
[[nodiscard]] std::string encode_announcement(Announcement const &announcement)
    RFBENCH_PRE(announcement.port != 0 && !announcement.name.empty() && announcement.name.size() <= max_announced_name);
/**
 * @param packet what arrived
 *
 * @return the announcement of an answer packet; nullopt for anything that is not exactly one
 */
[[nodiscard]] std::optional<Announcement> parse_announcement(std::string_view packet);

/** Where discovery goes: the local network, or one loopback port (tests). */
struct DiscoveryTarget {
  bool lan = true;
  std::uint32_t address = 0; // host byte order; loopback only
  std::uint16_t port = discovery_port;
};

/**
 * @param value of RFBENCH_DISCOVERY, or null when unset
 *
 * @return the target of "lan" or "127.x.x.x:<port>"; nullopt (no discovery) for anything else, "off" and null
 */
[[nodiscard]] std::optional<DiscoveryTarget> discovery_target(char const *value);

} // namespace rfbench::transport

#endif
