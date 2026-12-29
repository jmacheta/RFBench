#include <algorithm>
#include <ranges>
#include <string_view>
#include <utility>

#include "jobs_internal.hpp"
#include "rfbench/device/helpers.hpp"
#include "sweep_calls_internal.hpp"
#include "tone_calls_internal.hpp"

namespace rfbench::server {
namespace {

auto trace_streams(device::Schema const &schema) {
  return schema.streams | std::views::filter([](device::Stream const &one) { return one.kind == device::StreamKind::trace && one.source.empty(); });
}

bool fixed(device::Schema const &schema, char const *tag) {
  auto const *const found = device::find_tagged(schema.parameters, tag);
  return found != nullptr && !writable(found);
}

} // namespace

std::vector<device::Id> swept_streams(device::Schema const &schema) {
  std::vector<device::Id> out;
  if(Sweeper::of(schema)) {
    for(auto const &stream : trace_streams(schema)) {
      if(!stream.channels.empty()) {
        out.push_back(stream.id);
      }
    }
  }
  return out;
}

bool generates(device::Schema const &schema) { return Generator::of(schema).has_value() || Generator::mode_of(schema) != nullptr; }

std::optional<LevelReceiver> response_receiver(device::Schema const &schema) {
  if(auto receiver = LevelReceiver::of(schema); receiver.has_value()) {
    return receiver;
  }
  auto const sweeper = Sweeper::of(schema);
  auto const streams = swept_streams(schema);
  if(!sweeper || !sweeper->center || !sweeper->span || streams.empty()) {
    return std::nullopt;
  }
  return LevelReceiver{.stream = streams.front(),
                       .tune = sweeper->center->id,
                       .span = sweeper->span->id,
                       .center = sweeper->center->id,
                       .rate = "",
                       .gains = {},
                       .overall = "",
                       .select = std::nullopt,
                       .antenna = ""};
}

bool has_preset(device::Schema const &schema) {
  return !device::preset_values(schema).empty() || std::ranges::contains(schema.actions, std::string_view{"device.preset"}, &device::Action::tag);
}

bool recordable(device::Schema const &schema) {
  bool const captures =
      std::ranges::any_of(schema.streams, [](device::Stream const &one) { return one.kind == device::StreamKind::iq && !one.channels.empty(); });
  return captures && !(fixed(schema, "iq.center") && fixed(schema, "iq.sample_rate"));
}

nlohmann::json jobs_of(device::Schema const &schema) {
  nlohmann::json out = nlohmann::json::object();
  if(auto streams = swept_streams(schema); !streams.empty()) {
    out["autoset"] = true;
    out["run"] = std::move(streams);
  }
  if(has_preset(schema)) {
    out["preset"] = true;
  }
  if(LevelReceiver::of(schema)) {
    out["level"] = {{"limit_dbm", input_limit_dbm}, {"margin_db", damage_margin_db}};
  }
  if(response_receiver(schema)) {
    out["response"] = true;
  }
  if(generates(schema)) {
    out["generator"] = true;
  }
  if(recordable(schema)) {
    out["record"] = true;
  }
  if(auto const vna = Vna::of(schema)) {
    out["vna"] = {{"ports", vna->ports}};
  }
  if(auto const ecal = Ecal::of(schema)) {
    out["ecal"] = {{"ports", ecal->ports.size()}};
  }
  return out;
}

} // namespace rfbench::server
