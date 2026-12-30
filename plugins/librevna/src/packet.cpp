// The packets are as the firmware v1.6.5 lays them out.

#include "librevna_internal.hpp"
#include "rfbench/transport/contract.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <span>
#include <utility>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

namespace {

constexpr std::uint8_t header_byte = 0x5A;
constexpr std::size_t header_and_type_len = 4; // header 1, length 2, type 1
constexpr std::size_t crc_len = 4;
constexpr std::uint32_t crc_polynomial = 0xEDB88320;
constexpr std::uint32_t crc_initial = 0xFFFFFFFF; // the init and the final XOR of CRC-32/ISO-HDLC
constexpr unsigned stage_shift = 5;               // the description byte: bits 5-7 the stage, 0-4 the sources (FW Protocol.hpp:43)
constexpr unsigned active_port_mask = 0x07;       // the Generator config byte: bits 0-2 the active port (FW Protocol.hpp:195)

// PacketConstants.h, Protocol.hpp
constexpr std::size_t device_info_len = 57;
constexpr std::size_t device_status_len = 6;
constexpr std::size_t device_status_used = 4; // what hardware 1 fills
constexpr std::size_t spectrum_result_len = 26;
constexpr std::size_t sweep_settings_len = 31;
constexpr std::size_t sa_settings_len = 34;
constexpr std::size_t generator_len = 11;
constexpr std::size_t reference_len = 5;
constexpr std::size_t cal_point_len = 14;
constexpr std::size_t frequency_correction_len = 4;
constexpr std::size_t datapoint_head_len = 12; // frequency 8, cdbm 2, point number 2
constexpr std::size_t datapoint_value_len = 9; // real 4, imag 4, description 1

[[nodiscard]] Result<void> check_size(std::span<std::uint8_t const> payload, std::size_t least, std::string_view what) {
  if(payload.size() < least) {
    return std::unexpected{device_error("the " + std::string{what} + " payload has " + std::to_string(payload.size()) +
                                        " bytes, the protocol sends " + std::to_string(least) + " or more")};
  }
  return {};
}

// Little-endian.
template <class T> [[nodiscard]] T load(std::span<std::uint8_t const> data, std::size_t offset) RFBENCH_PRE(offset + sizeof(T) <= data.size()) {
  T value{};
  std::memcpy(&value, data.data() + offset, sizeof(T));
  return value;
}

// Little-endian.
template <class T> void put(std::vector<std::uint8_t> &out, T value) {
  auto const bytes = std::bit_cast<std::array<std::uint8_t, sizeof(T)>>(value);
  out.insert(out.end(), bytes.begin(), bytes.end());
}

} // namespace

std::string_view packet_name(PacketType type) {
  switch(type) {
  case PacketType::None:
    return "None";
  case PacketType::SweepSettings:
    return "SweepSettings";
  case PacketType::ManualStatus:
    return "ManualStatus";
  case PacketType::ManualControl:
    return "ManualControl";
  case PacketType::DeviceInfo:
    return "DeviceInfo";
  case PacketType::FirmwarePacket:
    return "FirmwarePacket";
  case PacketType::Ack:
    return "Ack";
  case PacketType::ClearFlash:
    return "ClearFlash";
  case PacketType::PerformFirmwareUpdate:
    return "PerformFirmwareUpdate";
  case PacketType::Nack:
    return "Nack";
  case PacketType::Reference:
    return "Reference";
  case PacketType::Generator:
    return "Generator";
  case PacketType::SpectrumAnalyzerSettings:
    return "SpectrumAnalyzerSettings";
  case PacketType::SpectrumAnalyzerResult:
    return "SpectrumAnalyzerResult";
  case PacketType::RequestDeviceInfo:
    return "RequestDeviceInfo";
  case PacketType::RequestSourceCal:
    return "RequestSourceCal";
  case PacketType::RequestReceiverCal:
    return "RequestReceiverCal";
  case PacketType::SourceCalPoint:
    return "SourceCalPoint";
  case PacketType::ReceiverCalPoint:
    return "ReceiverCalPoint";
  case PacketType::SetIdle:
    return "SetIdle";
  case PacketType::RequestFrequencyCorrection:
    return "RequestFrequencyCorrection";
  case PacketType::FrequencyCorrection:
    return "FrequencyCorrection";
  case PacketType::RequestDeviceConfiguration:
    return "RequestDeviceConfiguration";
  case PacketType::DeviceConfiguration:
    return "DeviceConfiguration";
  case PacketType::DeviceStatus:
    return "DeviceStatus";
  case PacketType::RequestDeviceStatus:
    return "RequestDeviceStatus";
  case PacketType::VNADatapoint:
    return "VNADatapoint";
  case PacketType::SetTrigger:
    return "SetTrigger";
  case PacketType::ClearTrigger:
    return "ClearTrigger";
  case PacketType::StopStatusUpdates:
    return "StopStatusUpdates";
  case PacketType::StartStatusUpdates:
    return "StartStatusUpdates";
  case PacketType::InitiateSweep:
    return "InitiateSweep";
  case PacketType::PerformAction:
    return "PerformAction";
  case PacketType::ResetDeviceConfiguration:
    return "ResetDeviceConfiguration";
  }
  return "unknown";
}

bool is_never_sent(PacketType type) {
  // The firmware update packets, the writes of the stored calibration and correction tables and the manual hardware control.
  switch(type) {
  case PacketType::ManualControl:
  case PacketType::FirmwarePacket:
  case PacketType::ClearFlash:
  case PacketType::PerformFirmwareUpdate:
  case PacketType::SourceCalPoint:
  case PacketType::ReceiverCalPoint:
  case PacketType::FrequencyCorrection:
    return true;
  default:
    return false;
  }
}

std::uint32_t crc32(std::span<std::uint8_t const> data) {
  std::uint32_t crc = crc_initial;
  for(std::uint8_t const byte : data) {
    crc ^= byte;
    for(int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1U) ^ (crc_polynomial & (0U - static_cast<std::uint32_t>(crc & 1U)));
    }
  }
  return crc ^ crc_initial;
}

Result<std::vector<std::uint8_t>> encode_packet(PacketType type, std::span<std::uint8_t const> payload) {
  auto const total = payload.size() + header_and_type_len + crc_len;
  if(total > 0xFFFF) {
    return std::unexpected{invalid_error("a packet of " + std::to_string(total) + " bytes does not fit the length field")};
  }
  std::vector<std::uint8_t> out;
  out.reserve(total);
  out.push_back(header_byte);
  put<std::uint16_t>(out, static_cast<std::uint16_t>(total));
  out.push_back(static_cast<std::uint8_t>(type));
  out.insert(out.end(), payload.begin(), payload.end());
  // The firmware skips the checksum of datapoints (FW Protocol.cpp:147); it covers everything before its field.
  put<std::uint32_t>(out, type == PacketType::VNADatapoint ? 0U : crc32(out));
  return out;
}

void PacketDecoder::feed(std::span<std::uint8_t const> bytes) { bytes_held.insert(bytes_held.end(), bytes.begin(), bytes.end()); }

std::optional<Packet> PacketDecoder::next_packet() {
  auto const skip = [this](std::size_t count) { bytes_held.erase(bytes_held.begin(), bytes_held.begin() + static_cast<std::ptrdiff_t>(count)); };
  while(true) {
    if(bytes_held.empty() || bytes_held.front() != header_byte) {
      auto const header = std::ranges::find(bytes_held, header_byte);
      bytes_held.erase(bytes_held.begin(), header);
      if(bytes_held.empty()) {
        return std::nullopt;
      }
    }
    if(bytes_held.size() < header_and_type_len) {
      return std::nullopt; // the length field has not arrived
    }
    auto const length = static_cast<std::uint16_t>(static_cast<unsigned>(bytes_held[1]) | (static_cast<unsigned>(bytes_held[2]) << 8U));
    if(length < minimum_packet_length || length > maximum_packet_length) {
      skip(1); // not a length a packet can have: resynchronise one byte at a time (FW Protocol.cpp:54)
      continue;
    }
    if(bytes_held.size() < length) {
      return std::nullopt; // a partial packet stays buffered
    }
    auto const type = static_cast<PacketType>(bytes_held[3]);
    std::uint32_t crc = 0;
    for(std::size_t index = 0; index < crc_len; ++index) {
      crc |= static_cast<std::uint32_t>(bytes_held[length - crc_len + index]) << (8 * index);
    }
    if(type == PacketType::VNADatapoint) {
      if(crc != 0) {
        skip(1);
        continue;
      }
    } else if(crc != crc32({bytes_held.data(), length - crc_len})) {
      skip(1);
      continue;
    }
    Packet packet{.type = type,
                  .payload = {bytes_held.begin() + static_cast<std::ptrdiff_t>(header_and_type_len),
                              bytes_held.begin() + static_cast<std::ptrdiff_t>(length - crc_len)}};
    skip(length);
    return packet;
  }
}

// NOLINTBEGIN(readability-magic-numbers): the offsets of the fields in the firmware structs
Result<DeviceInfo> parse_device_info(std::span<std::uint8_t const> payload) {
  if(auto const sized = check_size(payload, device_info_len, "DeviceInfo"); !sized.has_value()) {
    return std::unexpected{sized.error()};
  }
  DeviceInfo info;
  info.protocol_version = load<std::uint16_t>(payload, 0);
  info.fw_major = load<std::uint8_t>(payload, 2);
  info.fw_minor = load<std::uint8_t>(payload, 3);
  info.fw_patch = load<std::uint8_t>(payload, 4);
  info.hardware_version = load<std::uint8_t>(payload, 5);
  info.hw_revision = load<char>(payload, 6);
  info.min_freq_hz = load<std::uint64_t>(payload, 7);
  info.max_freq_hz = load<std::uint64_t>(payload, 15);
  info.min_ifbw_hz = load<std::uint32_t>(payload, 23);
  info.max_ifbw_hz = load<std::uint32_t>(payload, 27);
  info.max_points = load<std::uint16_t>(payload, 31);
  info.cdbm_min = load<std::int16_t>(payload, 33);
  info.cdbm_max = load<std::int16_t>(payload, 35);
  info.min_rbw_hz = load<std::uint32_t>(payload, 37);
  info.max_rbw_hz = load<std::uint32_t>(payload, 41);
  info.num_ports = load<std::uint8_t>(payload, 54);
  info.max_dwell_time_us = load<std::uint16_t>(payload, 55);
  return info;
}

Result<DeviceStatus> parse_device_status(std::span<std::uint8_t const> payload) {
  if(auto const sized = check_size(payload, device_status_used, "DeviceStatus"); !sized.has_value()) {
    return std::unexpected{sized.error()};
  }
  if(payload.size() > device_status_len) {
    return std::unexpected{device_error("the DeviceStatus payload has " + std::to_string(payload.size()) + " bytes, the protocol sends " +
                                        std::to_string(device_status_len))};
  }
  DeviceStatus status;
  // The hardware 1 member (FW Protocol.hpp:224): the three reference and FPGA bits, then the four status bits.
  auto const flags = payload[0];
  status.source_locked = (flags & 0x08U) != 0;
  status.lo_locked = (flags & 0x10U) != 0;
  status.adc_overload = (flags & 0x20U) != 0;
  status.unlevel = (flags & 0x40U) != 0;
  status.temp_source = payload[1];
  status.temp_lo = payload[2];
  status.temp_mcu = payload[3];
  return status;
}

Result<VnaDatapoint> parse_vna_datapoint(std::span<std::uint8_t const> payload) {
  if(payload.size() < datapoint_head_len || (payload.size() - datapoint_head_len) % datapoint_value_len != 0) {
    return std::unexpected{device_error("the VNADatapoint payload of " + std::to_string(payload.size()) + " bytes is not 12 plus 9 per value")};
  }
  VnaDatapoint point;
  point.frequency_or_us = load<std::int64_t>(payload, 0);
  point.cdbm = load<std::int16_t>(payload, 8);
  point.point_num = load<std::uint16_t>(payload, 10);
  auto const count = (payload.size() - datapoint_head_len) / datapoint_value_len;
  point.real.resize(count);
  point.imag.resize(count);
  point.descr.resize(count);
  for(std::size_t index = 0; index < count; ++index) {
    point.real.at(index) = load<float>(payload, datapoint_head_len + (index * 4));
    point.imag.at(index) = load<float>(payload, datapoint_head_len + (count * 4) + (index * 4));
    point.descr.at(index) = payload[datapoint_head_len + (count * 8) + index];
  }
  return point;
}

Result<SpectrumAnalyzerPoint> parse_spectrum_analyzer_result(std::span<std::uint8_t const> payload) {
  if(auto const sized = check_size(payload, spectrum_result_len, "SpectrumAnalyzerResult"); !sized.has_value()) {
    return std::unexpected{sized.error()};
  }
  SpectrumAnalyzerPoint point;
  for(std::size_t index = 0; index < point.levels.size(); ++index) {
    point.levels.at(index) = load<float>(payload, index * 4);
  }
  point.frequency_or_us = load<std::int64_t>(payload, 16);
  point.point_num = load<std::uint16_t>(payload, 24);
  return point;
}

// NOLINTEND(readability-magic-numbers)

std::optional<std::complex<double>> receiver_value(VnaDatapoint const &point, std::uint8_t stage, std::uint8_t mask) {
  for(std::size_t index = 0; index < point.descr.size(); ++index) {
    auto const descr = static_cast<unsigned>(point.descr.at(index));
    if((descr >> stage_shift) != static_cast<unsigned>(stage) || (descr & static_cast<unsigned>(mask)) != mask) {
      continue;
    }
    return std::complex<double>(point.real.at(index), point.imag.at(index));
  }
  return std::nullopt;
}

std::vector<std::uint8_t> build_sweep_settings(SweepSettings const &settings) {
  RFBENCH_ASSERT(settings.points >= 2);
  std::vector<std::uint8_t> out;
  out.reserve(sweep_settings_len);
  put<std::uint64_t>(out, settings.f_start);
  put<std::uint64_t>(out, settings.f_stop);
  put<std::uint16_t>(out, settings.points);
  put<std::uint32_t>(out, settings.if_bandwidth);
  put<std::int16_t>(out, settings.cdbm_excitation_start);
  // FW Protocol.hpp:161; the sync master and mode stay 0: the plugin sends no compound-device commands.
  put<std::uint8_t>(out, static_cast<std::uint8_t>((settings.standby ? 0x01U : 0U) | (settings.suppress_peaks ? 0x04U : 0U) |
                                                   (settings.fixed_power ? 0x08U : 0U) | (settings.log_sweep ? 0x10U : 0U)));
  put<std::uint16_t>(out, settings.stages_word);
  put<std::int16_t>(out, settings.cdbm_excitation_stop);
  put<std::uint16_t>(out, settings.dwell_time_us);
  RFBENCH_ASSERT(out.size() == sweep_settings_len);
  return out;
}

std::vector<std::uint8_t> build_spectrum_analyzer_settings(SpectrumAnalyzerSettings const &settings) {
  std::vector<std::uint8_t> out;
  out.reserve(sa_settings_len);
  put<std::uint64_t>(out, settings.f_start);
  put<std::uint64_t>(out, settings.f_stop);
  put<std::uint32_t>(out, settings.rbw);
  put<std::uint16_t>(out, settings.points);
  // FW Protocol.hpp:475; the sync mode and the sync master stay 0.
  auto const config = static_cast<std::uint16_t>(
      (static_cast<unsigned>(settings.window) & 0x03U) | (settings.signal_id ? 0x04U : 0U) | (static_cast<unsigned>(settings.detector) << 3U) |
      (settings.use_dft ? 0x40U : 0U) | (settings.apply_receiver_correction ? 0x80U : 0U) | (settings.tracking_generator ? 0x100U : 0U) |
      (settings.apply_source_correction ? 0x200U : 0U) | ((static_cast<unsigned>(settings.tracking_generator_port) & 0x03U) << 10U));
  put<std::uint16_t>(out, config);
  put<std::int64_t>(out, settings.tracking_generator_offset);
  put<std::int16_t>(out, settings.tracking_power);
  return out;
}

std::vector<std::uint8_t> build_reference(ReferenceSettings const &settings) {
  std::vector<std::uint8_t> out;
  out.reserve(reference_len);
  put<std::uint32_t>(out, settings.output_freq_hz);
  // FW Protocol.hpp:188: bit 0 the automatic switch, bit 1 the forced external reference.
  put<std::uint8_t>(out, static_cast<std::uint8_t>((settings.automatic_switch ? 0x01U : 0U) | (settings.use_external_ref ? 0x02U : 0U)));
  return out;
}

// NOLINTBEGIN(readability-magic-numbers): the offsets of the fields in the firmware structs
Result<CalPoint> parse_cal_point(std::span<std::uint8_t const> payload) {
  // 14 bytes: the trailing port 3 and port 4 corrections are left unfilled by the firmware.
  if(auto const sized = check_size(payload, cal_point_len, "calibration point"); !sized.has_value()) {
    return std::unexpected{sized.error()};
  }
  return CalPoint{.total_points = load<std::uint8_t>(payload, 0),
                  .point_num = load<std::uint8_t>(payload, 1),
                  .freq_lsb10hz = load<std::uint32_t>(payload, 2),
                  .port1_dbm100 = load<std::int16_t>(payload, 6),
                  .port2_dbm100 = load<std::int16_t>(payload, 8)};
}

// NOLINTEND(readability-magic-numbers)

Result<float> parse_frequency_correction(std::span<std::uint8_t const> payload) {
  if(auto const sized = check_size(payload, frequency_correction_len, "FrequencyCorrection"); !sized.has_value()) {
    return std::unexpected{sized.error()};
  }
  return load<float>(payload, 0);
}

std::vector<std::uint8_t> build_generator(GeneratorSettings const &settings) {
  RFBENCH_ASSERT(settings.active_port <= 2);
  std::vector<std::uint8_t> out;
  out.reserve(generator_len);
  put<std::uint64_t>(out, settings.frequency);
  put<std::int16_t>(out, settings.cdbm_level);
  // FW Protocol.hpp:195: the active port, 0 for off, and the amplitude correction.
  put<std::uint8_t>(out, static_cast<std::uint8_t>((static_cast<unsigned>(settings.active_port) & active_port_mask) |
                                                   (settings.apply_amplitude_correction ? 0x08U : 0U)));
  RFBENCH_ASSERT(out.size() == generator_len);
  return out;
}

} // namespace rfbench::plugins::librevna
