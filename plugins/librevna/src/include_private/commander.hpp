#ifndef RFBENCH_PLUGIN_LIBREVNA_COMMANDER_HPP
#define RFBENCH_PLUGIN_LIBREVNA_COMMANDER_HPP

#include <chrono>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <vector>

#include "librevna_protocol.hpp"
#include "rfbench/device/device.hpp"

namespace rfbench::plugins::librevna {

// What is asked over the link: commands with their Ack, requests with their data. Every other packet that arrives goes to `other`.
class Commander {
public:
  Commander(std::unique_ptr<PacketLink> link, std::chrono::milliseconds command_limit, std::function<void(Packet const &)> other);

  // Makes the running call's Progress the one the waits ask; none for a command that no stop ends.
  class Call {
  public:
    Call(Commander &commander, device::Progress *progress) : commander{commander}, previous{commander.current} { commander.current = progress; }
    ~Call() { commander.current = previous; }
    Call(Call const &) = delete;
    Call &operator=(Call const &) = delete;
    Call(Call &&) = delete;
    Call &operator=(Call &&) = delete;

  private:
    Commander &commander;
    device::Progress *previous;
  };

  // Every send passes the never-send guard.
  [[nodiscard]] device::Result<void> command(Packet const &packet);
  [[nodiscard]] device::Result<Packet> request(PacketType type, PacketType data_type);
  // Does not ask the caller's stop: the device goes idle although the call that asked to stop is ending.
  [[nodiscard]] device::Result<void> send_idle();
  // Nothing when the deadline passes.
  [[nodiscard]] device::Result<std::optional<Packet>> wait_for(std::chrono::steady_clock::time_point deadline,
                                                               std::initializer_list<PacketType> wanted);
  // The first point packet names the count; an empty table answers nothing and the deadline ends the collection.
  [[nodiscard]] device::Result<std::vector<CalPoint>> read_cal_points(PacketType request_type, PacketType point_type);
  [[nodiscard]] device::Result<std::optional<Packet>> receive(std::chrono::milliseconds timeout) { return link->receive(timeout); }
  void discard_input() { link->discard_input(); }

private:
  [[nodiscard]] bool stop_requested() const;

  std::unique_ptr<PacketLink> link;
  std::chrono::milliseconds command_limit;
  std::function<void(Packet const &)> other;
  device::Progress *current = nullptr;
};

} // namespace rfbench::plugins::librevna

#endif
