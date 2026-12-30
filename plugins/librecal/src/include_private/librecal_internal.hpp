#ifndef RFBENCH_PLUGIN_LIBRECAL_INTERNAL_HPP
#define RFBENCH_PLUGIN_LIBRECAL_INTERNAL_HPP

#include <chrono>
#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/plugins/librecal/librecal_device.hpp"
#include "rfbench/transport/contract.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::plugins::librecal {

using std::views::enumerate;
using std::views::iota;

constexpr std::string_view line_end = "\r\n";

class LibreCalDevice final : public device::Device {
public:
  explicit LibreCalDevice(std::unique_ptr<transport::Stream> stream) : stream{std::move(stream)} {}

  /** Sends queries only; fails when this is no LibreCAL the plugin drives. */
  [[nodiscard]] device::Result<void> open(device::Host &host, device::Progress &progress);

  [[nodiscard]] device::Schema schema() override { return current_schema; }
  using device::Device::read;
  [[nodiscard]] device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  [[nodiscard]] device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  [[nodiscard]] device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  [[nodiscard]] device::Result<void> acquire(device::Sink &sink) override;

private:
  /** Sent only when the previous reply was taken: the firmware holds one line and loses all but one of pipelined commands. */
  [[nodiscard]] device::Result<std::string> ask(std::string_view command, device::Progress &progress);
  // A failure marks the input stale, so the next command first drains it.
  [[nodiscard]] device::Result<std::string> line(device::Progress &progress);
  // nullopt when the set has no such file.
  [[nodiscard]] device::Result<std::optional<device::Table>> fetch(std::string const &name, device::Progress &progress);
  // Values the plugin keeps itself need no command.
  [[nodiscard]] device::Result<void> refresh(device::Id const &id, device::Progress &progress);
  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  // The port standards, then the one of all ports.
  [[nodiscard]] device::Values port_values() const;
  // The refusal, empty when the device took the standard.
  [[nodiscard]] device::Result<std::string> switch_port(std::size_t port, std::string_view standard, device::Progress &progress);
  void choose_set(std::string const &wanted, device::Values &changed);
  [[nodiscard]] device::Result<void> read_back(device::Values const &changes, std::span<std::size_t const> sent, device::Values const &before,
                                               device::WriteReport &report, device::Progress &progress);

  std::unique_ptr<transport::Stream> stream;
  bool stale = false; // a reply may still be on its way

  device::Schema current_schema;
  std::vector<std::string> standards; // per port, the choice id
  double temperature_c = 0;
  bool temperature_stable = false;
  double heater_w = 0;
  std::string coefficient_set;
  std::map<device::Id, device::Table> tables; // the coefficient tables read so far, of coefficient_set
};

// The columns of a coefficient table of one or two ports.
[[nodiscard]] std::vector<std::string> coefficient_columns(std::size_t ports) RFBENCH_PRE(ports == 1 || ports == 2);

[[nodiscard]] device::Schema build_schema(std::string label, std::size_t ports, std::vector<std::string> const &sets)
    RFBENCH_PRE(ports >= 1 && !sets.empty());

} // namespace rfbench::plugins::librecal

#endif
