#include <optional>
#include <string>
#include <utility>

#include "calibration_internal.hpp"
#include "rfbench/device/helpers.hpp"

namespace rfbench::server {

// The device's own preset where it has one, then the values its schema names.
class DeviceManager::Impl::PresetSequence : private DeviceManager::Impl::RunCalls {
public:
  PresetSequence(DeviceManager::Impl &manager, std::shared_ptr<CalibrationRun> run, Entry entry)
      : RunCalls(manager, std::move(run)), entry(std::move(entry)) {}

  void operator()() { finish(preset(), "", {entry}); }

private:
  [[nodiscard]] device::Schema schema() const {
    device::Lock const lock{manager.mutex};
    return entry->cache.schema;
  }

  Result<nlohmann::json> preset() {
    auto const before = schema();
    if(auto const *const output = device::find_tagged(before.parameters, "generator.output"); writable(output)) {
      if(auto const off = write(entry, {{output->id, Value{false}}}); !off) {
        return std::unexpected(off.error());
      }
    }
    if(auto const own = std::ranges::find(before.actions, std::string_view{"device.preset"}, &device::Action::tag); own != before.actions.end()) {
      auto const done =
          call<Values>(entry, false, [&](device::DeviceRunner &runner, auto answered) { runner.run(own->id, {}, std::move(answered)); });
      if(!done) {
        return std::unexpected(done.error());
      }
    }
    // An entry that is refused beside the others may be taken after them.
    auto refused = write_all(device::preset_values(schema()));
    if(refused && !refused->empty()) {
      Values again = device::preset_values(schema());
      std::erase_if(again, [&](auto const &change) { return !std::ranges::contains(*refused, change.first, &device::WriteResult::id); });
      refused = write_all(std::move(again));
    }
    if(!refused) {
      return std::unexpected(refused.error());
    }
    auto list = nlohmann::json::array();
    for(auto const &one : *refused) {
      list.push_back({{"id", one.id}, {"message", one.message}});
    }
    return nlohmann::json{{"refused", std::move(list)}};
  }

  // The entries the device did not take.
  Result<std::vector<device::WriteResult>> write_all(Values changes) {
    if(changes.empty()) {
      return {};
    }
    auto report =
        call<device::WriteReport>(entry, false, [&](device::DeviceRunner &runner, auto done) { runner.write(std::move(changes), std::move(done)); });
    if(!report) {
      return std::unexpected(report.error());
    }
    std::erase_if(report->results, [](auto const &one) { return one.outcome != device::Outcome::rejected; });
    return std::move(report->results);
  }

  Entry entry;
};

Answer DeviceManager::Impl::preset_start(ClientId const &client, std::shared_ptr<DeviceEntry> const &entry,
                                         [[maybe_unused]] nlohmann::json const &params) {
  if(auto why = occupied(*entry); why.has_value()) {
    return std::unexpected(std::move(*why));
  }
  auto const &schema = entry->cache.schema;
  if(device::preset_values(schema).empty() && !std::ranges::contains(schema.actions, std::string_view{"device.preset"}, &device::Action::tag)) {
    return refused("unsupported", entry->id + " has no preset");
  }
  auto run = new_run(client, entry);
  run->kind = "preset";
  calibrations.emplace_back(run, std::jthread{PresetSequence{*this, run, entry}});
  return nlohmann::json{{"operation", run->operation}};
}

} // namespace rfbench::server
