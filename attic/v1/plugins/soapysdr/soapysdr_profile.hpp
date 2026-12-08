#ifndef RFBENCH_SOAPYSDR_PROFILE_HPP
#define RFBENCH_SOAPYSDR_PROFILE_HPP

#include <algorithm>
#include <charconv>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstring>
#include <expected>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/format.h>

#include <nlohmann/json.hpp>

#include "rfbench/driver.hpp"
#include "rfbench/plugin.h"

// The parts of the SoapySDR driver that need no device: its addresses, its profiles, and the continuous wave tone it plays on its transmitter.

namespace rfbench::soapysdr {

// The tone the driver writes to a transmit stream: a complex exponential of this amplitude, of which a whole number of periods fills a
// block, so every block is identical and the tone never breaks. At an eighth of the sample rate away from the local oscillator, its
// leakage and the IQ image (a quarter of the rate away) lie beside the tone and not under it.
constexpr std::size_t tx_tone_period = 8; // samples per period
constexpr float tx_tone_amplitude = 0.5F; // a quarter of full scale in power, which keeps the DAC and its filters linear

// The antenna port to use from min_hz up to below max_hz.
struct AntennaRange {
  double min_hz;
  double max_hz;
  std::string antenna;
};

// What SoapySDR does not tell about a device; every member left out of the file keeps the default here.
struct Profile {
  std::string vendor;                  // empty: the Soapy driver key
  std::vector<double> sample_rates_hz; // the preferred rates; the first is set at open
  std::optional<double> gain_db;       // the total gain set at open
  std::vector<AntennaRange> antennas;  // the receive port by center frequency
  std::optional<bool> dc_offset_auto;  // the device's automatic DC offset correction, set at open
  RfbenchCalibration calibration = RFBENCH_CALIBRATION_RELATIVE;
  double full_scale = 1.0; // the CF32 sample magnitude of 0 dBFS
  double level_accuracy_db = std::numeric_limits<double>::quiet_NaN();
  std::vector<std::string> hidden_settings;                                    // SoapySDR setting keys the driver neither lists nor accepts
  double usable_bandwidth_fraction = std::numeric_limits<double>::quiet_NaN(); // as in RfbenchIqLimits
  double dc_exclusion_hz = std::numeric_limits<double>::quiet_NaN();
  double settle_time_s = std::numeric_limits<double>::quiet_NaN();
  std::optional<double> stream_latency_s;  // how long a sample waits in the driver before the host reads it, when the driver does not tell
  std::vector<AntennaRange> tx_antennas;   // the transmit port by frequency
  std::optional<double> tx_full_scale_dbm; // the output of a full-scale tone at the highest transmit gain; the transmit level is unknown without it
};

// A SoapySDR device's arguments, plus `channel`, which is the driver's own.
using Arguments = std::map<std::string, std::string, std::less<>>;

/**
 * Parses an address such as soapy:driver=plutosdr,uri=ip:libre.local,channel=0.
 *
 * @param address the address
 *
 * @return the arguments, or why the address is malformed
 */
[[nodiscard]] std::expected<Arguments, std::string> parse_address(std::string_view address);

/**
 * Makes the address of a device that SoapySDR enumerated: the driver and the arguments that identify the device (the serial number, else
 * the URI, else all but the label), and the remote server of a device behind SoapyRemote.
 *
 * @param device the enumerated arguments
 *
 * @return the address
 */
[[nodiscard]] std::string make_address(Arguments const &device);

/**
 * Parses a profile: a JSON object of the Profile members, whose optional member "hardware" maps a Soapy hardware key to an object of
 * members that replace those above for that hardware.
 *
 * @param text the file's text
 * @param hardware_key the device's hardware key
 *
 * @return the profile, or why the file is malformed
 */
[[nodiscard]] std::expected<Profile, std::string> parse_profile(std::string_view text, std::string_view hardware_key);

/**
 * Picks the antenna port for a frequency.
 *
 * @param antennas the profile's ports by frequency
 * @param frequency_hz the frequency
 *
 * @return the port, or nothing when the profile names none for it
 */
[[nodiscard]] std::optional<std::string> antenna_for(std::vector<AntennaRange> const &antennas, double frequency_hz);

/**
 * Tells how far the tone lies from the local oscillator: one period fits into tx_tone_period samples.
 *
 * @param sample_rate_hz the rate the stream runs at
 *
 * @return the offset in Hz
 */
[[nodiscard]] double tx_tone_offset_hz(double sample_rate_hz);

/**
 * Tells the level the tone has at a transmit gain: at the highest gain a full-scale tone gives full_scale_dbm, and this tone has
 * tx_tone_amplitude.
 *
 * @param gain_db the transmit gain
 * @param gain_max_db the highest transmit gain
 * @param full_scale_dbm the level of a full-scale tone at the highest gain
 *
 * @return the tone's level in dBm
 */
[[nodiscard]] double tx_tone_level_dbm(double gain_db, double gain_max_db, double full_scale_dbm);

/**
 * Tells the transmit gain that gives a tone a level; the inverse of tx_tone_level_dbm.
 *
 * @param level_dbm the wanted level
 * @param gain_max_db the highest transmit gain
 * @param full_scale_dbm the level of a full-scale tone at the highest gain
 *
 * @return the gain in dB
 */
[[nodiscard]] double tx_tone_gain_db(double level_dbm, double gain_max_db, double full_scale_dbm);

/**
 * Fills a block with the tone: the same whole number of periods every time, starting at the same phase.
 *
 * @param samples the block to fill; its length is a multiple of tx_tone_period
 */
void tx_tone_fill(std::span<std::complex<float>> samples);

/**
 * Writes a value as the text that SoapySDR's writeSetting takes: true or false, a number, or the text itself.
 *
 * @param value the value
 *
 * @return the text
 */
[[nodiscard]] std::string setting_text(RfbenchValue const &value);

/**
 * Reads the text that SoapySDR's readSetting returns as a value of a type; a text that is no number gives NaN for a number and 0 for an
 * integer. A text value points into texts, so it is valid until the next call on the instrument.
 *
 * @param texts the store that keeps the text of a choice or text value
 * @param type the setting's type
 * @param text the text
 *
 * @return the value
 */
[[nodiscard]] RfbenchValue setting_value(rfbench::driver::ValueText &texts, RfbenchValueType type, std::string_view text);

inline std::string setting_text(RfbenchValue const &value) {
  switch(value.type) {
  case RFBENCH_VALUE_BOOL:
    return value.boolean ? "true" : "false";
  case RFBENCH_VALUE_INTEGER:
    return std::to_string(value.integer);
  case RFBENCH_VALUE_NUMBER:
    return fmt::format("{}", value.number);
  case RFBENCH_VALUE_CHOICE:
  case RFBENCH_VALUE_TEXT:
  case RFBENCH_VALUE_UNKNOWN:
  case RFBENCH_VALUE_ACTION:
    break;
  }
  return value.text == nullptr ? std::string{} : std::string{value.text};
}

inline RfbenchValue setting_value(rfbench::driver::ValueText &texts, RfbenchValueType type, std::string_view text) {
  RfbenchValue value{};
  value.struct_size = sizeof(value);
  value.type = type;
  auto const end = text.data() + text.size();
  switch(type) {
  case RFBENCH_VALUE_BOOL:
    value.boolean = text == "true" || text == "1";
    break;
  case RFBENCH_VALUE_INTEGER:
    if(std::from_chars(text.data(), end, value.integer).ec != std::errc{}) {
      value.integer = 0;
    }
    break;
  case RFBENCH_VALUE_NUMBER:
    if(std::from_chars(text.data(), end, value.number).ec != std::errc{}) {
      value.number = std::numeric_limits<double>::quiet_NaN();
    }
    break;
  case RFBENCH_VALUE_CHOICE:
  case RFBENCH_VALUE_TEXT:
    value.text = texts.store(text);
    break;
  case RFBENCH_VALUE_UNKNOWN:
  case RFBENCH_VALUE_ACTION:
    break;
  }
  return value;
}

inline std::expected<Arguments, std::string> parse_address(std::string_view address) {
  constexpr std::string_view prefix = "soapy:";
  if(!address.starts_with(prefix)) {
    return std::unexpected{"the address does not start with soapy:"};
  }
  address.remove_prefix(prefix.size());
  Arguments arguments;
  while(!address.empty()) {
    std::string_view const pair = address.substr(0, address.find(','));
    address.remove_prefix(std::min(address.size(), pair.size() + 1));
    std::size_t const equals = pair.find('=');
    if(equals == 0 || equals == std::string_view::npos) {
      return std::unexpected{"'" + std::string{pair} + "' is no key=value pair"};
    }
    arguments.insert_or_assign(std::string{pair.substr(0, equals)}, std::string{pair.substr(equals + 1)});
  }
  if(!arguments.contains("driver")) {
    return std::unexpected{"the address names no driver="};
  }
  if(auto const channel = arguments.find("channel"); channel != arguments.end()) {
    std::size_t value = 0;
    auto const [end, error] = std::from_chars(channel->second.data(), channel->second.data() + channel->second.size(), value);
    if(error != std::errc{} || end != channel->second.data() + channel->second.size()) {
      return std::unexpected{"the channel '" + channel->second + "' is no number"};
    }
  }
  return arguments;
}

inline std::string make_address(Arguments const &device) {
  auto const driver = device.find("driver");
  std::string address = "soapy:driver=" + (driver != device.end() ? driver->second : std::string{});
  bool const identified = device.contains("serial") || device.contains("uri");
  for(auto const &[key, value] : device) {
    bool const identifying = key == "serial" || (key == "uri" && !device.contains("serial")) || key.starts_with("remote");
    if(key != "driver" && (identifying || (!identified && key != "label"))) {
      address += "," + key + "=" + value;
    }
  }
  return address;
}

inline std::expected<Profile, std::string> parse_profile(std::string_view text, std::string_view hardware_key) {
  nlohmann::json const root = nlohmann::json::parse(text, nullptr, false);
  if(root.is_discarded() || !root.is_object()) {
    return std::unexpected{"the profile is no JSON object"};
  }
  Profile profile;
  auto apply = [&](nlohmann::json const &members) -> std::optional<std::string> {
    try {
      for(auto const &[key, value] : members.items()) {
        if(key == "vendor") {
          profile.vendor = value.get<std::string>();
        } else if(key == "sample_rates_hz") {
          profile.sample_rates_hz = value.get<std::vector<double>>();
        } else if(key == "gain_db") {
          profile.gain_db = value.get<double>();
        } else if(key == "dc_offset_auto") {
          profile.dc_offset_auto = value.get<bool>();
        } else if(key == "hidden_settings") {
          profile.hidden_settings = value.get<std::vector<std::string>>();
        } else if(key == "full_scale") {
          profile.full_scale = value.get<double>();
        } else if(key == "level_accuracy_db") {
          profile.level_accuracy_db = value.get<double>();
        } else if(key == "usable_bandwidth_fraction") {
          profile.usable_bandwidth_fraction = value.get<double>();
        } else if(key == "dc_exclusion_hz") {
          profile.dc_exclusion_hz = value.get<double>();
        } else if(key == "settle_time_s") {
          profile.settle_time_s = value.get<double>();
        } else if(key == "stream_latency_s") {
          profile.stream_latency_s = value.get<double>();
        } else if(key == "calibration") {
          std::string const state = value.get<std::string>();
          if(state != "relative" && state != "instrument") {
            return "the calibration is relative or instrument, not " + state;
          }
          profile.calibration = state == "relative" ? RFBENCH_CALIBRATION_RELATIVE : RFBENCH_CALIBRATION_INSTRUMENT;
        } else if(key == "tx_full_scale_dbm") {
          profile.tx_full_scale_dbm = value.get<double>();
        } else if(key == "antennas" || key == "tx_antennas") {
          std::vector<AntennaRange> &antennas = key == "antennas" ? profile.antennas : profile.tx_antennas;
          antennas.clear();
          for(nlohmann::json const &range : value) {
            antennas.push_back({.min_hz = range.at("min_hz").get<double>(),
                                .max_hz = range.at("max_hz").get<double>(),
                                .antenna = range.at("antenna").get<std::string>()});
          }
        } else if(key != "hardware" || &members != &root) {
          return "unknown member '" + key + "'";
        }
      }
    } catch(nlohmann::json::exception const &error) {
      return error.what();
    }
    return std::nullopt;
  };
  std::optional<std::string> problem = apply(root);
  if(auto const hardware = root.find("hardware"); !problem.has_value() && hardware != root.end()) {
    if(!hardware->is_object()) {
      return std::unexpected{"hardware is no object"};
    }
    if(auto const own = hardware->find(hardware_key); own != hardware->end()) {
      problem = own->is_object() ? apply(*own) : std::optional<std::string>{"hardware." + std::string{hardware_key} + " is no object"};
    }
  }
  if(problem.has_value()) {
    return std::unexpected{*problem};
  }
  if(!(profile.full_scale > 0.0)) {
    return std::unexpected{"full_scale must be positive"};
  }
  if(profile.usable_bandwidth_fraction <= 0.0 || profile.usable_bandwidth_fraction > 1.0) {
    return std::unexpected{"usable_bandwidth_fraction must lie above 0 and up to 1"};
  }
  if(profile.dc_exclusion_hz < 0.0 || profile.settle_time_s < 0.0) {
    return std::unexpected{"dc_exclusion_hz and settle_time_s must not be negative"};
  }
  if(profile.stream_latency_s.has_value() && !(*profile.stream_latency_s >= 0.0)) {
    return std::unexpected{"stream_latency_s must not be negative"};
  }
  return profile;
}

inline std::optional<std::string> antenna_for(std::vector<AntennaRange> const &antennas, double frequency_hz) {
  auto const range = std::ranges::find_if(
      antennas, [&](AntennaRange const &candidate) { return candidate.min_hz <= frequency_hz && frequency_hz < candidate.max_hz; });
  return range != antennas.end() ? std::optional{range->antenna} : std::nullopt;
}

inline double tx_tone_offset_hz(double sample_rate_hz) { return sample_rate_hz / static_cast<double>(tx_tone_period); }

inline double tx_tone_level_dbm(double gain_db, double gain_max_db, double full_scale_dbm) {
  return full_scale_dbm + (gain_db - gain_max_db) + 20.0 * std::log10(static_cast<double>(tx_tone_amplitude));
}

inline double tx_tone_gain_db(double level_dbm, double gain_max_db, double full_scale_dbm) {
  return gain_max_db + (level_dbm - full_scale_dbm) - 20.0 * std::log10(static_cast<double>(tx_tone_amplitude));
}

inline void tx_tone_fill(std::span<std::complex<float>> samples) {
  for(std::size_t index = 0; index < samples.size(); ++index) {
    double const phase = 2.0 * std::numbers::pi * static_cast<double>(index % tx_tone_period) / static_cast<double>(tx_tone_period);
    samples[index] =
        std::complex<float>{tx_tone_amplitude * static_cast<float>(std::cos(phase)), tx_tone_amplitude * static_cast<float>(std::sin(phase))};
  }
}

} // namespace rfbench::soapysdr

#endif
