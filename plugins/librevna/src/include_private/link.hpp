#ifndef RFBENCH_PLUGIN_LIBREVNA_LINK_HPP
#define RFBENCH_PLUGIN_LIBREVNA_LINK_HPP

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "rfbench/plugins/librevna/librevna_protocol.hpp"

// The packet links of the plugin (librevna.md §2): the USB link over libusb-1.0, the recorder and the replay of a
// recorded session, and the trace wrapper of a log at Level::trace.

namespace rfbench::plugins::librevna {

/**
 * Opens the LibreVNA with the given serial over USB: finds it by vendor and product id and the serial, claims interface
 * 0 and keeps the handle for the link. A claim another program holds is Code::busy, a serial that is not on the bus is
 * Code::disconnected, any other libusb failure Code::io_error.
 *
 * @param serial the serial of the address
 *
 * @return the link, or why the device could not be opened; the link's destructor releases the interface, closes the
 * handle and ends the libusb context without sending anything
 */
[[nodiscard]] device::Result<std::unique_ptr<PacketLink>> open_usb_link(std::string const &serial);

/**
 * Wraps a link so that every packet sent and every packet received goes to a JSON Lines file: the header line
 * `{"rfbench_packet_recording":1}`, then one line per packet `{"t":<seconds>,"dir":"tx"|"rx","hex":<the bytes>}`, and
 * "eof"/"error" lines for a link that is gone (librevna.md §5).
 *
 * @param inner the link to record
 * @param file the file to create
 *
 * @return the recording link, or why the file cannot be written
 */
[[nodiscard]] device::Result<std::unique_ptr<PacketLink>> record_packets(std::unique_ptr<PacketLink> inner, std::filesystem::path const &file);

/**
 * Opens a recording as a link: a send must send what the recording has next as its "tx" packet, and a receive returns
 * the recording's next "rx" packet without waiting, or times out when the recording has a send or nothing next. A
 * {"dir":"quiet"} line makes one receive time out and is then used up; {"dir":"eof"} makes every call fail with
 * Code::disconnected from there on, {"dir":"error"} with Code::io_error.
 *
 * @param file the recording
 *
 * @return the replaying link, or why the file cannot be read
 */
[[nodiscard]] device::Result<std::unique_ptr<PacketLink>> replay_link(std::filesystem::path const &file);

/**
 * Wraps a link so that every packet sent and every packet received is reported to the sink, one line each, for the log
 * at Level::trace. The packets pass through unchanged.
 *
 * @param inner the link to trace
 * @param sink where each line goes
 *
 * @return the tracing link
 */
[[nodiscard]] std::unique_ptr<PacketLink> traced_link(std::unique_ptr<PacketLink> inner, std::function<void(std::string)> sink);

} // namespace rfbench::plugins::librevna

#endif