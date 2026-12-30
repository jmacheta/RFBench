#ifndef RFBENCH_PLUGIN_SIGLENT_INTERNAL_HPP
#define RFBENCH_PLUGIN_SIGLENT_INTERNAL_HPP

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rfbench/device/device.hpp"
#include "rfbench/device/helpers.hpp"
#include "rfbench/device/scpi_instrument.hpp"
#include "rfbench/plugins/siglent/siglent_device.hpp"
#include "rfbench/transport/scpi.hpp"
#include "rfbench/transport/stream.hpp"

namespace rfbench::plugins::siglent {

using namespace device::scpi;
using std::views::enumerate;
using std::views::iota;

using SteadyTime = std::chrono::steady_clock::time_point;
using WallTime = std::chrono::system_clock::time_point;

// What `*IDN?` says of an analyzer this plugin drives.
struct SiglentIdentity {
  std::string model; // SSA3032X, SVA1015X, ...
  std::string serial;
  std::string firmware;
  double max_frequency_hz = 0;
};

// `Siglent[ Technologies],<model>,<serial>,<firmware>`; Code::unsupported when it is no SSA3000X or SVA1000X.
[[nodiscard]] device::Result<SiglentIdentity> parse_siglent_identity(std::string_view reply);
// Numbers separated by `,`, one more may follow the last; Code::device_error names the one that is none.
[[nodiscard]] device::Result<std::vector<float>> parse_siglent_trace(std::string_view reply);

inline constexpr std::string_view analyzer_mode = "analyzer";
inline constexpr std::string_view network_mode = "network_analyzer";
inline constexpr std::string_view level_unit = "*"; // of a setting: whatever unit.power selects
inline constexpr std::string_view trace_off = "off";
inline constexpr std::size_t max_traces = 4;

[[nodiscard]] std::vector<Setting> settings_of(std::string_view mode, double max_frequency_hz);

[[nodiscard]] inline std::unexpected<device::Error> fail(device::Code code, std::string_view message, device::Id id = {}) {
  return std::unexpected{device::Error{.code = code, .message = "siglent: " + std::string{message}, .id = std::move(id)}};
}

constexpr double max_input_level_dbm = 30; // the data sheets' average power; damage at 33 dBm

class SiglentDevice final : public device::Device {
public:
  SiglentDevice(std::unique_ptr<transport::Stream> stream, device::Host &host, SiglentOptions options);
  SiglentDevice(SiglentDevice const &) = delete;
  SiglentDevice &operator=(SiglentDevice const &) = delete;
  SiglentDevice(SiglentDevice &&) = delete;
  SiglentDevice &operator=(SiglentDevice &&) = delete;
  ~SiglentDevice() override;

  device::Result<void> open(device::Progress &progress);

  device::Schema schema() override;
  using Device::read;
  device::Result<device::Values> read(std::span<device::Id const> ids, device::Progress &progress) override;
  device::Result<device::WriteReport> write(device::Values const &changes, device::Progress &progress) override;
  device::Result<device::Values> run(device::Id const &action, device::Values const &arguments, device::Progress &progress) override;
  device::Result<void> acquire(device::Sink &sink) override;

private:
  /** The progress of the running call, whose stop ends every wait. */
  struct Current {
    Current(SiglentDevice &device, device::Progress &progress) : owner{&device}, previous{std::exchange(device.current, &progress)} {}
    ~Current() { owner->current = previous; }
    Current(Current const &) = delete;
    Current &operator=(Current const &) = delete;
    Current(Current &&) = delete;
    Current &operator=(Current &&) = delete;
    SiglentDevice *owner;
    device::Progress *previous;
  };

  /** One sweep the instrument runs; until it ends the instrument answers nothing else. */
  struct Pending {
    SteadyTime start;
    WallTime wall_start;
    std::uint64_t sequence = 0;
    double expected_s = 0; // NaN when unknown
    bool single = false;
  };

  /** What the host does not know yet. */
  struct News {
    device::Values values;
    bool schema = false;
  };

  // exchange.cpp
  device::Result<void> identify();
  /** Drops what is still on its way; the last reply before that of `*IDN?`, if any. */
  device::Result<std::optional<std::string>> settle(std::chrono::milliseconds limit);
  /** Nothing when the instrument refuses the query. */
  device::Result<std::optional<std::string>> try_ask(std::string_view query);
  device::Result<std::string> ask(std::string_view query);
  device::Result<void> send(std::string_view command);

  // state.cpp
  [[nodiscard]] bool measures_network() const { return mode == network_mode; }
  [[nodiscard]] bool in_force(Setting const &setting) const;
  [[nodiscard]] bool available(Setting const &setting) const { return setting.answers == true && in_force(setting); }
  [[nodiscard]] std::string held_text(std::string_view id) const;
  [[nodiscard]] double held_number(std::string_view id, double otherwise) const;
  [[nodiscard]] std::string unit() const;
  [[nodiscard]] std::vector<std::string> channels() const;
  [[nodiscard]] device::Values values() const;
  News take_news();
  void tell(device::Sink &sink);
  device::Result<void> read_mode();
  device::Result<void> refresh();
  device::Result<void> read_setting(Setting &setting);

  // schema.cpp
  [[nodiscard]] device::Parameter parameter_for(Setting const &setting) const;

  // write.cpp
  std::optional<std::string> apply(device::Id const &id, device::Value const &value);
  device::Result<void> switch_mode(std::string_view target, device::Progress &progress);
  device::Result<void> lengthy(std::string_view command, device::Progress &progress, std::string_view note);

  // acquire.cpp
  device::Result<void> start_sweep();
  device::Result<void> note_parameters();
  device::Result<void> show_parameters();
  device::Result<void> step_sweep(device::Sink &sink); // while a sweep is pending
  device::Result<void> look_for_changes(device::Sink &sink);
  device::Result<void> idle_step(device::Sink &sink);
  void abort_sweep();
  void release();
  [[nodiscard]] double expected_seconds() const;
  device::Result<device::Frame> swept_frame(Pending const &sweep);
  device::Result<device::Channel> read_channel(std::string const &channel, std::size_t number);

  transport::Stream *stream; // owned by scpi
  device::Host &host;        // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members) it outlives the device
  SiglentOptions options;
  device::Progress *current = nullptr;
  transport::Scpi scpi;
  bool unsettled = false; // the reply of an aborted sweep may still come
  int identities_due = 0; // `*IDN?` sent and not yet answered

  SiglentIdentity identity;
  std::string identity_reply;
  std::string installed;
  std::string mode;
  std::map<std::string, std::vector<Setting>, std::less<>> tables; // of each mode
  std::map<std::string, device::Value, std::less<>> held;
  std::string selected = "s11_s21"; // S-parameters; the instrument has traces instead
  device::Values told;              // what the host knows
  device::Schema told_schema;

  bool look_due = false; // something changed outside a write; the next acquire tells
  bool news_due = false; // a read saw values the host may not know
  bool continuous = false;
  bool armed = false;
  bool found_continuous = false;     // on the instrument, before this plugin ran a sweep
  bool taken = false;                // the instrument was switched to single sweeps
  std::vector<std::string> put_back; // the traces of the network analyzer as they were
  std::size_t shown_parameters = 1;  // traces of the network analyzer
  std::optional<Pending> pending;
  std::uint64_t sequence = 1;
  SteadyTime last_look;
};

} // namespace rfbench::plugins::siglent

#endif
