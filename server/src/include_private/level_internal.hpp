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

namespace rfbench::server {

// A device with an IQ stream, a center it can tune and its rate.
struct LevelReceiver {
  std::string stream;                      // the IQ stream
  std::string tune;                        // the writable center frequency
  std::string span;                        // the writable span, "" without one
  std::string center;                      // tagged iq.center
  std::string rate;                        // tagged iq.sample_rate; "" when the level is read off a swept trace
  std::vector<device::Parameter> gains;    // the writable gain elements, or the one gain
  std::string overall;                     // the whole gain beside elements, else ""
  std::optional<device::Parameter> select; // which receiver is in use, of a device with several
  std::string antenna;                     // "" without

  [[nodiscard]] bool sweeps() const { return rate.empty(); }

  static std::optional<LevelReceiver> of(device::Schema const &schema);
};

struct LevelInput {
  std::string receiver;
  std::string antenna;
  std::map<std::string, double> gains;
  bool both = false; // the receiver is set to all of them
};

LevelInput level_input(LevelReceiver const &receiver, device::Values const &values);

// The serial, or the address of a device without one.
std::string level_key(std::string const &serial, std::string const &address);

// <data>/level_calibration/<serial>/<name>.json, and `last` with the name used last.
std::filesystem::path level_directory(std::string const &key);
// What interpolation over log takes: finite, above 0, strictly ascending.
bool ascending_frequencies(std::vector<double> const &frequencies);
bool valid_level_name(std::string const &name);
nlohmann::json level_json(measure::LevelCalibration const &calibration);
std::expected<measure::LevelCalibration, std::string> parse_level(std::string const &text);
// Rows `Hz,dB`; others before them are the header.
std::expected<std::vector<measure::LevelPoint>, std::string> parse_level_csv(std::string const &text);
std::expected<measure::LevelCalibration, std::string> read_level(std::string const &key, std::string const &name);
std::expected<void, std::string> write_level(std::string const &key, measure::LevelCalibration const &calibration);
void remember_level(std::string const &key, std::string const &name); // "" forgets
std::string last_level(std::string const &key);
nlohmann::json level_summary(measure::LevelCalibration const &calibration);

} // namespace rfbench::server

#endif
