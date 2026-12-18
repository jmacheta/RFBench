// The device protocol's codec: the framing and the CRC, the pure encode and decode, and the typed
// packets exactly as the firmware v1.6.5 lays them out.

#include "librevna_internal.hpp"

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

// The payload sizes of the firmware's structs (PacketConstants.h, Protocol.hpp).
constexpr std::size_t device_status_len = 6;
constexpr std::size_t spectrum_result_len = 26;
constexpr std::size_t sweep_settings_len = 31;
constexpr std::size_t sa_settings_len = 34;
constexpr std::size_t generator_len = 11;
constexpr std::size_t reference_len = 5;
constexpr std::size_t cal_point_len = 14;
constexpr std::size_t frequency_correction_len = 4;
constexpr std::size_t datapoint_head_len = 12; // frequency 8, cdbm 2, point number 2
constexpr std::size_t datapoint_value_len = 9; // real 4, imag 4, description 1

/**
 * Reads a little-endian integer at an offset of a payload.
 *
 * @param data the payload
 * @param offset where the integer starts
 *
 * @return the integer, or Code::device_error when the payload is too short for it
 */
template <class T> [[nodiscard]] Result<T> read_at(std::span<std::uint8_t const> data, std::size_t offset, std::string_view what) {
  if (offset + sizeof(T) > data.size()) {
    return std::unexpected{device_error("the " + std::string{what} + " payload has " + std::to_string(data.size()) + " bytes, the protocol sends " +
                                        std::to_string(offset + sizeof(T)) + " or more")};
  }
  T value{};
  std::memcpy(&value, data.data() + offset, sizeof(T));
  return value;
}

// Appends a little-endian integer; the object representation of a trivially copyable type is its bytes (the vendor
// device protocol document §3).
template <class T> void put(std::vector<std::uint8_t> &out, T value) {
  auto const bytes = std::bit_cast<std::array<std::uint8_t, sizeof(T)>>(value);
  out.insert(out.end(), bytes.begin(), bytes.end());
}

} // namespace

std::string_view packet_name(PacketType type) {
  switch (type) {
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
  // The firmware update packets, the writes of the stored calibration and correction tables and the manual hardware
  // control; the read directions of the table packets are not sends of the plugin at all.
  switch (type) {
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
  for (std::uint8_t const byte : data) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1U) ^ (crc_polynomial & (0U - static_cast<std::uint32_t>(crc & 1U)));
    }
  }
  return crc ^ crc_initial;
}

Result<std::vector<std::uint8_t>> encode_packet(PacketType type, std::span<std::uint8_t const> payload) {
  auto const total = payload.size() + header_and_type_len + crc_len;
  if (total > 0xFFFF) {
    return std::unexpected{invalid_error("a packet of " + std::to_string(total) + " bytes does not fit the length field")};
  }
  std::vector<std::uint8_t> out;
  out.reserve(total);
  out.push_back(header_byte);
  put<std::uint16_t>(out, static_cast<std::uint16_t>(total));
  out.push_back(static_cast<std::uint8_t>(type));
  out.insert(out.end(), payload.begin(), payload.end());
  // The datapoints carry a zero checksum field: the firmware skips the calculation for them (FW Protocol.cpp:147).
  // The checksum covers everything before the field itself: header, length, type and payload (the vendor device
  // protocol document §3).
  put<std::uint32_t>(out, type == PacketType::VNADatapoint ? 0U : crc32(out));
  return out;
}

void PacketDecoder::feed(std::span<std::uint8_t const> bytes) {
  buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
}

std::optional<Packet> PacketDecoder::next_packet() {
  auto const skip = [this](std::size_t count) { buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(count)); };
  while (true) {
    if (buffer_.empty() || buffer_.front() != header_byte) {
      auto const header = std::ranges::find(buffer_, header_byte);
      buffer_.erase(buffer_.begin(), header);
      if (buffer_.empty()) {
        return std::nullopt;
      }
    }
    if (buffer_.size() < header_and_type_len) {
      return std::nullopt; // the length field has not arrived
    }
    auto const length = static_cast<std::uint16_t>(static_cast<unsigned>(buffer_[1]) | (static_cast<unsigned>(buffer_[2]) << 8U));
    if (length < minimum_packet_length || length > maximum_packet_length) {
      skip(1); // not a length a packet can have: resynchronise one byte at a time (FW Protocol.cpp:54)
      continue;
    }
    if (buffer_.size() < length) {
      return std::nullopt; // a partial packet stays buffered
    }
    auto const type = static_cast<PacketType>(buffer_[3]);
    std::uint32_t crc = 0;
    for (std::size_t index = 0; index < crc_len; ++index) {
      crc |= static_cast<std::uint32_t>(buffer_[length - crc_len + index]) << (8 * index);
    }
    if (type == PacketType::VNADatapoint) {
      if (crc != 0) {
        skip(1);
        continue;
      }
    } else if (crc != crc32({buffer_.data(), length - crc_len})) {
      skip(1);
      continue;
    }
    Packet packet{.type = type, .payload = {buffer_.begin() + static_cast<std::ptrdiff_t>(header_and_type_len),
                                             buffer_.begin() + static_cast<std::ptrdiff_t>(length - crc_len)}};
    skip(length);
    return packet;
  }
}

Result<DeviceInfo> parse_device_info(std::span<std::uint8_t const> payload) {
  DeviceInfo info;
  auto version = read_at<std::uint16_t>(payload, 0, "DeviceInfo");
  if (!version.has_value()) {
    return std::unexpected{version.error()};
  }
  info.protocol_version = version.value();
  // The identity bytes go through read_at like the rest: a payload too short for them is a device error, never a throw.
  auto const fw_major = read_at<std::uint8_t>(payload, 2, "DeviceInfo");
  auto const fw_minor = read_at<std::uint8_t>(payload, 3, "DeviceInfo");
  auto const fw_patch = read_at<std::uint8_t>(payload, 4, "DeviceInfo");
  auto const hardware_version = read_at<std::uint8_t>(payload, 5, "DeviceInfo");
  auto const hw_revision = read_at<std::uint8_t>(payload, 6, "DeviceInfo");
  auto const min_freq = read_at<std::uint64_t>(payload, 7, "DeviceInfo");
  auto const max_freq = read_at<std::uint64_t>(payload, 15, "DeviceInfo");
  auto const min_ifbw = read_at<std::uint32_t>(payload, 23, "DeviceInfo");
  auto const max_ifbw = read_at<std::uint32_t>(payload, 27, "DeviceInfo");
  auto const max_points = read_at<std::uint16_t>(payload, 31, "DeviceInfo");
  auto const cdbm_min = read_at<std::int16_t>(payload, 33, "DeviceInfo");
  auto const cdbm_max = read_at<std::int16_t>(payload, 35, "DeviceInfo");
  auto const min_rbw = read_at<std::uint32_t>(payload, 37, "DeviceInfo");
  auto const max_rbw = read_at<std::uint32_t>(payload, 41, "DeviceInfo");
  auto const num_ports = read_at<std::uint8_t>(payload, 54, "DeviceInfo");
  auto const max_dwell = read_at<std::uint16_t>(payload, 55, "DeviceInfo");
  auto const failure = [](auto const &result) -> Error const * { return result.has_value() ? nullptr : &result.error(); };
  for (Error const *error : {failure(fw_major), failure(fw_minor), failure(fw_patch), failure(hardware_version), failure(hw_revision),
                             failure(min_freq), failure(max_freq), failure(min_ifbw), failure(max_ifbw), failure(max_points),
                             failure(cdbm_min), failure(cdbm_max), failure(min_rbw), failure(max_rbw), failure(num_ports), failure(max_dwell)}) {
    if (error != nullptr) {
      return std::unexpected{*error};
    }
  }
  info.fw_major = fw_major.value();
  info.fw_minor = fw_minor.value();
  info.fw_patch = fw_patch.value();
  info.hardware_version = hardware_version.value();
  info.hw_revision = static_cast<char>(hw_revision.value());
  info.min_freq_hz = min_freq.value();
  info.max_freq_hz = max_freq.value();
  info.min_ifbw_hz = min_ifbw.value();
  info.max_ifbw_hz = max_ifbw.value();
  info.max_points = max_points.value();
  info.cdbm_min = cdbm_min.value();
  info.cdbm_max = cdbm_max.value();
  info.min_rbw_hz = min_rbw.value();
  info.max_rbw_hz = max_rbw.value();
  info.num_ports = num_ports.value();
  info.max_dwell_time_us = max_dwell.value();
  return info;
}

Result<DeviceStatus> parse_device_status(std::span<std::uint8_t const> payload) {
  DeviceStatus status;
  auto const flags = read_at<std::uint8_t>(payload, 0, "DeviceStatus");
  if (!flags.has_value()) {
    return std::unexpected{flags.error()};
  }
  // The hardware 1 member (FW Protocol.hpp:224): the three reference and FPGA bits, then the four status bits.
  status.source_locked = (flags.value() & 0x08U) != 0;
  status.lo_locked = (flags.value() & 0x10U) != 0;
  status.adc_overload = (flags.value() & 0x20U) != 0;
  status.unlevel = (flags.value() & 0x40U) != 0;
  if (payload.size() < 4) {
    return std::unexpected{device_error("the DeviceStatus payload has " + std::to_string(payload.size()) + " bytes, hardware 1 uses the first 4")};
  }
  status.temp_source = payload.at(1);
  status.temp_lo = payload.at(2);
  status.temp_mcu = payload.at(3);
  if (payload.size() > device_status_len) {
    return std::unexpected{device_error("the DeviceStatus payload has " + std::to_string(payload.size()) + " bytes, the protocol sends " +
                                        std::to_string(device_status_len))};
  }
  return status;
}

Result<VnaDatapoint> parse_vna_datapoint(std::span<std::uint8_t const> payload) {
  VnaDatapoint point;
  auto const frequency = read_at<std::int64_t>(payload, 0, "VNADatapoint");
  auto const cdbm = read_at<std::int16_t>(payload, 8, "VNADatapoint");
  auto const point_num = read_at<std::uint16_t>(payload, 10, "VNADatapoint");
  for (Error const *error : {frequency.has_value() ? nullptr : &frequency.error(), cdbm.has_value() ? nullptr : &cdbm.error(),
                             point_num.has_value() ? nullptr : &point_num.error()}) {
    if (error != nullptr) {
      return std::unexpected{*error};
    }
  }
  point.frequency_or_us = frequency.value();
  point.cdbm = cdbm.value();
  point.point_num = point_num.value();
  if (payload.size() < datapoint_head_len || (payload.size() - datapoint_head_len) % datapoint_value_len != 0) {
    return std::unexpected{device_error("the VNADatapoint payload of " + std::to_string(payload.size()) + " bytes is not 12 plus 9 per value")};
  }
  auto const count = (payload.size() - datapoint_head_len) / datapoint_value_len;
  point.real.resize(count);
  point.imag.resize(count);
  point.descr.resize(count);
  for (std::size_t index = 0; index < count; ++index) {
    auto const real = read_at<float>(payload, datapoint_head_len + (index * 4), "VNADatapoint");
    auto const imag = read_at<float>(payload, datapoint_head_len + (count * 4) + (index * 4), "VNADatapoint");
    if (!real.has_value() || !imag.has_value()) {
      return std::unexpected{real.has_value() ? imag.error() : real.error()};
    }
    point.real.at(index) = real.value();
    point.imag.at(index) = imag.value();
    point.descr.at(index) = payload.at(datapoint_head_len + (count * 8) + index);
  }
  return point;
}

Result<SpectrumAnalyzerPoint> parse_spectrum_analyzer_result(std::span<std::uint8_t const> payload) {
  SpectrumAnalyzerPoint point;
  for (std::size_t index = 0; index < point.levels.size(); ++index) {
    auto const level = read_at<float>(payload, index * 4, "SpectrumAnalyzerResult");
    if (!level.has_value()) {
      return std::unexpected{level.error()};
    }
    point.levels.at(index) = level.value();
  }
  auto const frequency = read_at<std::int64_t>(payload, 16, "SpectrumAnalyzerResult");
  auto const point_num = read_at<std::uint16_t>(payload, 24, "SpectrumAnalyzerResult");
  for (Error const *error : {frequency.has_value() ? nullptr : &frequency.error(), point_num.has_value() ? nullptr : &point_num.error()}) {
    if (error != nullptr) {
      return std::unexpected{*error};
    }
  }
  point.frequency_or_us = frequency.value();
  point.point_num = point_num.value();
  if (payload.size() < spectrum_result_len) {
    return std::unexpected{device_error("the SpectrumAnalyzerResult payload has " + std::to_string(payload.size()) + " bytes, the protocol sends " +
                                        std::to_string(spectrum_result_len))};
  }
  return point;
}

std::optional<std::complex<double>> receiver_value(VnaDatapoint const &point, std::uint8_t stage, std::uint8_t mask) {
  for (std::size_t index = 0; index < point.descr.size(); ++index) {
    auto const descr = static_cast<unsigned>(point.descr.at(index));
    if ((descr >> stage_shift) != static_cast<unsigned>(stage) || (descr & static_cast<unsigned>(mask)) != mask) {
      continue;
    }
    return std::complex<double>(point.real.at(index), point.imag.at(index));
  }
  return std::nullopt;
}

std::vector<std::uint8_t> build_sweep_settings(SweepSettings const &settings) {
  std::vector<std::uint8_t> out;
  out.reserve(sweep_settings_len);
  put<std::uint64_t>(out, settings.f_start);
  put<std::uint64_t>(out, settings.f_stop);
  put<std::uint16_t>(out, settings.points);
  put<std::uint32_t>(out, settings.if_bandwidth);
  put<std::int16_t>(out, settings.cdbm_excitation_start);
  // The configuration byte (FW Protocol.hpp:161): the sync master and the sync mode stay 0: the plugin sends no
  // compound-device commands.
  put<std::uint8_t>(out, static_cast<std::uint8_t>((settings.standby ? 0x01U : 0U) | (settings.suppress_peaks ? 0x04U : 0U) |
                                                    (settings.fixed_power ? 0x08U : 0U) | (settings.log_sweep ? 0x10U : 0U)));
  put<std::uint16_t>(out, settings.stages_word);
  put<std::int16_t>(out, settings.cdbm_excitation_stop);
  put<std::uint16_t>(out, settings.dwell_time_us);
  return out;
}

std::vector<std::uint8_t> build_spectrum_analyzer_settings(SpectrumAnalyzerSettings const &settings) {
  std::vector<std::uint8_t> out;
  out.reserve(sa_settings_len);
  put<std::uint64_t>(out, settings.f_start);
  put<std::uint64_t>(out, settings.f_stop);
  put<std::uint32_t>(out, settings.rbw);
  put<std::uint16_t>(out, settings.points);
  // The configuration word (FW Protocol.hpp:475): the sync mode and the sync master stay 0.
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
  // The configuration byte (FW Protocol.hpp:188): bit 0 the automatic switch, bit 1 the forced external reference.
  put<std::uint8_t>(out, static_cast<std::uint8_t>((settings.automatic_switch ? 0x01U : 0U) | (settings.use_external_ref ? 0x02U : 0U)));
  return out;
}

Result<CalPoint> parse_cal_point(std::span<std::uint8_t const> payload) {
  CalPoint point;
  auto const total = read_at<std::uint8_t>(payload, 0, "calibration point");
  auto const number = read_at<std::uint8_t>(payload, 1, "calibration point");
  auto const freq = read_at<std::uint32_t>(payload, 2, "calibration point");
  auto const port1 = read_at<std::int16_t>(payload, 6, "calibration point");
  auto const port2 = read_at<std::int16_t>(payload, 8, "calibration point");
  for (Error const *error : {total.has_value() ? nullptr : &total.error(), number.has_value() ? nullptr : &number.error(),
                             freq.has_value() ? nullptr : &freq.error(), port1.has_value() ? nullptr : &port1.error(),
                             port2.has_value() ? nullptr : &port2.error()}) {
    if (error != nullptr) {
      return std::unexpected{*error};
    }
  }
  point.total_points = total.value();
  point.point_num = number.value();
  point.freq_lsb10hz = freq.value();
  point.port1_dbm100 = port1.value();
  point.port2_dbm100 = port2.value();
  // The payload is 14 bytes: the two port 3 and port 4 corrections trail and the firmware leaves them unfilled.
  if (payload.size() < cal_point_len) {
    return std::unexpected{device_error("the calibration point payload has " + std::to_string(payload.size()) + " bytes, the protocol sends " +
                                        std::to_string(cal_point_len))};
  }
  return point;
}

Result<float> parse_frequency_correction(std::span<std::uint8_t const> payload) {
  auto const ppm = read_at<float>(payload, 0, "FrequencyCorrection");
  if (!ppm.has_value()) {
    return std::unexpected{ppm.error()};
  }
  if (payload.size() < frequency_correction_len) {
    return std::unexpected{device_error("the FrequencyCorrection payload has " + std::to_string(payload.size()) + " bytes, the protocol sends " +
                                        std::to_string(frequency_correction_len))};
  }
  return ppm.value();
}

std::vector<std::uint8_t> build_generator(GeneratorSettings const &settings) {
  std::vector<std::uint8_t> out;
  out.reserve(generator_len);
  put<std::uint64_t>(out, settings.frequency);
  put<std::int16_t>(out, settings.cdbm_level);
  // The configuration byte (FW Protocol.hpp:195): the active port, 0 for off, and the amplitude correction.
  put<std::uint8_t>(
      out, static_cast<std::uint8_t>((static_cast<unsigned>(settings.active_port) & active_port_mask) | (settings.apply_amplitude_correction ? 0x08U : 0U)));
  return out;
}

} // namespace rfbench::plugins::librevna