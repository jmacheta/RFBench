#ifndef RFBENCH_SERVER_LEVEL_INTERNAL_HPP
#define RFBENCH_SERVER_LEVEL_INTERNAL_HPP

#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "calibration_internal.hpp"

// What the level calibration's sources share: a receiver by its schema, the files (level_file.cpp), the requests and the
// correction of the frames (level_calibration.cpp) and the measuring thread (level_sequence.cpp).

namespace rfbench::server {

// The parameters a level calibration uses of a receiver: a device with an IQ stream, a center it can tune and its rate.
struct LevelReceiver {
  std::string stream;                   // the IQ stream
  std::string tune;                     // the writable center frequency
  std::string span;                     // the writable span, "" without one
  std::string center;                   // the received center, tagged iq.center
  std::string rate;                     // tagged iq.sample_rate
  std::vector<device::Parameter> gains; // the writable gain elements, or the one gain
  std::string overall;                  // "gain" beside elements, else ""

  static std::optional<LevelReceiver> of(device::Schema const &schema);
};

// The receiver, antenna and gains a device is set to, as a curve names them.
struct LevelInput {
  std::string receiver;
  std::string antenna;
  std::map<std::string, double> gains;
};

LevelInput level_input(LevelReceiver const &receiver, device::Values const &values);

// Whose calibrations: the serial, or the address of a device without one.
std::string level_key(std::string const &serial, std::string const &address);

// The files: <data>/level_calibration/<serial>/<name>.json, and `last` with the name used last.
std::filesystem::path level_directory(std::string const &key);
bool valid_level_name(std::string const &name);
nlohmann::json level_json(measure::LevelCalibration const &calibration);
std::expected<measure::LevelCalibration, std::string> parse_level(std::string const &text);
// The points of a CSV table of rows `Hz,dB`; other rows that do not start with a number are its header.
std::expected<std::vector<measure::LevelPoint>, std::string> parse_level_csv(std::string const &text);
std::expected<measure::LevelCalibration, std::string> read_level(std::string const &key, std::string const &name);
std::expected<void, std::string> write_level(std::string const &key, measure::LevelCalibration const &calibration);
void remember_level(std::string const &key, std::string const &name); // "" forgets
std::string last_level(std::string const &key);
// What a list shows of one calibration.
nlohmann::json level_summary(measure::LevelCalibration const &calibration);

} // namespace rfbench::server

#endif
