#ifndef RFBENCH_SERVER_SWEEP_CALLS_INTERNAL_HPP
#define RFBENCH_SERVER_SWEEP_CALLS_INTERNAL_HPP

#include <algorithm>
#include <array>
#include <chrono>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "job_internal.hpp"
#include "rfbench/transport/contract.hpp"

namespace rfbench::server {

inline std::optional<device::Parameter> tagged(device::Schema const &schema, char const *tag) {
  auto const *const found = device::find_tagged(schema.parameters, tag);
  return writable(found) ? std::optional{*found} : std::nullopt;
}

// The settings a run may change, and their tags.
constexpr std::array<std::pair<char const *, char const *>, 3> sweep_settings{
    {{"rbw", "spectrum.rbw"}, {"ref_level", "spectrum.ref_level"}, {"attenuation", "spectrum.attenuation"}}};

// Not every one lets its S-parameters be chosen.
inline bool is_vna(device::Schema const &schema) {
  return std::ranges::any_of(schema.parameters, [](device::Parameter const &one) { return one.tag.starts_with("vna."); });
}

// By tag. Not of a network analyzer.
struct Sweeper {
  device::Id start;
  device::Id stop;
  std::optional<device::Parameter> center;
  std::optional<device::Parameter> span;
  std::optional<device::Parameter> points;
  std::optional<device::Parameter> continuous;
  std::map<std::string, device::Id> settings; // by the names above
  std::map<device::Id, device::Id> automatic; // a setting's "auto" switch

  static std::optional<Sweeper> of(device::Schema const &schema);
};

inline std::size_t length_of(device::Channel const &channel) {
  return std::visit([](auto const &data) { return data.size(); }, channel.data);
}

// Sweeps of an analyzer with a job's own settings.
class DeviceManager::Impl::SweepCalls {
public:
  using Entry = JobCalls::Entry;

  SweepCalls(DeviceManager::Impl &manager, std::shared_ptr<Job> run, Entry entry, Sweeper sweeper)
      : calls(manager, std::move(run)), entry(std::move(entry)), sweeper(std::move(sweeper)) {
    RFBENCH_ASSERT(this->entry != nullptr);
  }

  // Keeps the settings that restore() puts back; `more` is what the job changes beside the sweeper's.
  Result<void> remember(std::vector<device::Id> more = {});
  // Off while several settings are written: a write waits for the sweep under way.
  Result<void> set_sweeping(bool enabled);
  // The device may coerce. The next sweep must have reached its sequence.
  Result<device::WriteReport> set(Values changes, When when = When::running);
  [[nodiscard]] std::optional<Value> held_value(device::Id const &id) const;
  // The auto switch unless it was off: where the device does not say, a value it reads may be none it can take.
  void put_back(Values &changes, device::Id const &id) const;
  // Both edges in one write with the other changes, so that no sweep runs with half of them.
  Result<void> set_window(double start, double stop, Values changes = {}, When when = When::running) RFBENCH_PRE(start <= stop);
  // As the device last told them; a read would wait for the sweep under way.
  Result<Values> last_told(std::vector<device::Id> const &ids);
  Result<std::optional<double>> number(device::Id const &id);
  [[nodiscard]] std::optional<device::Id> setting(char const *field) const;
  // With the settings written last.
  Result<std::shared_ptr<device::Frame const>> take_sweep();
  // Returns what could not be restored.
  [[nodiscard]] std::string restore();

  JobCalls calls;
  Entry const entry;
  Sweeper const sweeper;

private:
  [[nodiscard]] bool is_off(device::Id const &id) const;

  Values before;
  std::vector<device::Id> others;
  std::uint64_t sequence = 0;   // of the last write
  std::optional<bool> sweeping; // what was written last
};

// run_requests.cpp
/** The device's trace stream a run or a monitor sweeps, or why it has none. */
[[nodiscard]] std::expected<device::Stream const *, Refusal> swept_stream(device::Schema const &schema, device::Id const &id,
                                                                          std::string const &device);

} // namespace rfbench::server

#endif
