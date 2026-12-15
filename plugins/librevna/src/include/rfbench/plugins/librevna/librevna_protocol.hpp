#ifndef RFBENCH_PLUGIN_LIBREVNA_PROTOCOL_HPP
#define RFBENCH_PLUGIN_LIBREVNA_PROTOCOL_HPP

#include <array>
#include <chrono>
#include <complex>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"

// The LibreVNA device protocol over USB (doc/plugins/librevna.md §2): the packet types and payloads exactly as the firmware v1.6.5
// lays them out, the pure encode and decode, and the link the device talks over. LibreVNA-GUI takes no part.

namespace rfbench::plugins::librevna {

// The protocol version the plugin implements; the firmware at tag v1.6.5 reports it (FW Protocol.hpp:13).
inline constexpr std::uint16_t protocol_version = 14;

// The packet types of the firmware (FW Protocol.hpp:573), with the numbers the wire carries.
enum class PacketType : std::uint8_t {
  None = 0,
  SweepSettings = 2,
  ManualStatus = 3,
  ManualControl = 4,
  DeviceInfo = 5,
  FirmwarePacket = 6,
  Ack = 7,
  ClearFlash = 8,
  PerformFirmwareUpdate = 9,
  Nack = 10,
  Reference = 11,
  Generator = 12,
  SpectrumAnalyzerSettings = 13,
  SpectrumAnalyzerResult = 14,
  RequestDeviceInfo = 15,
  RequestSourceCal = 16,
  RequestReceiverCal = 17,
  SourceCalPoint = 18,
  ReceiverCalPoint = 19,
  SetIdle = 20,
  RequestFrequencyCorrection = 21,
  FrequencyCorrection = 22,
  RequestDeviceConfiguration = 23,
  DeviceConfiguration = 24,
  DeviceStatus = 25,
  RequestDeviceStatus = 26,
  VNADatapoint = 27,
  SetTrigger = 28,
  ClearTrigger = 29,
  StopStatusUpdates = 30,
  StartStatusUpdates = 31,
  InitiateSweep = 32,
  PerformAction = 33,
  ResetDeviceConfiguration = 34,
};

[[nodiscard]] std::string_view packet_name(PacketType type);

/**
 * Tells whether a packet type is on the never-send list (librevna.md §5): the firmware update packets, the writes of the
 * stored calibration and correction tables, and the manual hardware control. Every send passes the guard.
 *
 * @param type the packet type
 *
 * @return true when the plugin must never send it
 */
[[nodiscard]] bool is_never_sent(PacketType type);

// One packet without its framing: the type and the payload bytes.
struct Packet {
  PacketType type = PacketType::None;
  std::vector<std::uint8_t> payload;
};

/**
 * The CRC-32/ISO-HDLC the zlib `crc32` computes: reflected, polynomial 0xEDB88320, init 0xFFFFFFFF, final XOR
 * 0xFFFFFFFF (FW Protocol.cpp).
 *
 * @param data the bytes over header to payload
 *
 * @return the checksum
 */
[[nodiscard]] std::uint32_t crc32(std::span<std::uint8_t const> data);

/**
 * The wire bytes of one packet: header 0x5A, length (the whole packet, header and checksum included), type, payload and
 * CRC-32; a `VNADatapoint` carries a zero checksum field as the firmware sends it (FW Protocol.cpp:147).
 *
 * @param type the packet type
 * @param payload the payload bytes, per type
 *
 * @return the wire bytes, or Code::invalid_argument when the length would not fit the field
 */
[[nodiscard]] device::Result<std::vector<std::uint8_t>> encode_packet(PacketType type, std::span<std::uint8_t const> payload);

/**
 * Buffers the bytes of the stream and yields whole packets, following the firmware's own decode rules (FW
 * Protocol::DecodeBuffer): bytes before a 0x5A header are skipped, a length below 8 or above the plugin's bound of 1024
 * skips one byte and resynchronises, a checksum mismatch (or a nonzero one on a `VNADatapoint`) drops one byte and
 * resynchronises. A partial packet stays buffered between calls.
 */
class PacketDecoder {
public:
  /**
   * Appends bytes to the buffer.
   *
   * @param bytes what the link read
   */
  void feed(std::span<std::uint8_t const> bytes);

  /**
   * Takes the next whole packet, if the buffer holds one.
   *
   * @return the packet, or nothing when the buffer holds only a partial one
   */
  [[nodiscard]] std::optional<Packet> next_packet();

  /** Drops the buffered bytes; a cycle start discards what a stopped sweep left. */
  void discard() { buffer_.clear(); }

  /** Tells whether the buffer holds nothing, not even a partial packet. */
  [[nodiscard]] bool empty() const { return buffer_.empty(); }

private:
  std::vector<std::uint8_t> buffer_;
};

// The length bounds of the plugin's decoder (librevna.md §2): every field but the payload is 8 bytes, and the bound is
// the plugin's own generous one — the firmware rejects above sizeof(PacketInfo) * 2, about 522.
inline constexpr std::size_t minimum_packet_length = 8;
inline constexpr std::size_t maximum_packet_length = 1024;

// The DeviceInfo packet (5, 57 bytes at version 14), read once at open (FW Protocol.hpp:200).
struct DeviceInfo {
  std::uint16_t protocol_version = 0;
  std::uint8_t fw_major = 0;
  std::uint8_t fw_minor = 0;
  std::uint8_t fw_patch = 0;
  std::uint8_t hardware_version = 0;
  char hw_revision = 0;
  std::uint64_t min_freq_hz = 0;
  std::uint64_t max_freq_hz = 0;
  std::uint32_t min_ifbw_hz = 0;
  std::uint32_t max_ifbw_hz = 0;
  std::uint16_t max_points = 0;
  std::int16_t cdbm_min = 0; // 1/100 dBm
  std::int16_t cdbm_max = 0;
  std::uint32_t min_rbw_hz = 0;
  std::uint32_t max_rbw_hz = 0;
  std::uint8_t num_ports = 0;
  std::uint16_t max_dwell_time_us = 0;
};

/**
 * Parses the DeviceInfo payload.
 *
 * @param payload the packet's bytes
 *
 * @return the fields, or Code::device_error when the payload is too short
 */
[[nodiscard]] device::Result<DeviceInfo> parse_device_info(std::span<std::uint8_t const> payload);

// The DeviceStatus packet (25, 6 bytes sent); hardware 1 (the firmware's V1 member) uses the first 4: the status
// bitfield and the three temperatures (FW Protocol.hpp:222, Hardware.cpp:340).
struct DeviceStatus {
  bool source_locked = false;
  bool lo_locked = false;
  bool adc_overload = false;
  bool unlevel = false;
  std::uint8_t temp_source = 0;
  std::uint8_t temp_lo = 0;
  std::uint8_t temp_mcu = 0;
};

/**
 * Parses the DeviceStatus payload with the hardware 1 layout.
 *
 * @param payload the packet's bytes
 *
 * @return the fields, or Code::device_error when the payload is too short
 */
[[nodiscard]] device::Result<DeviceStatus> parse_device_status(std::span<std::uint8_t const> payload);

// One VNADatapoint packet (27): the frequency or the zero-span time in µs, the stimulus in 1/100 dBm, the point number,
// then three arrays of equal length — all real parts, all imaginary parts, all description bytes (FW Protocol.hpp:48).
struct VnaDatapoint {
  std::int64_t frequency_or_us = 0;
  std::int16_t cdbm = 0;
  std::uint16_t point_num = 0;
  std::vector<float> real;
  std::vector<float> imag;
  std::vector<std::uint8_t> descr;
};

/**
 * Parses a VNADatapoint payload; the count is (payload size − 12) / 9.
 *
 * @param payload the packet's bytes
 *
 * @return the fields, or Code::device_error when the payload is too short or not a multiple of the value size
 */
[[nodiscard]] device::Result<VnaDatapoint> parse_vna_datapoint(std::span<std::uint8_t const> payload);

// One SpectrumAnalyzerResult packet (14): the four port levels as floats where 1.0 = 0 dBm (GUI devicedriver.h:390),
// then the frequency or the zero-span time and the point number (FW Protocol.hpp:495).
struct SpectrumAnalyzerPoint {
  std::array<float, 4> levels{};
  std::int64_t frequency_or_us = 0;
  std::uint16_t point_num = 0;
};

/**
 * Parses a SpectrumAnalyzerResult payload.
 *
 * @param payload the packet's bytes
 *
 * @return the fields, or Code::device_error when the payload is too short
 */
[[nodiscard]] device::Result<SpectrumAnalyzerPoint> parse_spectrum_analyzer_result(std::span<std::uint8_t const> payload);

/**
 * Finds one receiver value of a datapoint the way the firmware's getValue does it (FW Protocol.hpp:81): the first value
 * whose description byte has the stage in bits 5-7 and carries all the mask's source bits.
 *
 * @param point the datapoint
 * @param stage the stage field of the description byte, bits 5-7 of the description byte
 * @param mask the source bits to match: a port bit (P1 0x01, P2 0x02), plus 0x10 for the reference
 *
 * @return the value, or nothing when no description byte matches
 */
[[nodiscard]] std::optional<std::complex<double>> receiver_value(VnaDatapoint const &point, std::uint8_t stage, std::uint8_t mask);

// The fields of a SweepSettings packet (2, 31 bytes), as the firmware struct lays them out (FW Protocol.hpp:155). The
// sync master and the sync mode stay 0 until the compound-device step (librevna.md §7); the standby bit stays 0 — the
// firmware's standby flow was measured on the bench and not adopted (librevna.md §2d) — the log bit and the dwell time
// follow `sweep.spacing` and `dwell_time`, and the fixed power and suppress peaks bits follow the GUI's derivation
// (librevna.md §2e).
struct SweepSettings {
  std::uint64_t f_start = 0;
  std::uint64_t f_stop = 0;
  std::uint16_t points = 0;
  std::uint32_t if_bandwidth = 0;
  std::int16_t cdbm_excitation_start = 0; // 1/100 dBm
  std::int16_t cdbm_excitation_stop = 0;
  bool standby = false;
  bool suppress_peaks = true;
  bool fixed_power = true;
  bool log_sweep = false;
  // bits 0-2 the stage count minus one, 3-5 port 1, 6-8 port 2, 9-11 port 3, 12-14 port 4 (FW Protocol.hpp:175)
  std::uint16_t stages_word = 0;
  std::uint16_t dwell_time_us = 0;
};

[[nodiscard]] std::vector<std::uint8_t> build_sweep_settings(SweepSettings const &settings);

// The fields of a SpectrumAnalyzerSettings packet (13, 34 bytes), as the firmware struct lays them out
// (FW Protocol.hpp:470). The signal ID and the DFT bit follow the GUI's defaults and derivation, the receiver and
// source corrections the plugin's copies (librevna.md §2e); the sync mode and the sync master stay 0.
struct SpectrumAnalyzerSettings {
  std::uint64_t f_start = 0;
  std::uint64_t f_stop = 0;
  std::uint32_t rbw = 0;
  std::uint16_t points = 0;
  std::uint8_t window = 0; // 0 none, 1 kaiser, 2 hann, 3 flattop (FW FPGA.hpp:98)
  std::uint8_t detector = 0; // 0 positive peak, 1 negative peak, 2 sample, 3 normal, 4 average (FW SpectrumAnalyzer.hpp:8)
  bool signal_id = false;
  bool use_dft = false;
  bool apply_receiver_correction = true;
  bool tracking_generator = false;
  bool apply_source_correction = false;
  std::uint8_t tracking_generator_port = 0; // the port minus one
  std::int64_t tracking_generator_offset = 0;
  std::int16_t tracking_power = 0; // 1/100 dBm
};

[[nodiscard]] std::vector<std::uint8_t> build_spectrum_analyzer_settings(SpectrumAnalyzerSettings const &settings);

// The fields of a Reference packet (11, 5 bytes), as the firmware struct lays them out (FW Protocol.hpp:186; the
// firmware's field name misspells "Output"). The firmware keeps the setting in RAM and applies it at its next
// reference update (FW App.cpp:138, Hardware.cpp:378).
struct ReferenceSettings {
  std::uint32_t output_freq_hz = 0; // 0 disables the output
  bool automatic_switch = false;    // switch to the external reference when one is detected
  bool use_external_ref = false;    // force the external reference
};

[[nodiscard]] std::vector<std::uint8_t> build_reference(ReferenceSettings const &settings);

// One point of a stored amplitude calibration table (18/19, 14 bytes; FW Protocol.hpp:519). The firmware sends the
// port 1 and port 2 corrections only; port 3 and port 4 are trailing fields hardware 1 never fills, and the plugin
// ignores them (FW Cal.cpp:112-116). The frequency counts 10 Hz steps, the corrections 0.01 dB (FW Cal.cpp:15-20).
struct CalPoint {
  std::uint8_t total_points = 0;
  std::uint8_t point_num = 0;
  std::uint32_t freq_lsb10hz = 0;
  std::int16_t port1_dbm100 = 0;
  std::int16_t port2_dbm100 = 0;
};

/**
 * Parses one calibration point payload.
 *
 * @param payload the packet's bytes
 *
 * @return the fields, or Code::device_error when the payload is too short
 */
[[nodiscard]] device::Result<CalPoint> parse_cal_point(std::span<std::uint8_t const> payload);

/**
 * Parses the FrequencyCorrection packet (22, 4 bytes): the stored TCXO correction in ppm as a float (FW
 * Protocol.hpp:529, Cal.cpp:174).
 *
 * @param payload the packet's bytes
 *
 * @return the correction, or Code::device_error when the payload is too short
 */
[[nodiscard]] device::Result<float> parse_frequency_correction(std::span<std::uint8_t const> payload);

// The fields of a Generator packet (12, 11 bytes), as the firmware struct lays them out (FW Protocol.hpp:192). The
// amplitude correction is on as the GUI sets it (GUI librevnadriver.cpp:607).
struct GeneratorSettings {
  std::uint64_t frequency = 0;
  std::int16_t cdbm_level = 0; // 1/100 dBm
  std::uint8_t active_port = 0; // 0 off, 1 port 1, 2 port 2
  bool apply_amplitude_correction = true;
};

[[nodiscard]] std::vector<std::uint8_t> build_generator(GeneratorSettings const &settings);

/**
 * The link a device talks over: send one packet, receive packets with a timeout. The USB link implements it (librevna.md
 * §2); the recorder and the replay of a session wrap or replace it; the tests' scripted device stands in for it.
 */
class PacketLink {
public:
  PacketLink() = default;
  PacketLink(PacketLink const &) = delete;
  PacketLink &operator=(PacketLink const &) = delete;
  PacketLink(PacketLink &&) = default;
  PacketLink &operator=(PacketLink &&) = default;
  virtual ~PacketLink() = default;

  /**
   * Sends one packet to the device; the caller's guard has refused the never-send types before it gets here.
   *
   * @param packet the packet
   *
   * @return nothing, or why it could not be sent
   */
  [[nodiscard]] virtual device::Result<void> send(Packet const &packet) = 0;

  /**
   * Waits for one packet. The link reads in slices and drops the debug log beside the data, so a call never leaves the
   * device's transmit FIFO unread for longer than its 100 ms (FW usb.c).
   *
   * @param timeout how long to wait at most
   *
   * @return the packet, nothing when the timeout passed, or why the link failed
   */
  [[nodiscard]] virtual device::Result<std::optional<Packet>> receive(std::chrono::milliseconds timeout) = 0;

  /** Drops what arrived and was not read. */
  virtual void discard_input() = 0;
};

} // namespace rfbench::plugins::librevna

#endif