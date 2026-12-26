#ifndef RFBENCH_PLUGIN_LIBREVNA_LINK_HPP
#define RFBENCH_PLUGIN_LIBREVNA_LINK_HPP

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "rfbench/plugins/librevna/librevna_protocol.hpp"

namespace rfbench::plugins::librevna {

/** Code::busy when another program holds the interface, Code::disconnected when the serial is not on the bus. */
[[nodiscard]] device::Result<std::unique_ptr<PacketLink>> open_usb_link(std::string const &serial);

// Returns the libusb code.
using BulkRead = std::function<int(std::span<std::uint8_t> buffer, int &transferred, unsigned int timeout_ms)>;

/**
 * `last_byte` is when the decoder last grew: a partial packet older than 250 ms is dropped. `after_read` follows each read that
 * completed no packet.
 */
[[nodiscard]] device::Result<std::optional<Packet>> receive_packet(PacketDecoder &decoder, std::chrono::steady_clock::time_point &last_byte,
                                                                   std::chrono::milliseconds timeout, BulkRead const &read,
                                                                   std::function<void()> const &after_read);

/**
 * JSON Lines: the header `{"rfbench_packet_recording":1}`, then `{"t":<seconds>,"dir":"tx"|"rx","hex":<the bytes>}` per packet,
 * and "eof"/"error" lines for a link that is gone.
 */
[[nodiscard]] device::Result<std::unique_ptr<PacketLink>> record_packets(std::unique_ptr<PacketLink> inner, std::filesystem::path const &file);

/**
 * A send must match the recording's next "tx"; a receive never waits. "quiet" makes one receive time out, "eof" and "error"
 * end the link.
 */
[[nodiscard]] device::Result<std::unique_ptr<PacketLink>> replay_link(std::filesystem::path const &file);

/** One line per packet, for the log at Level::trace. */
[[nodiscard]] std::unique_ptr<PacketLink> traced_link(std::unique_ptr<PacketLink> inner, std::function<void(std::string)> sink);

} // namespace rfbench::plugins::librevna

#endif
