#include "commander.hpp"

#include "librevna_internal.hpp"

#include <algorithm>
#include <string>
#include <utility>

namespace rfbench::plugins::librevna {

using namespace rfbench::device;

Commander::Commander(std::unique_ptr<PacketLink> link_, std::chrono::milliseconds command_limit_, std::function<void(Packet const &)> other_)
    : link{std::move(link_)}, command_limit{command_limit_}, other{std::move(other_)} {}

bool Commander::stop_requested() const {
  // Pause and idle belong to acquire, which handles them itself.
  auto const stop = current != nullptr ? current->stop_requested() : StopReason::none;
  return stop == StopReason::close || stop == StopReason::cancel;
}

Result<void> Commander::command(Packet const &packet) {
  if(is_never_sent(packet.type)) {
    return std::unexpected{device_error("refusing to send " + std::string{packet_name(packet.type)} + ": it is on the never-send list")};
  }
  // The device drops a packet when its 6 KB transmit FIFO is full, an Ack with it (FW usb.c:244). Every packet the plugin sends can
  // be sent twice without harm.
  for(int attempt = 0; attempt < 2; ++attempt) {
    if(auto const sent = link->send(packet); !sent.has_value()) {
      return std::unexpected{sent.error()};
    }
    auto const answer = wait_for(steady_now() + command_limit, {PacketType::Ack, PacketType::Nack});
    if(!answer.has_value()) {
      return std::unexpected{answer.error()};
    }
    if(answer->has_value()) {
      if((*answer)->type == PacketType::Ack) {
        return {};
      }
      return std::unexpected{device_error("the device refused " + std::string{packet_name(packet.type)} + " (Nack)")};
    }
  }
  return std::unexpected{
      Error{.code = Code::timeout, .message = "librevna: the device did not answer " + std::string{packet_name(packet.type)}, .id = ""}};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the request and the answer it waits for are two packets of the firmware
Result<Packet> Commander::request(PacketType type, PacketType data_type) {
  if(auto const done = command(Packet{.type = type, .payload = {}}); !done.has_value()) {
    return std::unexpected{done.error()};
  }
  // The Ack comes first, then the data packet (FW App.cpp:160); a full transmit FIFO drops either (FW usb.c:244). The wait ignores
  // the resend's second Ack.
  for(int attempt = 0; attempt < 2; ++attempt) {
    if(attempt > 0) {
      auto const resent = link->send(Packet{.type = type, .payload = {}});
      if(!resent.has_value()) {
        return std::unexpected{resent.error()};
      }
    }
    auto answer = wait_for(steady_now() + command_limit, {data_type});
    if(!answer.has_value()) {
      return std::unexpected{answer.error()};
    }
    if(answer->has_value()) {
      return std::move(**answer);
    }
  }
  return std::unexpected{Error{.code = Code::timeout, .message = "librevna: the device did not answer " + std::string{packet_name(type)}, .id = ""}};
}

Result<std::optional<Packet>> Commander::wait_for(SteadyTime deadline, std::initializer_list<PacketType> wanted) {
  while(true) {
    if(stop_requested()) {
      return std::unexpected{stopped()};
    }
    auto const now = steady_now();
    if(now >= deadline) {
      return std::nullopt;
    }
    auto received = link->receive(std::min(link_slice, std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)));
    if(!received.has_value()) {
      return std::unexpected{received.error()};
    }
    if(!received->has_value()) {
      continue;
    }
    if(std::ranges::contains(wanted, (*received)->type)) {
      return std::move(*received);
    }
    other(**received); // what arrives beside the answer
  }
}

Result<void> Commander::send_idle() {
  Call const no_abort{*this, nullptr};
  return command(Packet{.type = PacketType::SetIdle, .payload = {}});
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the request and the point packet it answers are two packets of the firmware's enum
Result<std::vector<CalPoint>> Commander::read_cal_points(PacketType request_type, PacketType point_type) {
  if(auto const done = command(Packet{.type = request_type, .payload = {}}); !done.has_value()) {
    return std::unexpected{done.error()};
  }
  // The Ack, then one packet per point, the first naming the count (FW App.cpp:237, Cal.cpp:107); an empty table answers nothing.
  std::vector<CalPoint> rows;
  auto const deadline = steady_now() + command_limit;
  while(true) {
    auto const got = wait_for(deadline, {point_type});
    if(!got.has_value()) {
      return std::unexpected{got.error()};
    }
    if(!got->has_value()) {
      break;
    }
    auto const point = parse_cal_point((*got)->payload);
    if(!point.has_value()) {
      return std::unexpected{point.error()};
    }
    rows.push_back(point.value());
    if(rows.size() >= point.value().total_points) {
      return rows;
    }
  }
  if(rows.empty()) {
    return rows; // the device holds no points: the table reads empty
  }
  return std::unexpected{Error{
      .code = Code::timeout, .message = "librevna: the device did not answer " + std::string{packet_name(request_type)} + " completely", .id = ""}};
}

} // namespace rfbench::plugins::librevna
