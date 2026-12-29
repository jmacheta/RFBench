#ifndef RFBENCH_SERVER_JOBS_INTERNAL_HPP
#define RFBENCH_SERVER_JOBS_INTERNAL_HPP

#include <optional>
#include <vector>

#include <nlohmann/json.hpp>

#include "level_internal.hpp"

// What a device can do, decided by its schema's tags: `device.schema` offers it, and the requests ask the same functions.
namespace rfbench::server {

constexpr double input_limit_dbm = -20; // a level calibration puts no more into a receiver
constexpr double damage_margin_db = 20; // and stays this far below device.max_input_level

// The trace streams of a swept analyzer; Auto set takes the first.
std::vector<device::Id> swept_streams(device::Schema const &schema);
bool generates(device::Schema const &schema);
// The IQ stream where the level is read in full scale, else the swept trace.
std::optional<LevelReceiver> response_receiver(device::Schema const &schema);
bool has_preset(device::Schema const &schema);
// A replayed recording is not recorded again.
bool recordable(device::Schema const &schema);
// `jobs` of `device.schema`: a key per job the device can do.
nlohmann::json jobs_of(device::Schema const &schema);

} // namespace rfbench::server

#endif
