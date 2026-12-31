#include "librevna_internal.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <utility>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;
using namespace std::chrono_literals;

LibreVnaDevice::LibreVnaDevice(std::unique_ptr<PacketLink> link, Host &host_, LibreVnaOptions options_)
    : commander{std::move(link), options_.command_limit, [this](Packet const &packet) { handle_packet(packet); }}, host{host_}, options{options_} {
  for(Mode const one : {Mode::vna, Mode::sa, Mode::gen}) {
    settings.at(static_cast<std::size_t>(one)) = start_settings(one);
  }
}

LibreVnaDevice::~LibreVnaDevice() {
  // Close sends nothing: the buffered input goes and the link releases the device with it.
  commander.discard_input();
}

void LibreVnaDevice::handle_packet(Packet const &packet) {
  switch(packet.type) {
  case PacketType::VNADatapoint: {
    if(mode != Mode::vna || !pending.has_value()) {
      return; // stale: a sweep no cycle collects
    }
    auto const point = parse_vna_datapoint(packet.payload);
    if(!point.has_value()) {
      pending->lost = true;
      return;
    }
    accumulate_datapoint(point.value(), pending.value());
    return;
  }
  case PacketType::SpectrumAnalyzerResult: {
    if(mode != Mode::sa || !pending.has_value()) {
      return;
    }
    auto const point = parse_spectrum_analyzer_result(packet.payload);
    if(!point.has_value()) {
      pending->lost = true;
      return;
    }
    accumulate_result(point.value(), pending.value());
    return;
  }
  case PacketType::DeviceStatus: {
    auto const status = parse_device_status(packet.payload);
    if(status.has_value()) {
      apply_status(status.value());
    }
    return;
  }
  default:
    return;
  }
}

Result<void> LibreVnaDevice::set_idle() {
  if(auto const done = commander.send_idle(); !done.has_value()) {
    return done;
  }
  pending.reset();
  flags.sweeping = false;
  return {};
}

Result<void> LibreVnaDevice::read_identity() {
  auto const answer = commander.request(PacketType::RequestDeviceInfo, PacketType::DeviceInfo);
  if(!answer.has_value()) {
    return std::unexpected{answer.error()};
  }
  // The version leads the payload in every protocol; an older one is also shorter.
  if(auto const &bytes = answer->payload; bytes.size() >= 2) {
    if(unsigned const told = static_cast<unsigned>(bytes[0]) | (static_cast<unsigned>(bytes[1]) << 8U); told != protocol_version) {
      return std::unexpected{unsupported_error("the device speaks protocol version " + std::to_string(told) + ", the plugin implements version " +
                                               std::to_string(protocol_version) + "; it was written for the firmware 1.6.5")};
    }
  }
  auto const parsed = parse_device_info(answer->payload);
  if(!parsed.has_value()) {
    return std::unexpected{parsed.error()};
  }
  info = parsed.value();
  if(info.hardware_version != 1 || info.num_ports != 2) {
    return std::unexpected{unsupported_error("the device is hardware " + std::to_string(info.hardware_version) + " with " +
                                             std::to_string(info.num_ports) + " ports; the plugin describes the two-port hardware 1 unit")};
  }
  // Writes clamp into these, and std::clamp takes no reversed bounds.
  ModeSettings const network = start_settings(Mode::vna);
  ModeSettings const analyzer = start_settings(Mode::sa);
  std::array const limits{
      std::pair{"frequency", static_cast<double>(info.min_freq_hz) <= std::min(network.start_hz, analyzer.start_hz) &&
                                 static_cast<double>(info.max_freq_hz) >= std::max(network.stop_hz, analyzer.stop_hz)},
      std::pair{"RBW", info.min_rbw_hz <= info.max_rbw_hz},
      std::pair{"IF bandwidth", info.min_ifbw_hz <= info.max_ifbw_hz},
      std::pair{"level", info.cdbm_min <= info.cdbm_max},
      std::pair{"points", info.max_points >= 2},
  };
  for(auto const &[limit, usable] : limits) {
    if(!usable) {
      return std::unexpected{unsupported_error(std::string{"the device reports unusable "} + limit + " limits")};
    }
  }
  firmware = std::format("{}.{}.{}", info.fw_major, info.fw_minor, info.fw_patch);
  hardware = std::format("{} Rev.{}", info.hardware_version, info.hw_revision);
  return {};
}

Result<void> LibreVnaDevice::observe() {
  // No packet is sent.
  auto const deadline = steady_now() + observation_window;
  auto const seen = commander.wait_for(deadline, {PacketType::VNADatapoint, PacketType::SpectrumAnalyzerResult});
  if(!seen.has_value()) {
    return std::unexpected{seen.error()};
  }
  if(seen->has_value()) {
    mode = (*seen)->type == PacketType::VNADatapoint ? Mode::vna : Mode::sa;
    flags.sweeping = true;
  }
  return {}; // anything else or nothing: the plugin's default mode, not sweeping
}

Result<void> LibreVnaDevice::open(Progress &progress) {
  Commander::Call const call{commander, &progress};
  if(auto const done = read_identity(); !done.has_value()) {
    return done;
  }
  auto const status = commander.request(PacketType::RequestDeviceStatus, PacketType::DeviceStatus);
  if(!status.has_value()) {
    return std::unexpected{status.error()};
  }
  auto const parsed = parse_device_status(status->payload);
  if(!parsed.has_value()) {
    return std::unexpected{parsed.error()};
  }
  temp_cpu_c = static_cast<double>(parsed->temp_mcu); // the other fields of an answer are not filled in
  if(auto const seen = observe(); !seen.has_value()) {
    return seen;
  }
  told = flags; // the client reads them first
  couple();     // the device's limits are known now
  current_schema = build_schema(mode);
  host.log(Level::info, "librevna: opened " + current_schema.device_label + " in the " + std::string{mode_id(mode)} + " mode");
  return {};
}

} // namespace rfbench::plugins::librevna
