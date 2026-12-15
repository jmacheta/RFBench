// The LibreVnaDevice: the packet layer over the link, the open sequence and close (librevna.md §2b).

#include "librevna_internal.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;
using namespace std::chrono_literals;

namespace {

Error stopped() { return Error{.code = Code::cancelled, .message = "librevna: stopped", .id = ""}; }

} // namespace

LibreVnaDevice::LibreVnaDevice(std::unique_ptr<PacketLink> link_, Host &host_, LibreVnaOptions options_)
    : link{std::move(link_)}, host{host_}, options{options_} {
  apply_defaults();
}

LibreVnaDevice::~LibreVnaDevice() {
  // Close sends nothing (librevna.md §2b): the buffered input goes and the link releases the device with it.
  if (link != nullptr) {
    link->discard_input();
  }
}

bool LibreVnaDevice::stop_requested() const {
  // Only close and cancel end a running call (device model §4.2); pause and idle belong to acquire, which handles them
  // itself, and a read or write passes them.
  auto const stop = current != nullptr ? current->stop_requested() : StopReason::none;
  return stop == StopReason::close || stop == StopReason::cancel;
}

Result<void> LibreVnaDevice::command(Packet const &packet, device::Sink *sink) {
  if (is_never_sent(packet.type)) {
    return std::unexpected{device_error("refusing to send " + std::string{packet_name(packet.type)} + ": it is on the never-send list")};
  }
  // The device drops a packet when its 6 KB transmit FIFO is full, an Ack with it (FW usb.c:244); the send goes out once
  // more before the missing Ack is a timeout. Every packet the plugin sends is idempotent to a second send.
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (auto const sent = link->send(packet); !sent.has_value()) {
      return std::unexpected{sent.error()};
    }
    auto const deadline = steady_now() + command_limit;
    while (true) {
      if (stop_requested()) {
        return std::unexpected{stopped()};
      }
      auto const now = steady_now();
      if (now >= deadline) {
        break; // no Ack arrived: the send goes out once more
      }
      auto const received = link->receive(std::min(link_slice, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)));
      if (!received.has_value()) {
        return std::unexpected{received.error()};
      }
      if (!received->has_value()) {
        continue;
      }
      Packet const &got = received->value();
      if (got.type == PacketType::Ack) {
        return {};
      }
      if (got.type == PacketType::Nack) {
        return std::unexpected{device_error("the device refused " + std::string{packet_name(packet.type)} + " (Nack)")};
      }
      handle_packet(got, sink); // what arrives beside the answer: datapoints join a pending cycle, status updates the copies
    }
  }
  return std::unexpected{Error{.code = Code::timeout,
                               .message = "librevna: the device did not answer " + std::string{packet_name(packet.type)},
                               .id = ""}};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the request and the answer it waits for are two packets of the firmware
Result<Packet> LibreVnaDevice::request(PacketType type, PacketType data_type, device::Sink *sink) {
  if (auto const done = command(Packet{.type = type, .payload = {}}, sink); !done.has_value()) {
    return std::unexpected{done.error()};
  }
  // The firmware answers a request with the Ack first and then the data packet (FW App.cpp:160). The device drops a
  // packet when its transmit FIFO is full, an answer with it (FW usb.c:244): the request goes out once more before the
  // missing data packet is a timeout; the resend's second Ack is ignored by the wait.
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (attempt > 0) {
      auto const resent = link->send(Packet{.type = type, .payload = {}});
      if (!resent.has_value()) {
        return std::unexpected{resent.error()};
      }
    }
    auto const deadline = steady_now() + command_limit;
    while (true) {
      if (stop_requested()) {
        return std::unexpected{stopped()};
      }
      auto const now = steady_now();
      if (now >= deadline) {
        break; // no data packet arrived: the request goes out once more
      }
      auto const received = link->receive(std::min(link_slice, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)));
      if (!received.has_value()) {
        return std::unexpected{received.error()};
      }
      if (!received->has_value()) {
        continue;
      }
      Packet const &got = received->value();
      if (got.type == data_type) {
        return got;
      }
      handle_packet(got, sink);
    }
  }
  return std::unexpected{Error{.code = Code::timeout,
                               .message = "librevna: the device did not answer " + std::string{packet_name(type)},
                               .id = ""}};
}

void LibreVnaDevice::handle_packet(Packet const &packet, device::Sink *sink) {
  switch (packet.type) {
  case PacketType::VNADatapoint: {
    if (mode != Mode::vna || !pending.has_value()) {
      return; // stale: a sweep no cycle collects
    }
    auto const point = parse_vna_datapoint(packet.payload);
    if (!point.has_value()) {
      pending->lost = true;
      return;
    }
    accumulate_datapoint(point.value(), pending.value());
    return;
  }
  case PacketType::SpectrumAnalyzerResult: {
    if (mode != Mode::sa || !pending.has_value()) {
      return;
    }
    auto const point = parse_spectrum_analyzer_result(packet.payload);
    if (!point.has_value()) {
      pending->lost = true;
      return;
    }
    accumulate_result(point.value(), pending.value());
    return;
  }
  case PacketType::DeviceStatus: {
    auto const status = parse_device_status(packet.payload);
    if (status.has_value()) {
      apply_status(status.value(), sink);
    }
    return;
  }
  default:
    return; // Ack, Nack and the packets the plugin never sends need no handling
  }
}

Result<void> LibreVnaDevice::set_idle() {
  Current const no_abort{*this, nullptr};
  return command(Packet{.type = PacketType::SetIdle, .payload = {}});
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the request and the point packet it answers are two packets of the firmware's enum
Result<std::vector<CalPoint>> LibreVnaDevice::read_cal_points(PacketType request_type, PacketType point_type, device::Sink *sink) {
  if (auto const done = command(Packet{.type = request_type, .payload = {}}, sink); !done.has_value()) {
    return std::unexpected{done.error()};
  }
  // The firmware answers the request with the Ack and then one point packet per point, the first naming the count
  // (FW App.cpp:237, Cal.cpp:107); an empty table answers nothing and the deadline ends the collection.
  std::vector<CalPoint> rows;
  auto const deadline = steady_now() + command_limit;
  while (true) {
    if (stop_requested()) {
      return std::unexpected{stopped()};
    }
    auto const now = steady_now();
    if (now >= deadline) {
      break;
    }
    auto const received = link->receive(std::min(link_slice, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)));
    if (!received.has_value()) {
      return std::unexpected{received.error()};
    }
    if (!received->has_value()) {
      continue;
    }
    Packet const &got = received->value();
    if (got.type != point_type) {
      handle_packet(got, sink); // what arrives beside the table: datapoints join a pending cycle, status updates the copies
      continue;
    }
    auto const point = parse_cal_point(got.payload);
    if (!point.has_value()) {
      return std::unexpected{point.error()};
    }
    rows.push_back(point.value());
    if (rows.size() >= point.value().total_points) {
      return rows;
    }
  }
  if (rows.empty()) {
    return rows; // the device holds no points: the table reads empty
  }
  return std::unexpected{Error{.code = Code::timeout,
                               .message = "librevna: the device did not answer " + std::string{packet_name(request_type)} + " completely",
                               .id = ""}};
}

Result<void> LibreVnaDevice::read_identity() {
  auto const answer = request(PacketType::RequestDeviceInfo, PacketType::DeviceInfo);
  if (!answer.has_value()) {
    return std::unexpected{answer.error()};
  }
  auto const parsed = parse_device_info(answer->payload);
  if (!parsed.has_value()) {
    return std::unexpected{parsed.error()};
  }
  info = parsed.value();
  if (info.protocol_version != protocol_version) {
    return std::unexpected{unsupported_error("the device speaks protocol version " + std::to_string(info.protocol_version) +
                                             ", the plugin implements version " + std::to_string(protocol_version) +
                                             "; it was written for the firmware 1.6.5")};
  }
  if (info.hardware_version != 1 || info.num_ports != 2) {
    return std::unexpected{unsupported_error("the device is hardware " + std::to_string(info.hardware_version) + " with " +
                                             std::to_string(info.num_ports) + " ports; the plugin describes the two-port hardware 1 unit")};
  }
  firmware = std::format("{}.{}.{}", info.fw_major, info.fw_minor, info.fw_patch);
  hardware = std::format("{} Rev.{}", info.hardware_version, info.hw_revision);
  return {};
}

Result<void> LibreVnaDevice::observe() {
  // The passive look at what the device is doing (librevna.md §2b): no packet is sent, the window is 100 ms.
  auto const deadline = steady_now() + observation_window;
  while (steady_now() < deadline) {
    if (stop_requested()) {
      return std::unexpected{stopped()};
    }
    auto const received = link->receive(std::min(link_slice, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - steady_now())));
    if (!received.has_value()) {
      return std::unexpected{received.error()};
    }
    if (!received->has_value()) {
      continue;
    }
    Packet const &got = received->value();
    if (got.type == PacketType::VNADatapoint) {
      mode = Mode::vna;
      sweeping = true;
      return {};
    }
    if (got.type == PacketType::SpectrumAnalyzerResult) {
      mode = Mode::sa;
      sweeping = true;
      return {};
    }
    handle_packet(got, nullptr);
  }
  return {}; // anything else or nothing: the plugin's default mode, not sweeping
}

Result<void> LibreVnaDevice::open(Progress &progress) {
  Current const guard{*this, &progress};
  if (auto const done = read_identity(); !done.has_value()) {
    return done;
  }
  auto const status = request(PacketType::RequestDeviceStatus, PacketType::DeviceStatus);
  if (!status.has_value()) {
    return std::unexpected{status.error()};
  }
  auto const parsed = parse_device_status(status->payload);
  if (!parsed.has_value()) {
    return std::unexpected{parsed.error()};
  }
  apply_status(parsed.value(), nullptr);
  if (auto const seen = observe(); !seen.has_value()) {
    return seen;
  }
  current_schema = build_schema(mode);
  host.log(Level::info, "librevna: opened " + current_schema.device_label + " in the " + std::string{mode_id(mode)} + " mode");
  return {};
}

} // namespace rfbench::plugins::librevna