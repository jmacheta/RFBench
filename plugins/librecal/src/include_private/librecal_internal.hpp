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
#include "rfbench/transport/stream.hpp"

namespace rfbench::plugins::librecal {

using std::views::enumerate;
using std::views::iota;

constexpr std::string_view line_end = "\r\n";

class LibreCalDevice final : public device::Device {
public:
  explicit LibreCalDevice(std::unique_ptr<transport::Stream> stream) : stream{std::move(stream)} {}

  /**
   * Reads identity, port count, coefficient sets and every value; sends queries only.
   *
   * @return nothing, or why this is no LibreCAL the plugin drives
   */
  [[nodiscard]] device::Result<void> open(device::Host &host, device::Progress &progress);

  [[nodiscard]] device::Schema schema() override { return current_schema; }
  using device::Device::read;
  [[nodiscard]] device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  [[nodiscard]] device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  [[nodiscard]] device::Result<device::Values> run(device::Id const &action, device::Values const &arguments,
                                                   device::Progress &progress) override;
  [[nodiscard]] device::Result<void> acquire(device::Sink &sink) override;

private:
  /**
   * One command and its one reply line. A command is only sent when the previous reply was taken: the firmware holds one
   * line, so it loses all but one of pipelined commands.
   *
   * @return the reply without its line end
   */
  [[nodiscard]] device::Result<std::string> ask(std::string_view command, device::Progress &progress);
  // The next reply line without its end; a failure marks the input stale, so the next command first drains it.
  [[nodiscard]] device::Result<std::string> line(device::Progress &progress);
  // Fetches one coefficient file, nullopt when the set has none.
  [[nodiscard]] device::Result<std::optional<device::Table>> fetch(std::string const &name, device::Progress &progress);
  // Reads one value from the device into its copy; values the plugin keeps itself need no command.
  [[nodiscard]] device::Result<void> refresh(device::Id const &id, device::Progress &progress);
  [[nodiscard]] device::Value value_of(device::Id const &id) const;
  [[nodiscard]] device::Parameter const *parameter(device::Id const &id) const;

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

// The schema of a module with `ports` ports and the coefficient sets `sets`.
[[nodiscard]] device::Schema build_schema(std::string label, std::size_t ports, std::vector<std::string> const &sets);

} // namespace rfbench::plugins::librecal

#endif
