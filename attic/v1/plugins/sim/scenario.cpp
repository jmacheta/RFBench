// The scenario-driven simulated instrument: the JSON parser for a scenario, validated as untrusted input, and the instrument it
// describes. A scenario names the instrument's capability instances, their limits and signals (tones, noise, channels), its device
// settings and actions, and its faults: timeouts, a disconnect after N calls or N blocks, a bad reply, and a source that applies a
// different level than asked; until_reopen moves the device's return to a later open of the same address.
#include "scenario.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <random>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include "rfbench/driver.hpp"

namespace rfbench::sim {
namespace {

using rfbench::driver::fail;
using rfbench::driver::Outcome;
using rfbench::driver::Result;

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr std::size_t max_list_items = 64; // tones, settings, actions and choices: text size alone would let a scenario list tens of thousands

/** Why a scenario is refused; the message names the key. */
struct BadScenario {
  std::string message;
};

[[noreturn]] void refuse(std::string_view path, std::string_view why) { throw BadScenario{std::string{path} + ": " + std::string{why}}; }

/**
 * Tells the current time as UTC nanoseconds.
 *
 * @return nanoseconds since the Unix epoch
 */
[[nodiscard]] std::int64_t now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// ---- the scenario parser: every object lists its keys and every value its type, or the key it refuses ----

/**
 * Reads a finite number.
 *
 * @param value the JSON value
 * @param path the key's path, for the refusal
 *
 * @return the number
 */
[[nodiscard]] double need_number(nlohmann::json const &value, std::string_view path) {
  if(!value.is_number()) {
    refuse(path, "must be a number");
  }
  double const number = value.get<double>();
  if(!std::isfinite(number)) {
    refuse(path, "must be finite");
  }
  return number;
}

/**
 * Reads a string.
 *
 * @param value the JSON value
 * @param path the key's path, for the refusal
 *
 * @return the string
 */
[[nodiscard]] std::string need_string(nlohmann::json const &value, std::string_view path) {
  if(!value.is_string()) {
    refuse(path, "must be a string");
  }
  return value.get<std::string>();
}

/**
 * Reads a non-negative integer count.
 *
 * @param value the JSON value
 * @param path the key's path, for the refusal
 *
 * @return the count
 */
[[nodiscard]] std::int64_t need_count(nlohmann::json const &value, std::string_view path) {
  double const number = need_number(value, path);
  if(number < 0.0 || number != std::floor(number) || number > 4.0e18) { // 4e18: the largest count the int64 cast can still carry
    refuse(path, "must be a count of 0 to 4e18");
  }
  return static_cast<std::int64_t>(number);
}

/**
 * Reads a [min, max] pair.
 *
 * @param value the JSON value
 * @param path the key's path, for the refusal
 *
 * @return the range
 */
[[nodiscard]] RfbenchRange need_range(nlohmann::json const &value, std::string_view path) {
  if(!value.is_array() || value.size() != 2) {
    refuse(path, "must be [min, max]");
  }
  RfbenchRange range{.min = need_number(value[0], path), .max = need_number(value[1], path)};
  if(!(range.min < range.max)) {
    refuse(path, "must have min below max");
  }
  return range;
}

/**
 * Reads a range, or a fallback the scenario did not name.
 *
 * @param object the scenario's object, keys are erased as they are read
 * @param key the key
 * @param path the object's path, for refusals
 * @param fallback the range when the key is absent
 *
 * @return the range
 */
[[nodiscard]] RfbenchRange take_range(nlohmann::json &object, char const *key, std::string path, RfbenchRange fallback) {
  auto const found = object.find(key);
  if(found == object.end()) {
    return fallback;
  }
  RfbenchRange const range = need_range(*found, path + "." + key);
  object.erase(found);
  return range;
}

/**
 * Reads a number, or a fallback the scenario did not name.
 *
 * @param object the scenario's object, keys are erased as they are read
 * @param key the key
 * @param path the object's path, for refusals
 * @param fallback the number when the key is absent
 *
 * @return the number
 */
[[nodiscard]] double take_number(nlohmann::json &object, char const *key, std::string path, double fallback) {
  auto const found = object.find(key);
  if(found == object.end()) {
    return fallback;
  }
  double const number = need_number(*found, path + "." + key);
  object.erase(found);
  return number;
}

/**
 * Reads a count, or a fallback the scenario did not name.
 *
 * @param object the scenario's object, keys are erased as they are read
 * @param key the key
 * @param path the object's path, for refusals
 * @param fallback the count when the key is absent
 *
 * @return the count
 */
[[nodiscard]] std::int64_t take_count(nlohmann::json &object, char const *key, std::string path, std::int64_t fallback) {
  auto const found = object.find(key);
  if(found == object.end()) {
    return fallback;
  }
  std::int64_t const count = need_count(*found, path + "." + key);
  object.erase(found);
  return count;
}

/**
 * Reads a boolean, or a fallback the scenario did not name.
 *
 * @param object the scenario's object, keys are erased as they are read
 * @param key the key
 * @param path the object's path, for refusals
 * @param fallback the value when the key is absent
 *
 * @return the boolean
 */
[[nodiscard]] bool take_flag(nlohmann::json &object, char const *key, std::string path, bool fallback) {
  auto const found = object.find(key);
  if(found == object.end()) {
    return fallback;
  }
  if(!found->is_boolean()) {
    refuse(path + "." + key, "must be a boolean");
  }
  bool const value = found->get<bool>();
  object.erase(found);
  return value;
}

/**
 * Reads a string, or a fallback the scenario did not name.
 *
 * @param object the scenario's object, keys are erased as they are read
 * @param key the key
 * @param path the object's path, for refusals
 * @param fallback the string when the key is absent
 *
 * @return the string
 */
[[nodiscard]] std::string take_string(nlohmann::json &object, char const *key, std::string path, std::string fallback) {
  auto const found = object.find(key);
  if(found == object.end()) {
    return fallback;
  }
  std::string text = need_string(*found, path + "." + key);
  object.erase(found);
  return text;
}

/**
 * Refuses keys the parser did not read.
 *
 * @param object the object whose keys were all supposed to be erased while reading
 * @param path the object's path, for the refusal
 */
void require_read_all(nlohmann::json const &object, std::string_view path) {
  if(!object.empty()) {
    refuse(std::string{path} + "." + object.begin().key(), "the scenario has no such key");
  }
}

// ---- what a scenario describes ----

struct Tone {
  double frequency_hz;
  double level_dbm;
};

struct Channel {
  std::string name;
  std::string unit;
  double scale = 1.0;
  double offset = 0.0;
  double frequency_hz = 0.0; // the sine the channel plays, 0 for a flat line at the offset
  double amplitude = 0.0;
};

struct Setting {
  std::string name;
  std::string label;
  std::string help;
  std::string unit;
  RfbenchValueType type = RFBENCH_VALUE_NUMBER;
  RfbenchRange range{.min = nan, .max = nan};
  std::vector<std::string> choices;
  std::uint32_t flags = 0;
  bool boolean = false;
  std::int64_t integer = 0;
  double number = 0.0;
  std::string text; // the choice or text value the setting starts with
};

struct Action {
  std::string name;
  std::string label;
  std::string help;
};

struct CapSpec {
  std::string id;
  std::string name;
  bool active = true;                                // whether this instance is usable in the current mode; a mode switch flips it
  std::int64_t delay_ns = 0;                         // every call to this capability sleeps this long before it answers
  std::int64_t gap_every = 0;                        // every data block with this number since open carries a gap, 0 for none
  RfbenchRange frequency_hz{.min = 0.0, .max = 6e9}; // what the capability can tune to or measure
  RfbenchRange points{.min = 11.0, .max = 10001.0};  // spectrum
  std::vector<double> rbw_hz{1e3, 10e3, 100e3, 1e6}; // spectrum's discrete set
  RfbenchRange reference_level_dbm{.min = -150.0, .max = 30.0};
  RfbenchRange level_dbm{.min = -100.0, .max = 20.0}; // source and sensor
  RfbenchRange sample_rate_hz{.min = 1.0, .max = 100e6};
  double noise_floor_dbm_at_1khz = -100.0; // per kHz of the bandwidth, spectrum and IQ
  double noise_figure_db = 0.0;
  double accuracy_db = 1.0;
  std::vector<Tone> tones;       // what the spectrum and the IQ stream show
  std::vector<Channel> channels; // waveform
  RfbenchRange record_samples{.min = 10.0, .max = 100000.0};
  RfbenchRange segments{.min = 1.0, .max = 16.0};
  RfbenchRange trigger_level{.min = -10.0, .max = 10.0};
  RfbenchRange holdoff_s{.min = 0.0, .max = 1.0};
  RfbenchRange position{.min = 0.0, .max = 1.0};
  RfbenchRange averaging_count{.min = 1.0, .max = 64.0}; // power sensor
  double reading_dbm = -20.0;                            // power sensor's fixed level
  double cal_factor_db_per_ghz = 0.0;                    // power sensor's cal factor slope over frequency
  double backlog_s = 0.0;                                // IQ: how long a produced sample waits before it can be read
  std::int64_t trigger_every = 0;                        // IQ: a trigger fires at every sample index that is a multiple of this, 0 for none
  double applied_level_offset_db = 0.0;                  // source and s-parameters: how much above the ask it applies
  RfbenchRange if_bandwidth_hz{.min = 1.0, .max = 1e6};  // s-parameters
  double loss_db = 10.0;                                 // s-parameters: the attenuation of S21 and S12
  double dut_delay_s = 1e-9;                             // s-parameters: the delay of S21 and S12
  double return_loss_db = 30.0;                          // s-parameters: the return loss of S11 and S22
  std::vector<Setting> settings;                         // device_settings
  std::vector<Action> actions;                           // device_settings
};

struct Faults {
  std::int64_t timeout_calls = 0;         // this many capability calls answer TIMEOUT first
  std::int64_t disconnect_calls = 0;      // the call after this many answers DISCONNECTED, and so does every later one
  std::int64_t disconnect_blocks = 0;     // the data call after this many delivered blocks answers DISCONNECTED
  std::int64_t bad_reply_call = 0;        // this call answers DEVICE with a corrupt reply
  std::int64_t event_call = 0;            // this call reports a settings change of the first capability instance through the host
  std::int64_t hang_calls = 0;            // this many data calls block until the test releases them, ignoring abort: they exercise the watchdog
  std::int64_t hang_control_calls = 0;    // the first this many non-data calls block until the test releases them: a call that hangs the
                                          // engine mid-request, for the watchdog's Hung and the answer the running caller must get
  std::int64_t mode_switch_call = 0;      // this call raises RFBENCH_EVENT_MODE_CHANGED and swaps the active capabilities to their other mode
  std::int64_t mode_switch_back_call = 0; // this later call swaps them back, so one scenario shows the pause and the resume
  bool until_reopen = false;              // the faults strike only the first instrument opened at this address; a reopen sees the device back
};

struct Scenario {
  std::string vendor = "RFBench";
  std::string model = "Simulated instrument";
  std::string serial = "0";
  std::string firmware = "0.0.1";
  std::vector<CapSpec> caps;
  Faults faults;
  bool faults_live = true; // false when until_reopen and this is not the first open of the address: the faults stay off
};

/**
 * Reads the tones of a spectrum or IQ capability.
 *
 * @param value the JSON array
 * @param path the key's path
 *
 * @return the tones
 */
[[nodiscard]] std::vector<Tone> parse_tones(nlohmann::json const &value, std::string path) {
  std::vector<Tone> tones;
  if(!value.is_array()) {
    refuse(path, "must be an array of tones");
  }
  if(value.size() > max_list_items) {
    refuse(path, "lists more tones than the 64 a scenario may have");
  }
  for(std::size_t index = 0; index < value.size(); ++index) {
    nlohmann::json tone_object = value[index];
    std::string const tone_path = path + "[" + std::to_string(index) + "]";
    if(!tone_object.is_object()) {
      refuse(tone_path, "must be an object");
    }
    auto const found_frequency = tone_object.find("frequency_hz");
    auto const found_level = tone_object.find("level_dbm");
    if(found_frequency == tone_object.end()) {
      refuse(tone_path, "has no frequency_hz");
    }
    tones.push_back({.frequency_hz = need_number(*found_frequency, tone_path + ".frequency_hz"),
                     .level_dbm = found_level == tone_object.end() ? -30.0 : need_number(*found_level, tone_path + ".level_dbm")});
    tone_object.erase("frequency_hz");
    tone_object.erase("level_dbm");
    require_read_all(tone_object, tone_path);
  }
  return tones;
}

/**
 * Reads the channels of a waveform capability.
 *
 * @param value the JSON array
 * @param path the key's path
 *
 * @return the channels
 */
[[nodiscard]] std::vector<Channel> parse_channels(nlohmann::json const &value, std::string path) {
  std::vector<Channel> channels;
  if(!value.is_array() || value.empty() || value.size() > 32) {
    refuse(path, "must be an array of 1 to 32 channels");
  }
  for(std::size_t index = 0; index < value.size(); ++index) {
    nlohmann::json channel_object = value[index];
    std::string const channel_path = path + "[" + std::to_string(index) + "]";
    if(!channel_object.is_object()) {
      refuse(channel_path, "must be an object");
    }
    Channel channel;
    channel.name = take_string(channel_object, "name", channel_path, "CH" + std::to_string(index + 1));
    channel.unit = take_string(channel_object, "unit", channel_path, "V");
    channel.scale = take_number(channel_object, "scale", channel_path, 1.0);
    channel.offset = take_number(channel_object, "offset", channel_path, 0.0);
    channel.frequency_hz = take_number(channel_object, "frequency_hz", channel_path, 1e6);
    channel.amplitude = take_number(channel_object, "amplitude", channel_path, 1.0);
    require_read_all(channel_object, channel_path);
    channels.push_back(std::move(channel));
  }
  return channels;
}

/**
 * Reads one device setting.
 *
 * @param value the JSON object
 * @param path the key's path
 *
 * @return the setting
 */
[[nodiscard]] Setting parse_setting(nlohmann::json const &value, std::string path) {
  if(!value.is_object()) {
    refuse(path, "must be an object");
  }
  nlohmann::json object = value;
  Setting setting;
  setting.name = take_string(object, "name", path, "");
  if(setting.name.empty()) {
    refuse(path, "has no name");
  }
  setting.label = take_string(object, "label", path, setting.name);
  setting.help = take_string(object, "help", path, "");
  setting.unit = take_string(object, "unit", path, "");
  std::string const type = take_string(object, "type", path, "number");
  if(type == "bool") {
    setting.type = RFBENCH_VALUE_BOOL;
  } else if(type == "integer") {
    setting.type = RFBENCH_VALUE_INTEGER;
  } else if(type == "number") {
    setting.type = RFBENCH_VALUE_NUMBER;
  } else if(type == "choice") {
    setting.type = RFBENCH_VALUE_CHOICE;
  } else if(type == "text") {
    setting.type = RFBENCH_VALUE_TEXT;
  } else {
    refuse(path + ".type", "is not bool, integer, number, choice or text");
  }
  setting.range = take_range(object, "range", path, RfbenchRange{.min = nan, .max = nan});
  auto const found_choices = object.find("choices");
  if(found_choices != object.end()) {
    if(!found_choices->is_array()) {
      refuse(path + ".choices", "must be an array of texts");
    }
    if(found_choices->size() > max_list_items) {
      refuse(path + ".choices", "lists more choices than the 64 a scenario may have");
    }
    for(nlohmann::json const &choice : *found_choices) {
      setting.choices.push_back(need_string(choice, path + ".choices"));
    }
    object.erase(found_choices);
  }
  auto const found_flags = object.find("flags");
  if(found_flags != object.end()) {
    if(!found_flags->is_array()) {
      refuse(path + ".flags", "must be an array of read_only and output");
    }
    for(nlohmann::json const &flag : *found_flags) {
      std::string const name = need_string(flag, path + ".flags");
      if(name == "read_only") {
        setting.flags |= RFBENCH_SETTING_READ_ONLY;
      } else if(name == "output") {
        setting.flags |= RFBENCH_SETTING_OUTPUT;
      } else {
        refuse(path + ".flags", "is not read_only or output");
      }
    }
    object.erase(found_flags);
  }
  auto const found_value = object.find("value");
  if(found_value != object.end()) {
    switch(setting.type) {
    case RFBENCH_VALUE_BOOL:
      if(!found_value->is_boolean()) {
        refuse(path + ".value", "must be true or false");
      }
      setting.boolean = found_value->get<bool>();
      break;
    case RFBENCH_VALUE_INTEGER:
      if(!found_value->is_number_integer()) {
        refuse(path + ".value", "must be a whole number");
      }
      setting.integer = found_value->get<std::int64_t>();
      break;
    case RFBENCH_VALUE_NUMBER:
      setting.number = need_number(*found_value, path + ".value");
      break;
    case RFBENCH_VALUE_CHOICE:
      if(!found_value->is_string()) {
        refuse(path + ".value", "must be a text");
      }
      if(std::ranges::none_of(setting.choices, [&](std::string const &choice) { return choice == found_value->get<std::string>(); })) {
        refuse(path + ".value", "is not one of the choices");
      }
      setting.text = found_value->get<std::string>();
      break;
    case RFBENCH_VALUE_TEXT:
      if(!found_value->is_string()) {
        refuse(path + ".value", "must be a text");
      }
      setting.text = found_value->get<std::string>();
      break;
    case RFBENCH_VALUE_UNKNOWN:
    case RFBENCH_VALUE_ACTION:
      break;
    }
    object.erase(found_value);
  }
  require_read_all(object, path);
  return setting;
}

/**
 * Reads one capability of a scenario.
 *
 * @param value the JSON object
 * @param path the key's path
 *
 * @return the capability
 */
[[nodiscard]] CapSpec parse_cap(nlohmann::json const &value, std::string path) {
  if(!value.is_object()) {
    refuse(path, "must be an object");
  }
  nlohmann::json object = value;
  CapSpec cap;
  cap.id = take_string(object, "class", path, "");
  if(cap.id != RFBENCH_SPECTRUM_V1 && cap.id != RFBENCH_IQ_V1 && cap.id != RFBENCH_WAVEFORM_V1 && cap.id != RFBENCH_POWER_SENSOR_V1 &&
     cap.id != RFBENCH_S_PARAMETERS_V1 && cap.id != RFBENCH_SIGNAL_SOURCE_V1 && cap.id != RFBENCH_DEVICE_SETTINGS_V1) {
    refuse(path + ".class", "names no capability this simulator has");
  }
  cap.name = take_string(object, "name", path, cap.id.substr(0, cap.id.find('.')));
  cap.active = take_flag(object, "active", path, true); // usable in the current mode; a mode switch flips it
  cap.delay_ns = take_count(object, "delay_ns", path, 0);
  if(cap.delay_ns > 10'000'000'000) {
    refuse(path + ".delay_ns", "asks for more than ten seconds"); // a longer sleep is a hung device, not a slow one
  }
  cap.gap_every = take_count(object, "gap_every", path, 0);
  if(cap.id == RFBENCH_S_PARAMETERS_V1) {
    cap.frequency_hz = {.min = 1e6, .max = 6e9}; // a VNA's defaults: 1 MHz to 6 GHz, stimulus -40 to 0 dBm
    cap.level_dbm = {.min = -40.0, .max = 0.0};
  }
  cap.frequency_hz = take_range(object, "frequency_hz", path, cap.frequency_hz);
  cap.sample_rate_hz = take_range(object, "sample_rate_hz", path, cap.sample_rate_hz);
  if(cap.sample_rate_hz.min <= 0.0) {
    refuse(path + ".sample_rate_hz", "must start above zero hertz");
  }
  if(cap.sample_rate_hz.max > 1.0e12) {
    refuse(path + ".sample_rate_hz", "must end at one terahertz or below"); // rates above this overflow the driver's sample counts
  }
  if(cap.id == RFBENCH_SPECTRUM_V1) {
    cap.points = take_range(object, "points", path, cap.points);
    if(cap.points.min < 2.0) {
      refuse(path + ".points", "must start at two points");
    }
    if(cap.points.max > 4.0e9) {
      refuse(path + ".points", "must end below four billion points"); // the driver casts the maximum to uint32
    }
    cap.reference_level_dbm = take_range(object, "reference_level_dbm", path, cap.reference_level_dbm);
    cap.noise_floor_dbm_at_1khz = take_number(object, "noise_floor_dbm_at_1khz", path, cap.noise_floor_dbm_at_1khz);
    cap.noise_figure_db = take_number(object, "noise_figure_db", path, cap.noise_figure_db);
    cap.accuracy_db = take_number(object, "accuracy_db", path, cap.accuracy_db);
    auto const found_rbw = object.find("rbw_hz");
    if(found_rbw != object.end()) {
      if(!found_rbw->is_array() || found_rbw->empty()) {
        refuse(path + ".rbw_hz", "must be an array of bandwidths");
      }
      cap.rbw_hz.clear();
      for(nlohmann::json const &rbw : *found_rbw) {
        double const bandwidth = need_number(rbw, path + ".rbw_hz");
        if(bandwidth <= 0.0) {
          refuse(path + ".rbw_hz", "must be above zero hertz");
        }
        cap.rbw_hz.push_back(bandwidth);
      }
      std::ranges::sort(cap.rbw_hz); // the limits report the first and last entry, so the set must be ascending
      object.erase(found_rbw);
    }
    auto const found_tones = object.find("tones");
    if(found_tones != object.end()) {
      cap.tones = parse_tones(*found_tones, path + ".tones");
      object.erase(found_tones);
    }
  } else if(cap.id == RFBENCH_IQ_V1) {
    cap.reference_level_dbm = take_range(object, "reference_level_dbm", path, cap.reference_level_dbm);
    cap.noise_floor_dbm_at_1khz = take_number(object, "noise_floor_dbm_at_1khz", path, cap.noise_floor_dbm_at_1khz);
    cap.noise_figure_db = take_number(object, "noise_figure_db", path, cap.noise_figure_db);
    cap.accuracy_db = take_number(object, "accuracy_db", path, cap.accuracy_db);
    cap.backlog_s = take_number(object, "backlog_s", path, 0.0);
    if(!(0.0 <= cap.backlog_s && cap.backlog_s <= 1.0)) {
      refuse(path + ".backlog_s", "must be 0 to 1 second");
    }
    cap.trigger_every = take_count(object, "trigger_every", path, 0); // 0, the default, means the blocks carry no triggers
    auto const found_tones = object.find("tones");
    if(found_tones != object.end()) {
      cap.tones = parse_tones(*found_tones, path + ".tones");
      object.erase(found_tones);
    }
  } else if(cap.id == RFBENCH_WAVEFORM_V1) {
    cap.record_samples = take_range(object, "record_samples", path, cap.record_samples);
    if(cap.record_samples.min < 1.0) {
      refuse(path + ".record_samples", "must start at one sample");
    }
    if(cap.record_samples.max > 1.0e15) {
      refuse(path + ".record_samples", "must end below 1e15 samples"); // the driver casts the default it picks to uint64
    }
    cap.segments = take_range(object, "segments", path, cap.segments);
    if(cap.segments.min < 1.0) {
      refuse(path + ".segments", "must start at one segment");
    }
    if(cap.segments.max > 1.0e5) {
      refuse(path + ".segments", "must end below 1e5 segments"); // the driver multiplies the count into buffer sizes
    }
    cap.trigger_level = take_range(object, "trigger_level", path, cap.trigger_level);
    cap.holdoff_s = take_range(object, "holdoff_s", path, cap.holdoff_s);
    if(cap.holdoff_s.max > 1.0e6) {
      refuse(path + ".holdoff_s", "must end below 1e6 seconds"); // the driver casts holdoff × sample rate to int64
    }
    cap.position = take_range(object, "position", path, cap.position);
    if(cap.position.min < 0.0 || cap.position.max > 1.0) {
      refuse(path + ".position", "must sit within 0 to 1");
    }
    auto const found_channels = object.find("channels");
    if(found_channels == object.end()) {
      cap.channels.push_back(Channel{.name = "CH1", .unit = "V"}); // one channel, one volt per division, a megahertz sine of one volt
    } else {
      cap.channels = parse_channels(*found_channels, path + ".channels");
      object.erase(found_channels);
    }
  } else if(cap.id == RFBENCH_POWER_SENSOR_V1) {
    cap.level_dbm = take_range(object, "level_dbm", path, cap.level_dbm);
    cap.averaging_count = take_range(object, "averaging_count", path, cap.averaging_count);
    if(cap.averaging_count.min < 1.0) {
      refuse(path + ".averaging_count", "must start at one reading");
    }
    if(cap.averaging_count.max > 1.0e6) {
      refuse(path + ".averaging_count", "must end below 1e6 readings"); // every reading folds that many draws while the instrument is locked
    }
    cap.reading_dbm = take_number(object, "reading_dbm", path, cap.reading_dbm);
    if(!(cap.level_dbm.min <= cap.reading_dbm && cap.reading_dbm <= cap.level_dbm.max)) {
      refuse(path + ".reading_dbm", "is outside the level range");
    }
    cap.cal_factor_db_per_ghz = take_number(object, "cal_factor_db_per_ghz", path, cap.cal_factor_db_per_ghz);
    cap.accuracy_db = take_number(object, "accuracy_db", path, cap.accuracy_db);
  } else if(cap.id == RFBENCH_S_PARAMETERS_V1) {
    cap.points = take_range(object, "points", path, cap.points);
    if(cap.points.min < 2.0 || cap.points.max > 1.0e6) {
      refuse(path + ".points", "must lie within 2 to 1e6 points"); // the driver sizes sweeps from the maximum
    }
    cap.if_bandwidth_hz = take_range(object, "if_bandwidth_hz", path, cap.if_bandwidth_hz);
    cap.level_dbm = take_range(object, "level_dbm", path, cap.level_dbm);
    cap.averaging_count = take_range(object, "averaging_count", path, cap.averaging_count);
    if(cap.averaging_count.min < 1.0 || cap.averaging_count.max > 1.0e6) {
      refuse(path + ".averaging_count", "must lie within 1 to 1e6 sweeps");
    }
    cap.loss_db = take_number(object, "loss_db", path, cap.loss_db);
    cap.dut_delay_s = take_number(object, "dut_delay_s", path, cap.dut_delay_s);
    cap.return_loss_db = take_number(object, "return_loss_db", path, cap.return_loss_db);
    cap.applied_level_offset_db = take_number(object, "applied_level_offset_db", path, cap.applied_level_offset_db);
  } else if(cap.id == RFBENCH_SIGNAL_SOURCE_V1) {
    cap.level_dbm = take_range(object, "level_dbm", path, cap.level_dbm);
    cap.applied_level_offset_db = take_number(object, "applied_level_offset_db", path, cap.applied_level_offset_db);
  } else if(cap.id == RFBENCH_DEVICE_SETTINGS_V1) {
    auto const found_settings = object.find("settings");
    if(found_settings != object.end()) {
      if(!found_settings->is_array()) {
        refuse(path + ".settings", "must be an array of settings");
      }
      if(found_settings->size() > max_list_items) {
        refuse(path + ".settings", "lists more settings than the 64 a scenario may have");
      }
      for(std::size_t index = 0; index < found_settings->size(); ++index) {
        cap.settings.push_back(parse_setting((*found_settings)[index], path + ".settings[" + std::to_string(index) + "]"));
      }
      object.erase(found_settings);
    }
    auto const found_actions = object.find("actions");
    if(found_actions != object.end()) {
      if(!found_actions->is_array()) {
        refuse(path + ".actions", "must be an array of actions");
      }
      if(found_actions->size() > max_list_items) {
        refuse(path + ".actions", "lists more actions than the 64 a scenario may have");
      }
      for(std::size_t index = 0; index < found_actions->size(); ++index) {
        nlohmann::json action_object = (*found_actions)[index];
        std::string const action_path = path + ".actions[" + std::to_string(index) + "]";
        if(!action_object.is_object()) {
          refuse(action_path, "must be an object");
        }
        Action action;
        action.name = take_string(action_object, "name", action_path, "");
        if(action.name.empty()) {
          refuse(action_path, "has no name");
        }
        action.label = take_string(action_object, "label", action_path, action.name);
        action.help = take_string(action_object, "help", action_path, "");
        require_read_all(action_object, action_path);
        cap.actions.push_back(std::move(action));
      }
      object.erase(found_actions);
    }
  }
  require_read_all(object, path);
  return cap;
}

/**
 * Counts the deepest JSON nesting a text opens, so that a hostile one is refused before any value is copied recursively.
 *
 * @param text the JSON text
 * @param limit the deepest nesting still accepted
 *
 * @return true when the text nests within the limit
 */
[[nodiscard]] bool shallow_enough(std::string_view text, std::size_t limit) {
  bool in_string = false;
  bool escaped = false;
  std::size_t depth = 0;
  for(char const symbol : text) {
    if(in_string) {
      if(escaped) {
        escaped = false;
      } else if(symbol == '\\') {
        escaped = true;
      } else if(symbol == '"') {
        in_string = false;
      }
    } else if(symbol == '"') {
      in_string = true;
    } else if(symbol == '{' || symbol == '[') {
      if(++depth > limit) {
        return false;
      }
    } else if(symbol == '}' || symbol == ']') {
      --depth;
    }
  }
  return true;
}

/**
 * Reads a scenario.
 *
 * @param text the JSON text
 *
 * @return the scenario, or why it was refused, naming the key
 */
[[nodiscard]] Outcome<Scenario> parse(std::string_view text) {
  if(!shallow_enough(text, 16)) { // the schema nests five deep at most; more than this is a stack attack, not a scenario
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "scenario: the JSON nests deeper than 16 levels");
  }
  nlohmann::json root = nlohmann::json::parse(text, nullptr, false);
  if(root.is_discarded()) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "scenario: the JSON does not parse");
  }
  try {
    if(!root.is_object()) {
      refuse("scenario", "must be an object");
    }
    Scenario scenario;
    auto const found_identity = root.find("identity");
    if(found_identity != root.end()) {
      nlohmann::json identity = *found_identity;
      if(!identity.is_object()) {
        refuse("identity", "must be an object");
      }
      scenario.vendor = take_string(identity, "vendor", "identity", scenario.vendor);
      scenario.model = take_string(identity, "model", "identity", scenario.model);
      scenario.serial = take_string(identity, "serial", "identity", scenario.serial);
      scenario.firmware = take_string(identity, "firmware", "identity", scenario.firmware);
      require_read_all(identity, "identity");
      root.erase("identity");
    }
    auto const found_caps = root.find("capabilities");
    if(found_caps == root.end()) {
      refuse("scenario", "has no capabilities");
    }
    if(!found_caps->is_array() || found_caps->empty()) {
      refuse("capabilities", "must be an array of at least one capability");
    }
    for(std::size_t index = 0; index < found_caps->size(); ++index) {
      scenario.caps.push_back(parse_cap((*found_caps)[index], "capabilities[" + std::to_string(index) + "]"));
    }
    root.erase("capabilities");
    auto const found_faults = root.find("faults");
    if(found_faults != root.end()) {
      nlohmann::json faults_object = *found_faults;
      if(!faults_object.is_object()) {
        refuse("faults", "must be an object");
      }
      scenario.faults.timeout_calls = take_count(faults_object, "timeout_calls", "faults", 0);
      scenario.faults.disconnect_calls = take_count(faults_object, "disconnect_calls", "faults", 0);
      scenario.faults.disconnect_blocks = take_count(faults_object, "disconnect_blocks", "faults", 0);
      scenario.faults.bad_reply_call = take_count(faults_object, "bad_reply_call", "faults", 0);
      scenario.faults.event_call = take_count(faults_object, "event_call", "faults", 0);
      scenario.faults.hang_calls = take_count(faults_object, "hang_calls", "faults", 0);
      scenario.faults.hang_control_calls = take_count(faults_object, "hang_control_calls", "faults", 0);
      scenario.faults.mode_switch_call = take_count(faults_object, "mode_switch_call", "faults", 0);
      scenario.faults.mode_switch_back_call = take_count(faults_object, "mode_switch_back_call", "faults", 0);
      scenario.faults.until_reopen = take_flag(faults_object, "until_reopen", "faults", false);
      require_read_all(faults_object, "faults");
      root.erase("faults");
    }
    require_read_all(root, "scenario");
    return scenario;
  } catch(BadScenario const &bad) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "scenario: " + bad.message);
  }
}

// ---- the instrument a scenario describes ----

class ScnScope;

// What the capability instances of one scenario instrument share; the mutex guards everything below it.
struct Shared {
  explicit Shared(RfbenchHost const &host, Scenario scenario_) : host{host}, scenario{std::move(scenario_)} {}

  RfbenchHost const &host;
  Scenario scenario;
  std::mutex mutex;
  std::atomic<std::int64_t> abort_seq = 0; // raised by abort(); a blocking read ends when it notices the change
  std::uint64_t generation = 1;
  std::int64_t calls = 0;              // capability calls since open, the reference of the call-counting faults
  std::int64_t blocks = 0;             // data blocks delivered since open, the reference of disconnect_blocks
  std::int64_t hangs_used = 0;         // data calls already parked by hang_calls, so the release frees only the intended ones
  std::int64_t control_hangs_used = 0; // non-data calls already parked by hang_control_calls
  bool disconnected = false;           // a fault parked the device; every later call says it is gone
  bool mode_toggled = false;           // a mode_switch_call flipped the active capabilities to their other mode
  std::mt19937_64 random{12345};
  double zero_offset_db = 0.0; // the power sensor's zero: subtracted from every reading
  double sensor_raw_dbm = 0.0; // the sensor's last reading before the zero, what a zero action stores
  bool sensor_read_once = false;
  bool force_next = false;            // a force_trigger action took effect: the scope's next record starts without a trigger
  ScnScope *scope = nullptr;          // the waveform instance a force_trigger or autoset acts on
  CapSpec const *power_cap = nullptr; // the sensor's scenario entry, for a zero before the first reading
  double sensor_frequency_hz = 0.0;   // the sensor's current frequency, for the same

  /**
   * Takes one call of the instrument's budget: DISCONNECTED first (an already gone device, then a disconnect_calls overrun), then
   * TIMEOUT, then the bad reply's DEVICE, then the settings event; a data call also sees the disconnect_blocks fault. The mutex is held.
   *
   * @param data true for a call that would deliver samples
   *
   * @return success when the call may run, or why it refuses
   */
  Result check(bool data) {
    if(disconnected) {
      return fail(RFBENCH_ERROR_DISCONNECTED, "the simulated device is gone");
    }
    ++calls;
    std::int64_t const number = calls;
    if(!scenario.faults_live) {
      return {}; // an until_reopen address opened a second time: the device came back and its faults stay off
    }
    if(!data && control_hangs_used < scenario.faults.hang_control_calls) {
      // A control call parked for the hang fault, ignoring abort: nothing but release_hangs frees it, so the watchdog moves the
      // instrument to Hung around it. The park holds the instrument mutex, which keeps the instrument's other calls waiting too —
      // the engine issues one call at a time and its abort is an atomic count, so nothing else needs the mutex while it is held.
      ++control_hangs_used;
      auto const token = hang_release_token.load();
      while(hang_release_token.load() == token) {
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
      }
    }
    if(scenario.faults.disconnect_calls > 0 && number > scenario.faults.disconnect_calls) {
      disconnected = true;
      return fail(RFBENCH_ERROR_DISCONNECTED, "the simulated device was unplugged");
    }
    if(number <= scenario.faults.timeout_calls) {
      return fail(RFBENCH_ERROR_TIMEOUT, "the simulated device is slow");
    }
    if(number == scenario.faults.bad_reply_call) {
      return fail(RFBENCH_ERROR_DEVICE, "\xC3\x28 the device answered with bytes that are no text"); // an invalid UTF-8 sequence on purpose
    }
    if(number == scenario.faults.event_call) {
      ++generation; // the ABI grows the generation with every settings-changed event
      host.event(host.context, RFBENCH_EVENT_SETTINGS_CHANGED, scenario.caps.front().id.c_str(), 0, "the device changed its own settings");
    }
    if(number == scenario.faults.mode_switch_call || (number == scenario.faults.mode_switch_back_call && mode_toggled)) {
      mode_toggled = !mode_toggled; // the two modes exclude each other's capabilities; the engine re-reads which are active
      ++generation;
      host.event(host.context, RFBENCH_EVENT_MODE_CHANGED, nullptr, 0, "the simulated device switched modes");
    }
    if(data && scenario.faults.disconnect_blocks > 0 && blocks >= scenario.faults.disconnect_blocks) {
      disconnected = true;
      return fail(RFBENCH_ERROR_DISCONNECTED, "the simulated device went away mid-stream");
    }
    return {};
  }

  /**
   * Sleeps the capability's configured delay. Callers run it before taking the mutex, so that a slow call never blocks the
   * instrument's other calls.
   *
   * @param cap the capability being called
   */
  void wait(CapSpec const &cap) const {
    if(cap.delay_ns > 0) {
      std::this_thread::sleep_for(std::chrono::nanoseconds{cap.delay_ns});
    }
  }

  /**
   * Parks a data call for the hang fault, ignoring abort: it waits until a test releases it. Runs before the mutex, so the parked call
   * never blocks the instrument's other calls and the engine's watchdog can move the instrument to Hung around it.
   */
  void hang_data() {
    if(!scenario.faults_live || scenario.faults.hang_calls <= 0) {
      return;
    }
    if(hangs_used >= scenario.faults.hang_calls) {
      return;
    }
    ++hangs_used;
    auto const token = hang_release_token.load();
    while(hang_release_token.load() == token) {
      std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
  }

  /**
   * Tells whether a capability is usable in the instrument's current mode: its declared active flag, flipped by a mode switch.
   *
   * @param cap the capability
   *
   * @return true when its mode is active now
   */
  [[nodiscard]] bool active_for(CapSpec const &cap) const { return cap.active != mode_toggled; }

  /**
   * Counts one delivered data block and says the flags it carries. The mutex is held.
   *
   * @param cap the capability that delivered it
   *
   * @return the RfbenchResultFlags bits
   */
  std::uint32_t delivered(CapSpec const &cap) {
    ++blocks;
    return cap.gap_every > 0 && blocks % cap.gap_every == 0 ? RFBENCH_RESULT_GAP : 0U;
  }
};

/**
 * Rounds a bandwidth to the nearest of a capability's set, on a logarithmic scale.
 *
 * @param cap the spectrum capability
 * @param target_hz the wanted bandwidth
 *
 * @return the bandwidth the instrument has
 */
[[nodiscard]] double nearest_rbw(CapSpec const &cap, double target_hz) {
  return *std::ranges::min_element(cap.rbw_hz, {}, [&](double value) { return std::abs(std::log(value / target_hz)); });
}

// One capability instance of the instrument; ops() answers capability_ops and switch_output_off() takes part in outputs_off.
class InstanceBase {
public:
  InstanceBase(InstanceBase const &) = delete;
  InstanceBase &operator=(InstanceBase const &) = delete;
  InstanceBase(InstanceBase &&) = delete;
  InstanceBase &operator=(InstanceBase &&) = delete;
  virtual ~InstanceBase() = default;

  /**
   * Returns this instance's self and its class table.
   *
   * @return the instance
   */
  [[nodiscard]] virtual RfbenchCapability ops() noexcept = 0;

  /** Switches off what this instance can put on a connector, if anything. */
  virtual void switch_output_off() noexcept {}

protected:
  InstanceBase() = default;
};

// The spectrum instance: a noise floor and the scenario's tones, detected as a swept analyzer would.
class ScnSpectrum final : public InstanceBase {
public:
  ScnSpectrum(Shared &shared, CapSpec const &cap) : shared{shared}, cap{cap} {
    settings.struct_size = sizeof(settings);
    settings.center_hz = (cap.frequency_hz.min + cap.frequency_hz.max) / 2.0;
    settings.span_hz = std::min(1e6, cap.frequency_hz.max);
    settings.points = std::min<std::uint32_t>(1001U, static_cast<std::uint32_t>(cap.points.max));
    settings.rbw_hz = cap.rbw_hz.back();
    settings.detector = RFBENCH_DETECTOR_PEAK;
    settings.fields = supported_fields;
    settings.trigger.struct_size = sizeof(settings.trigger); // source CHANNEL, mode AUTO: the sweep runs free
  }

  Result limits(RfbenchSpectrumLimits &limits) const;
  Result configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied);
  Result acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied);

  [[nodiscard]] RfbenchCapability ops() noexcept override { return {.self = this, .ops = &rfbench::driver::spectrum_v1<ScnSpectrum>}; }

private:
  static constexpr std::uint64_t supported_fields =
      RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_DETECTOR | RFBENCH_SPECTRUM_REFERENCE_LEVEL;
  static constexpr std::uint32_t detectors = 1U << RFBENCH_DETECTOR_PEAK | 1U << RFBENCH_DETECTOR_SAMPLE | 1U << RFBENCH_DETECTOR_RMS;

  Shared &shared;
  CapSpec const &cap;
  RfbenchSpectrumSettings settings{}; // every field is set here or in the constructor; no byte stays uninitialized
  std::uint64_t sweeps = 0;

  /**
   * Copies the settings the instrument has.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSpectrumSettings &applied) const;

  /**
   * Computes the level of one point of a sweep.
   *
   * @param frequency_hz the point's frequency
   * @param random the generator of the instrument
   *
   * @return the level in dBm
   */
  [[nodiscard]] double level_dbm(double frequency_hz, std::mt19937_64 &random) const;
};

Result ScnSpectrum::limits(RfbenchSpectrumLimits &limits) const {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  limits.fields = supported_fields;
  limits.frequency_hz = cap.frequency_hz;
  limits.span_hz = {.min = 1.0, .max = cap.frequency_hz.max};
  limits.points = cap.points;
  limits.rbw_hz = {.min = cap.rbw_hz.front(), .max = cap.rbw_hz.back()};
  limits.rbw_values = cap.rbw_hz.data();
  limits.rbw_value_count = static_cast<std::uint32_t>(cap.rbw_hz.size());
  limits.reference_level_dbm = cap.reference_level_dbm;
  limits.rbw_enbw_ratio = 1.065; // of a Gaussian filter
  limits.detectors = detectors;
  limits.trace_modes = 1U << RFBENCH_TRACE_CLEAR_WRITE;
  limits.triggers = 1U << RFBENCH_TRIGGER_SOURCE_CHANNEL; // the sweep runs free; the only source it could arm on is its own input
  limits.frequency_references = 1U << RFBENCH_REFERENCE_INTERNAL;
  limits.unit = RFBENCH_UNIT_DBM;
  return {};
}

void ScnSpectrum::report(RfbenchSpectrumSettings &applied) const {
  applied.fields = supported_fields;
  applied.center_hz = settings.center_hz;
  applied.span_hz = settings.span_hz;
  applied.points = settings.points;
  applied.rbw_hz = settings.rbw_hz;
  applied.rbw_auto = settings.rbw_auto;
  applied.detector = settings.detector;
  applied.trace_mode = RFBENCH_TRACE_CLEAR_WRITE;
  applied.reference_level_dbm = settings.reference_level_dbm;
  applied.trigger = settings.trigger; // the scenario spectrum sweeps free: the trigger stays AUTO on its own input
  applied.frequency_reference = RFBENCH_REFERENCE_INTERNAL;
  applied.settings_generation = shared.generation;
}

Result ScnSpectrum::configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied) {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  report(applied);
  if(std::uint64_t const unknown = requested.fields & ~supported_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the scenario spectrum does not have this setting", unknown & -unknown);
  }
  auto has = [&](RfbenchSpectrumField field) { return (requested.fields & field) != 0; };
  RfbenchSpectrumSettings next = settings;
  if(has(RFBENCH_SPECTRUM_FREQUENCY)) {
    next.center_hz = requested.center_hz;
    next.span_hz = requested.span_hz;
    // the comparisons are written so that NaN fails them
    if(!(1.0 <= next.span_hz && next.span_hz <= cap.frequency_hz.max && next.center_hz - next.span_hz / 2 >= cap.frequency_hz.min &&
         next.center_hz + next.span_hz / 2 <= cap.frequency_hz.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the frequency range must lie within the analyzer's, with a span of at least 1 Hz",
                  RFBENCH_SPECTRUM_FREQUENCY);
    }
  }
  if(has(RFBENCH_SPECTRUM_POINTS)) {
    next.points = requested.points;
    if(!(cap.points.min <= static_cast<double>(next.points) && static_cast<double>(next.points) <= cap.points.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the points are out of range", RFBENCH_SPECTRUM_POINTS);
    }
  }
  if(has(RFBENCH_SPECTRUM_RBW)) {
    next.rbw_auto = requested.rbw_auto;
    if(!next.rbw_auto) {
      if(!(requested.rbw_hz > 0.0 && std::isfinite(requested.rbw_hz))) {
        return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the RBW must be a positive number", RFBENCH_SPECTRUM_RBW);
      }
    }
  }
  if(has(RFBENCH_SPECTRUM_DETECTOR)) {
    if(requested.detector >= 32 || ((detectors >> requested.detector) & 1U) == 0) {
      return fail(RFBENCH_ERROR_UNSUPPORTED, "the detector is peak, sample or rms", RFBENCH_SPECTRUM_DETECTOR);
    }
    next.detector = requested.detector;
  }
  if(has(RFBENCH_SPECTRUM_REFERENCE_LEVEL)) {
    next.reference_level_dbm = requested.reference_level_dbm;
    if(!(cap.reference_level_dbm.min <= next.reference_level_dbm && next.reference_level_dbm <= cap.reference_level_dbm.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the reference level is out of range", RFBENCH_SPECTRUM_REFERENCE_LEVEL);
    }
  }
  if(next.rbw_auto) {
    next.rbw_hz = nearest_rbw(cap, next.span_hz / next.points);
  } else if(has(RFBENCH_SPECTRUM_RBW)) {
    next.rbw_hz = nearest_rbw(cap, requested.rbw_hz);
  }
  if(std::memcmp(&next, &settings, sizeof(next)) != 0) {
    ++shared.generation;
    settings = next;
  }
  report(applied);
  return {};
}

double ScnSpectrum::level_dbm(double frequency_hz, std::mt19937_64 &random) const {
  double const noise_mw = std::pow(10.0, (cap.noise_floor_dbm_at_1khz + cap.noise_figure_db) / 10.0) * settings.rbw_hz / 1e3;
  std::uniform_real_distribution<double> uniform;
  double noise_sum = 0.0;
  double noise_max = 0.0;
  double noise_first = 0.0;
  constexpr int samples = 8; // noise samples per point that the detectors combine
  for(int sample = 0; sample < samples; ++sample) {
    double const power = -std::log(1.0 - uniform(random)); // noise power in a bin is exponentially distributed
    if(sample == 0) {
      noise_first = power;
    }
    noise_sum += power;
    noise_max = std::max(noise_max, power);
  }
  double const factor = settings.detector == RFBENCH_DETECTOR_PEAK     ? noise_max
                        : settings.detector == RFBENCH_DETECTOR_SAMPLE ? noise_first
                                                                       : noise_sum / samples;
  double power_mw = noise_mw * factor;
  for(Tone const &tone : cap.tones) { // a Gaussian filter is 3 dB down at half the RBW from its center
    double const offset = 2.0 * (frequency_hz - tone.frequency_hz) / settings.rbw_hz;
    power_mw += std::pow(10.0, tone.level_dbm / 10.0) * std::exp2(-offset * offset);
  }
  return 10.0 * std::log10(power_mw);
}

Result ScnSpectrum::acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied) {
  shared.hang_data(); // a hang fault parks here, ignoring abort, until the test releases it
  shared.wait(cap);   // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(true); !checked.has_value()) {
    return checked;
  }
  report(applied);
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  trace.points = settings.points;
  if(rfbench::driver::buffer_capacity(trace.levels, sizeof(float)) < settings.points) {
    return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, "the trace has " + std::to_string(settings.points) + " points");
  }
  trace.start = {.ns = now_ns(), .fs = 0, .source = RFBENCH_TIME_HOST};
  std::mt19937_64 random{++sweeps}; // a sweep is deterministic in its number, so tests can check its shape
  trace.start_hz = settings.center_hz - settings.span_hz / 2;
  trace.stop_hz = settings.center_hz + settings.span_hz / 2;
  double const step_hz = (trace.stop_hz - trace.start_hz) / (settings.points - 1);
  auto *const levels = rfbench::driver::buffer_channel<float>(trace.levels, 0);
  for(std::uint32_t point = 0; point < settings.points; ++point) {
    levels[point] = static_cast<float>(level_dbm(trace.start_hz + point * step_hz, random));
  }
  trace.levels.channels = 1;
  trace.end = {.ns = now_ns(), .fs = 0, .source = RFBENCH_TIME_HOST};
  trace.flags = shared.delivered(cap);
  trace.level_accuracy_db = cap.accuracy_db;
  trace.unit = RFBENCH_UNIT_DBM;
  trace.calibration = RFBENCH_CALIBRATION_INSTRUMENT;
  trace.settings_generation = shared.generation;
  return {};
}

// The IQ instance: the scenario's tones filtered to the sampled band, on a complex Gaussian noise floor, at the sample rate, in real
// time. Reads run on another thread than the control calls, so every lock of Shared guards them too.
class ScnIq final : public InstanceBase {
public:
  ScnIq(Shared &shared, CapSpec const &cap) : shared{shared}, cap{cap} {
    settings.struct_size = sizeof(settings);
    settings.center_hz = (cap.frequency_hz.min + cap.frequency_hz.max) / 2.0;
    settings.sample_rate_hz = std::min(1e6, cap.sample_rate_hz.max);
    settings.format = RFBENCH_SAMPLES_CF32;
    settings.fields = RFBENCH_IQ_FREQUENCY | RFBENCH_IQ_SAMPLE_RATE | RFBENCH_IQ_REFERENCE_LEVEL | RFBENCH_IQ_FORMAT;
  }

  Result limits(RfbenchIqLimits &limits) const;
  Result configure(RfbenchIqSettings const &requested, RfbenchIqSettings &applied);
  Result start();
  Result read(std::int64_t timeout_ns, RfbenchIqBlock &block);
  void stop();

  [[nodiscard]] RfbenchCapability ops() noexcept override { return {.self = this, .ops = &rfbench::driver::iq_v1<ScnIq>}; }

private:
  using Clock = std::chrono::steady_clock;

  static constexpr std::chrono::milliseconds read_slice{1}; // how long a read sleeps before it looks at the clock again

  Shared &shared;
  CapSpec const &cap;
  RfbenchIqSettings settings{}; // every field is set here or in the constructor; no byte stays uninitialized
  bool running = false;
  std::uint64_t next_sample = 0;                // the index of the next sample to deliver
  std::uint64_t segment_sample = 0;             // the index of the first sample of the current settings
  Clock::time_point segment_start;              // when that sample was taken
  std::vector<std::uint64_t> trigger_positions; // the trigger positions of the block being filled, valid until the next read

  /** Starts a new segment of samples now; the unread samples of the old settings are dropped. */
  void restart_segment();

  /**
   * Fills the block's trigger list: with a trigger period set, a trigger fired at every sample index that is its multiple, so the
   * positions within this block are ascending and below its count, as the ABI asks; without one, the block carries none.
   *
   * @param block the block being filled
   * @param first the index of the block's first sample
   * @param count the samples of the block
   */
  void fill_triggers(RfbenchIqBlock &block, std::uint64_t first, std::uint64_t count) {
    trigger_positions.clear();
    if(cap.trigger_every > 0) {
      auto const period = static_cast<std::uint64_t>(cap.trigger_every);
      for(std::uint64_t sample = (first + period - 1) / period * period; sample < first + count && trigger_positions.size() < RFBENCH_MAX_IQ_TRIGGERS;
          sample += period) {
        trigger_positions.push_back(sample - first);
      }
    }
    block.trigger_samples = trigger_positions.empty() ? nullptr : trigger_positions.data();
    block.trigger_count = static_cast<std::uint32_t>(trigger_positions.size());
  }

  /**
   * Copies the settings the instrument has.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchIqSettings &applied) const;
};

void ScnIq::restart_segment() {
  segment_sample = next_sample;
  segment_start = Clock::now();
}

void ScnIq::report(RfbenchIqSettings &applied) const {
  applied.fields = settings.fields;
  applied.format = settings.format;
  applied.center_hz = settings.center_hz;
  applied.sample_rate_hz = settings.sample_rate_hz;
  applied.reference_level_dbm = settings.reference_level_dbm;
  applied.frequency_reference = RFBENCH_REFERENCE_INTERNAL;
  applied.settings_generation = shared.generation;
}

Result ScnIq::limits(RfbenchIqLimits &limits) const {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  limits.fields = settings.fields;
  limits.formats = 1U << RFBENCH_SAMPLES_CF32;
  limits.frequency_hz = cap.frequency_hz;
  limits.sample_rate_hz = cap.sample_rate_hz;
  limits.reference_level_dbm = cap.reference_level_dbm;
  limits.usable_bandwidth_fraction = nan;
  return {};
}

Result ScnIq::configure(RfbenchIqSettings const &requested, RfbenchIqSettings &applied) {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  report(applied);
  if(std::uint64_t const unknown = requested.fields & ~settings.fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the scenario IQ source does not have this setting", unknown & -unknown);
  }
  auto has = [&](RfbenchIqField field) { return (requested.fields & field) != 0; };
  RfbenchIqSettings next = settings;
  if(has(RFBENCH_IQ_FREQUENCY)) {
    next.center_hz = requested.center_hz;
    if(!(cap.frequency_hz.min <= next.center_hz && next.center_hz <= cap.frequency_hz.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the center is out of range", RFBENCH_IQ_FREQUENCY);
    }
  }
  if(has(RFBENCH_IQ_SAMPLE_RATE)) {
    next.sample_rate_hz = requested.sample_rate_hz;
    if(!(cap.sample_rate_hz.min <= next.sample_rate_hz && next.sample_rate_hz <= cap.sample_rate_hz.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the sample rate is out of range", RFBENCH_IQ_SAMPLE_RATE);
    }
  }
  if(has(RFBENCH_IQ_REFERENCE_LEVEL)) {
    next.reference_level_dbm = requested.reference_level_dbm;
    if(!(cap.reference_level_dbm.min <= next.reference_level_dbm && next.reference_level_dbm <= cap.reference_level_dbm.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the reference level is out of range", RFBENCH_IQ_REFERENCE_LEVEL);
    }
  }
  if(has(RFBENCH_IQ_FORMAT) && requested.format != RFBENCH_SAMPLES_CF32) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the format is CF32", RFBENCH_IQ_FORMAT);
  }
  if(std::memcmp(&next, &settings, sizeof(next)) != 0) {
    ++shared.generation;
    settings = next;
    if(running) {
      restart_segment(); // the samples of the old settings that were not read are dropped
    }
  }
  report(applied);
  return {};
}

Result ScnIq::start() {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  if(!running) {
    running = true;
    iq_stream_running = true;
    next_sample = 0;
    restart_segment();
  }
  return {};
}

void ScnIq::stop() {
  std::scoped_lock const lock{shared.mutex};
  if(running) {
    ++iq_stop_count; // a test counts stops to see the engine stop a stream its mode left unpolled
  }
  running = false;
  iq_stream_running = false;
}

Result ScnIq::read(std::int64_t timeout_ns, RfbenchIqBlock &block) {
  shared.hang_data(); // a hang fault parks here, ignoring abort, until the test releases it
  shared.wait(cap);
  std::int64_t const abort_seen = shared.abort_seq; // an abort while this read waits ends it; one before it started changes nothing
  {
    std::scoped_lock const lock{shared.mutex};
    if(Result const checked = shared.check(true); !checked.has_value()) {
      return checked;
    }
    if(!running) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the stream is not started");
    }
    if(timeout_ns < 0) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
    }
  }
  Clock::time_point const deadline = Clock::now() + std::chrono::nanoseconds{timeout_ns};
  for(bool first = true;; first = false) {
    {
      std::scoped_lock const lock{shared.mutex};
      if(!running) {
        return first ? fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the stream is not started") : fail(RFBENCH_ERROR_ABORTED, "stopped");
      }
      double const rate = settings.sample_rate_hz;
      double const elapsed = std::chrono::duration<double>(Clock::now() - segment_start).count();
      double const lag = std::min({cap.backlog_s, elapsed, 1.0}); // samples wait in the stream for backlog_s and never longer than the buffer
      std::uint64_t const produced = segment_sample + static_cast<std::uint64_t>(elapsed * rate);
      std::uint64_t const delivered_upto = segment_sample + static_cast<std::uint64_t>(std::max(0.0, elapsed - lag) * rate);
      std::uint64_t const kept = static_cast<std::uint64_t>(std::max(1.0, rate));
      block.flags = 0;
      if(produced - next_sample > kept) {
        next_sample = std::min(produced - kept, delivered_upto); // the reader is late: the oldest samples are lost
        block.flags = RFBENCH_RESULT_GAP;
      }
      std::uint64_t const capacity = rfbench::driver::buffer_capacity(block.samples, sizeof(std::complex<float>));
      if(std::uint64_t const count = std::min<std::uint64_t>(delivered_upto - next_sample, capacity); count > 0) {
        double const noise_mw = std::pow(10.0, (cap.noise_floor_dbm_at_1khz + cap.noise_figure_db) / 10.0) * rate / 1e3;
        double const noise_dbfs = 10.0 * std::log10(noise_mw) - settings.reference_level_dbm;
        std::normal_distribution<float> noise{0.0F, static_cast<float>(std::sqrt(std::pow(10.0, noise_dbfs / 10.0) / 2))};
        auto *const samples = rfbench::driver::buffer_channel<std::complex<float>>(block.samples, 0);
        for(std::uint64_t index = 0; index < count; ++index) {
          std::uint64_t const sample = next_sample + index;
          std::complex<float> value{noise(shared.random), noise(shared.random)};
          for(Tone const &tone : cap.tones) {
            double const offset_hz = tone.frequency_hz - settings.center_hz;
            if(std::abs(offset_hz) < rate / 2) { // a tone outside the sampled band is filtered out
              double const phase = 2.0 * std::numbers::pi * offset_hz * static_cast<double>(sample - segment_sample) / rate;
              value += std::polar(static_cast<float>(std::pow(10.0, (tone.level_dbm - settings.reference_level_dbm) / 20.0)),
                                  static_cast<float>(std::fmod(phase, 2.0 * std::numbers::pi)));
            }
          }
          samples[index] = value;
        }
        block.count = static_cast<std::uint32_t>(count);
        block.samples.channels = 1;
        block.first_sample = next_sample;
        block.settings_generation = shared.generation;
        block.full_scale = 1.0;
        block.level_accuracy_db = cap.accuracy_db;
        block.time = {.ns = now_ns() - static_cast<std::int64_t>(static_cast<double>(produced - next_sample) / rate * 1e9),
                      .fs = 0,
                      .source = RFBENCH_TIME_HOST};
        block.calibration = RFBENCH_CALIBRATION_INSTRUMENT;
        block.flags |= shared.delivered(cap);     // the scenario's own gap fault adds to a gap the late reader already saw
        fill_triggers(block, next_sample, count); // the scenario's trigger positions, if its IQ instance reports them
        next_sample += count;
        return {};
      }
    }
    if(shared.abort_seq != abort_seen) {
      return fail(RFBENCH_ERROR_ABORTED, "aborted");
    }
    if(Clock::now() >= deadline) {
      return fail(RFBENCH_ERROR_TIMEOUT, "no sample yet");
    }
    std::this_thread::sleep_for(std::min<Clock::duration>(read_slice, deadline - Clock::now()));
  }
}

// The waveform instance: the scenario's channels playing sines, one triggered record of segments taken at once. The sample of a
// channel at second t is amplitude * sin(2*pi*frequency_hz*t); the trigger compares the shown value, sample*scale + offset.
class ScnScope final : public InstanceBase {
public:
  ScnScope(Shared &shared, CapSpec const &cap) : shared{shared}, cap{cap} {
    settings.struct_size = sizeof(settings);
    settings.trigger.struct_size = sizeof(settings.trigger);
    settings.channel_count = static_cast<std::uint32_t>(cap.channels.size());
    settings.enabled_channels = (1ULL << cap.channels.size()) - 1U; // every input of the scenario takes part
    settings.sample_rate_hz = std::clamp(1e6, cap.sample_rate_hz.min, cap.sample_rate_hz.max);
    settings.record_samples = static_cast<std::uint64_t>(std::clamp(1000.0, cap.record_samples.min, cap.record_samples.max));
    settings.segments = 1;
    settings.format = RFBENCH_SAMPLES_F32;
    settings.trigger.slope = RFBENCH_SLOPE_RISING;
    settings.trigger.mode = RFBENCH_TRIGGER_MODE_AUTO;
    settings.trigger.level = std::clamp(cap.channels.front().offset + cap.channels.front().scale * cap.channels.front().amplitude / 2.0,
                                        cap.trigger_level.min, cap.trigger_level.max); // the default must sit inside the reported limits
    settings.trigger.holdoff_s = 0.0;
    settings.trigger.position = std::clamp(0.5, cap.position.min, cap.position.max);
    settings.fields = supported_fields;
    channels.reserve(cap.channels.size()); // the pointers below must survive the fills
    for(Channel const &channel : cap.channels) {
      channels.emplace_back();
      RfbenchWaveformChannel &stored = channels.back();
      stored.struct_size = sizeof(stored);
      stored.name = channel.name.c_str();
      stored.unit = channel.unit.c_str();
      stored.scale = channel.scale;
      stored.offset = channel.offset;
      pointers.push_back(&stored);
    }
    for(std::uint32_t input = 0; input < settings.channel_count; ++input) {
      inputs.push_back(input); // at first every position holds its own input
    }
    position_pointers = pointers;
    shared.scope = this;
  }

  Result limits(RfbenchWaveformLimits &limits) const;
  Result configure(RfbenchWaveformSettings const &requested, RfbenchWaveformSettings &applied);
  Result arm();
  Result acquire(std::int64_t timeout_ns, RfbenchWaveformBlock &block, RfbenchWaveformSettings &applied);

  /**
   * Applies what an autoset action asks for: the trigger sits on CH1's sine, the record centered on it.
   *
   * @return whether the trigger moved
   */
  [[nodiscard]] bool autoset();

  [[nodiscard]] RfbenchCapability ops() noexcept override { return {.self = this, .ops = &rfbench::driver::waveform_v1<ScnScope>}; }

private:
  static constexpr std::uint64_t supported_fields = RFBENCH_WAVEFORM_CHANNELS | RFBENCH_WAVEFORM_SAMPLE_RATE | RFBENCH_WAVEFORM_RECORD |
                                                    RFBENCH_WAVEFORM_FORMAT | RFBENCH_WAVEFORM_TRIGGER | RFBENCH_WAVEFORM_SEGMENTS;

  Shared &shared;
  CapSpec const &cap;
  RfbenchWaveformSettings settings{};           // every field set here or in the constructor
  std::vector<RfbenchWaveformChannel> channels; // the per-input state, pointed at by pointers
  std::vector<RfbenchWaveformChannel const *> pointers;
  std::vector<std::uint32_t> inputs;                             // the enabled input behind each position of a record, per settings.enabled_channels
  std::vector<RfbenchWaveformChannel const *> position_pointers; // pointers of the enabled inputs, in position order
  std::vector<RfbenchTimestamp> times;                           // the driver's segment times, valid until the next acquire
  std::vector<std::uint32_t> segment_flags;                      // the driver's per-segment flags, valid until the next acquire
  bool armed = true;                                             // a SINGLE that fired disarms until arm again

  /**
   * Copies the settings the instrument has.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchWaveformSettings &applied) const;

  /**
   * The value of one channel at a whole sample index.
   *
   * @param channel the channel's number
   * @param sample the sample index, seconds = sample / sample_rate
   *
   * @return the value in the channel's unit
   */
  [[nodiscard]] double value(std::size_t channel, std::int64_t sample) const;

  /**
   * Finds the first trigger crossing at or after the given sample index.
   *
   * @param from the first sample index to look at
   *
   * @return the trigger's sample index, nothing when no crossing came within ten records
   */
  [[nodiscard]] std::optional<std::int64_t> find_trigger(std::int64_t from) const;
};

void ScnScope::report(RfbenchWaveformSettings &applied) const {
  applied.fields = supported_fields;
  applied.channel_count = settings.channel_count;
  applied.enabled_channels = settings.enabled_channels;
  applied.sample_rate_hz = settings.sample_rate_hz;
  applied.record_samples = settings.record_samples;
  applied.segments = settings.segments;
  applied.format = settings.format;
  applied.channels = position_pointers.data(); // the enabled inputs, in position order
  applied.trigger = settings.trigger;
  applied.settings_generation = shared.generation;
}

Result ScnScope::limits(RfbenchWaveformLimits &limits) const {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  limits.channels = static_cast<std::uint32_t>(cap.channels.size());
  limits.fields = supported_fields;
  limits.formats = 1U << RFBENCH_SAMPLES_F32;
  limits.slopes = 1U << RFBENCH_SLOPE_RISING | 1U << RFBENCH_SLOPE_FALLING | 1U << RFBENCH_SLOPE_EITHER;
  limits.trigger_modes = 1U << RFBENCH_TRIGGER_MODE_AUTO | 1U << RFBENCH_TRIGGER_MODE_NORMAL | 1U << RFBENCH_TRIGGER_MODE_SINGLE;
  limits.trigger_sources = 1U << RFBENCH_TRIGGER_SOURCE_CHANNEL;
  limits.sample_rate_hz = cap.sample_rate_hz;
  limits.record_samples = cap.record_samples;
  limits.segments = cap.segments;
  limits.trigger_level = cap.trigger_level;
  limits.position = cap.position;
  limits.holdoff_s = cap.holdoff_s;
  return {};
}

Result ScnScope::configure(RfbenchWaveformSettings const &requested, RfbenchWaveformSettings &applied) {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  report(applied);
  if(std::uint64_t const unknown = requested.fields & ~supported_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the scenario scope does not have this setting", unknown & -unknown);
  }
  auto has = [&](RfbenchWaveformField field) { return (requested.fields & field) != 0; };
  RfbenchWaveformSettings next = settings;
  if(has(RFBENCH_WAVEFORM_CHANNELS)) {
    if(requested.channels == nullptr) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the channels request names no channels", RFBENCH_WAVEFORM_CHANNELS);
    }
    if(requested.channel_count == 0 || requested.channel_count > static_cast<std::uint32_t>(cap.channels.size())) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the channel count is not one to the instance's channels", RFBENCH_WAVEFORM_CHANNELS);
    }
    // the mask picks the inputs; 0 means the first channel_count of them, and the count must agree with the mask
    std::uint64_t const mask = requested.enabled_channels != 0 ? requested.enabled_channels : (1ULL << requested.channel_count) - 1U;
    if(mask >> cap.channels.size() != 0) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the enabled channels name inputs the instance does not have", RFBENCH_WAVEFORM_CHANNELS);
    }
    if(static_cast<std::uint32_t>(std::popcount(mask)) != requested.channel_count) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the channel count is not the number of enabled channels", RFBENCH_WAVEFORM_CHANNELS);
    }
    std::uint32_t const source_after = has(RFBENCH_WAVEFORM_TRIGGER) ? requested.trigger.source_index : settings.trigger.source_index;
    if(source_after >= requested.channel_count) { // shrinking below the trigger's source would leave the applied trigger illegal
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the trigger source would not be a channel of the record", RFBENCH_WAVEFORM_CHANNELS);
    }
    next.channel_count = requested.channel_count;
    next.enabled_channels = mask;
    for(std::uint32_t position = 0; position < requested.channel_count; ++position) {
      if(requested.channels[position] == nullptr) {
        continue; // the driver leaves what the request left out
      }
      RfbenchWaveformChannel const wanted = rfbench::driver::import_struct(*requested.channels[position]);
      if(!std::isfinite(wanted.scale) || !std::isfinite(wanted.offset)) {
        return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the channel scale and offset must be finite", RFBENCH_WAVEFORM_CHANNELS);
      }
    }
  }
  if(has(RFBENCH_WAVEFORM_SAMPLE_RATE)) {
    next.sample_rate_hz = requested.sample_rate_hz;
    if(!(cap.sample_rate_hz.min <= next.sample_rate_hz && next.sample_rate_hz <= cap.sample_rate_hz.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the sample rate is out of range", RFBENCH_WAVEFORM_SAMPLE_RATE);
    }
  }
  if(has(RFBENCH_WAVEFORM_RECORD)) {
    next.record_samples = requested.record_samples;
    if(!(cap.record_samples.min <= static_cast<double>(next.record_samples) && static_cast<double>(next.record_samples) <= cap.record_samples.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the record length is out of range", RFBENCH_WAVEFORM_RECORD);
    }
  }
  if(has(RFBENCH_WAVEFORM_SEGMENTS)) {
    next.segments = requested.segments;
    if(!(cap.segments.min <= static_cast<double>(next.segments) && static_cast<double>(next.segments) <= cap.segments.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the segment count is out of range", RFBENCH_WAVEFORM_SEGMENTS);
    }
  }
  if(has(RFBENCH_WAVEFORM_FORMAT) && requested.format != RFBENCH_SAMPLES_F32) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the format is F32", RFBENCH_WAVEFORM_FORMAT);
  }
  if(has(RFBENCH_WAVEFORM_TRIGGER)) {
    RfbenchTrigger const trigger = requested.trigger;
    if(trigger.source != RFBENCH_TRIGGER_SOURCE_CHANNEL) {
      return fail(RFBENCH_ERROR_UNSUPPORTED, "the scenario scope triggers on a channel only", RFBENCH_WAVEFORM_TRIGGER);
    }
    if(trigger.type != RFBENCH_TRIGGER_TYPE_EDGE) {
      return fail(RFBENCH_ERROR_UNSUPPORTED, "the scenario scope triggers on an edge", RFBENCH_WAVEFORM_TRIGGER);
    }
    if(trigger.source_index >= next.channel_count) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the trigger source is not a channel of this instance", RFBENCH_WAVEFORM_TRIGGER);
    }
    if(trigger.slope > RFBENCH_SLOPE_EITHER) {
      return fail(RFBENCH_ERROR_UNSUPPORTED, "the slope is rising, falling or either", RFBENCH_WAVEFORM_TRIGGER);
    }
    if(trigger.mode > RFBENCH_TRIGGER_MODE_SINGLE) {
      return fail(RFBENCH_ERROR_UNSUPPORTED, "the trigger mode is auto, normal or single", RFBENCH_WAVEFORM_TRIGGER);
    }
    // the comparisons are written so that NaN fails them, and a NaN level or holdoff asks for none
    if(!(std::isnan(trigger.level) || (cap.trigger_level.min <= trigger.level && trigger.level <= cap.trigger_level.max))) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the trigger level is out of range", RFBENCH_WAVEFORM_TRIGGER);
    }
    if(!(std::isnan(trigger.holdoff_s) || (cap.holdoff_s.min <= trigger.holdoff_s && trigger.holdoff_s <= cap.holdoff_s.max))) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the holdoff is out of range", RFBENCH_WAVEFORM_TRIGGER);
    }
    if(!(cap.position.min <= trigger.position && trigger.position <= cap.position.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the trigger position is out of range", RFBENCH_WAVEFORM_TRIGGER);
    }
    next.trigger = trigger;
  }
  bool changed = std::memcmp(&next, &settings, sizeof(next)) != 0;
  if(has(RFBENCH_WAVEFORM_CHANNELS)) { // every check passed: apply the validated channel values to the enabled inputs, in position order
    inputs.clear();
    position_pointers.clear();
    for(std::uint32_t input = 0; input < static_cast<std::uint32_t>(cap.channels.size()); ++input) {
      if((next.enabled_channels & (1ULL << input)) != 0) {
        inputs.push_back(input);
        position_pointers.push_back(pointers[input]);
      }
    }
    for(std::uint32_t position = 0; position < requested.channel_count; ++position) {
      if(requested.channels[position] == nullptr) {
        continue;
      }
      RfbenchWaveformChannel const wanted = rfbench::driver::import_struct(*requested.channels[position]);
      RfbenchWaveformChannel &stored = channels[inputs[position]];
      changed = changed || wanted.scale != stored.scale || wanted.offset != stored.offset;
      stored.scale = wanted.scale;
      stored.offset = wanted.offset;
    }
  }
  if(changed) {
    settings = next;
    ++shared.generation; // a change of the trigger restarts the arming
    armed = true;
  }
  report(applied);
  return {};
}

bool ScnScope::autoset() {
  std::size_t const input = inputs[settings.trigger.source_index]; // the trigger sits on its own source, which need not be the first input
  RfbenchTrigger const wanted = {.struct_size = sizeof(settings.trigger),
                                 .source = RFBENCH_TRIGGER_SOURCE_CHANNEL,
                                 .type = RFBENCH_TRIGGER_TYPE_EDGE,
                                 .source_index = settings.trigger.source_index,
                                 .slope = settings.trigger.slope,
                                 .mode = RFBENCH_TRIGGER_MODE_AUTO,
                                 .time = {},
                                 .level = std::clamp(channels[input].offset + channels[input].scale * cap.channels[input].amplitude / 2.0,
                                                     cap.trigger_level.min, cap.trigger_level.max),
                                 .position = std::clamp(0.5, cap.position.min, cap.position.max),
                                 .holdoff_s = settings.trigger.holdoff_s,
                                 .period_s = 0.0};
  bool const changed = std::memcmp(&wanted, &settings.trigger, sizeof(wanted)) != 0;
  settings.trigger = wanted;
  armed = true;
  return changed;
}

Result ScnScope::arm() {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  armed = true;
  return {};
}

double ScnScope::value(std::size_t position, std::int64_t sample) const {
  Channel const &spec = cap.channels[inputs[position]]; // the raw sample: what the buffer carries and the scale and offset turn into a value
  double const t = static_cast<double>(sample) / settings.sample_rate_hz;
  return spec.frequency_hz > 0.0 ? spec.amplitude * std::sin(2.0 * std::numbers::pi * spec.frequency_hz * t) : 0.0;
}

std::optional<std::int64_t> ScnScope::find_trigger(std::int64_t from) const {
  double const level = settings.trigger.level;
  if(std::isnan(level)) {
    return std::nullopt; // a trigger armed by an action alone never crosses a level
  }
  auto shown = [&](std::int64_t sample) {
    RfbenchWaveformChannel const &source = channels[inputs[settings.trigger.source_index]]; // the trigger reads the position's input, scaled
    return value(settings.trigger.source_index, sample) * source.scale + source.offset;
  };
  std::int64_t const below = std::max<std::int64_t>(from, 1);
  std::int64_t const until = below + std::max<std::int64_t>(4 * static_cast<std::int64_t>(settings.record_samples), 10000);
  for(std::int64_t sample = below; sample < until; ++sample) {
    double const previous = shown(sample - 1) - level;
    double const current = shown(sample) - level;
    bool const crossed = settings.trigger.slope == RFBENCH_SLOPE_RISING    ? previous < 0.0 && current >= 0.0
                         : settings.trigger.slope == RFBENCH_SLOPE_FALLING ? previous >= 0.0 && current < 0.0
                                                                           : (previous < 0.0) != (current < 0.0);
    if(crossed) {
      return sample;
    }
  }
  return std::nullopt;
}

Result ScnScope::acquire(std::int64_t timeout_ns, RfbenchWaveformBlock &block, RfbenchWaveformSettings &applied) {
  shared.hang_data(); // a hang fault parks here, ignoring abort, until the test releases it
  shared.wait(cap);   // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(true); !checked.has_value()) {
    return checked;
  }
  report(applied);
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  if(settings.trigger.mode == RFBENCH_TRIGGER_MODE_SINGLE && !armed) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the single trigger is not armed");
  }
  bool const forced = shared.force_next; // a force_trigger action takes the first segment of the next record without a crossing
  shared.force_next = false;
  std::int64_t const record = static_cast<std::int64_t>(settings.record_samples);
  std::int64_t const holdoff_samples =
      std::isnan(settings.trigger.holdoff_s) ? 0 : static_cast<std::int64_t>(settings.trigger.holdoff_s * settings.sample_rate_hz);
  std::int64_t const channel_samples = static_cast<std::int64_t>(rfbench::driver::buffer_capacity(block.data, sizeof(float)));
  std::int64_t const room = block.segment_stride_bytes == 0 ? channel_samples : static_cast<std::int64_t>(block.segment_stride_bytes / sizeof(float));
  std::int64_t const needed = static_cast<std::int64_t>(block.data.channel_stride_bytes) * (settings.channel_count - 1) +
                              static_cast<std::int64_t>(block.segment_stride_bytes) * (settings.segments - 1) +
                              record * static_cast<std::int64_t>(sizeof(float)); // the last byte the write loop will touch
  if(room < record || needed > static_cast<std::int64_t>(block.data.capacity_bytes)) {
    return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, "the record needs " + std::to_string(record) + " samples per channel and segment");
  }
  std::vector<std::int64_t> triggers;
  segment_flags.clear();
  std::int64_t search_from = 0;
  for(std::uint32_t segment = 0; segment < settings.segments; ++segment) {
    std::optional<std::int64_t> trigger;
    bool untriggered = false;
    if(segment == 0 && forced) {
      trigger = search_from;
      untriggered = true; // a forced segment has no crossing behind it
    } else {
      trigger = find_trigger(search_from);
      if(!trigger.has_value() && settings.trigger.mode == RFBENCH_TRIGGER_MODE_AUTO) {
        trigger = search_from; // AUTO takes the record at the holdoff even without a crossing
        untriggered = true;
      }
    }
    if(!trigger.has_value()) {
      return fail(RFBENCH_ERROR_TIMEOUT, "the trigger did not come");
    }
    triggers.push_back(*trigger);
    segment_flags.push_back(untriggered ? RFBENCH_RESULT_NOT_TRIGGERED : 0U);
    search_from = *trigger + holdoff_samples + 1;
  }
  std::int64_t const pre = static_cast<std::int64_t>(settings.trigger.position * static_cast<double>(record));
  times.clear();
  for(std::uint32_t segment = 0; segment < settings.segments; ++segment) {
    times.push_back({.ns = now_ns() + static_cast<std::int64_t>(static_cast<double>(triggers[segment]) / settings.sample_rate_hz * 1e9),
                     .fs = 0,
                     .source = RFBENCH_TIME_HOST});
    auto *const channel_base = static_cast<std::byte *>(block.data.data);
    for(std::uint32_t position = 0; position < settings.channel_count; ++position) {
      auto *const destination =
          reinterpret_cast<float *>(channel_base + block.data.channel_stride_bytes * position + block.segment_stride_bytes * segment);
      std::int64_t const start = triggers[segment] - pre; // the record starts position×record before its trigger
      for(std::int64_t sample = 0; sample < record; ++sample) {
        destination[sample] = static_cast<float>(value(position, start + sample));
      }
    }
  }
  block.samples = static_cast<std::uint64_t>(record);
  block.channels = settings.channel_count;
  block.segments = settings.segments;
  block.channel_info = position_pointers.data();
  block.channel_of_position = inputs.data(); // where each position of the record came from
  block.segment_times = times.data();
  block.segment_flags = segment_flags.data();
  block.x_origin_s = -static_cast<double>(pre) / settings.sample_rate_hz;
  block.x_increment_s = 1.0 / settings.sample_rate_hz;
  block.flags = shared.delivered(cap);
  block.settings_generation = shared.generation;
  if(settings.trigger.mode == RFBENCH_TRIGGER_MODE_SINGLE) {
    armed = false;
  }
  return {};
}

// The power sensor instance: one reading of the scenario's level, corrected by the cal factor of the set frequency, minus what a
// zero action stored, averaged over the set number of noisy draws, in dBm or watts.
class ScnSensor final : public InstanceBase {
public:
  ScnSensor(Shared &shared, CapSpec const &cap) : shared{shared}, cap{cap} {
    settings.struct_size = sizeof(settings);
    settings.frequency_hz = (cap.frequency_hz.min + cap.frequency_hz.max) / 2.0;
    settings.unit = RFBENCH_UNIT_DBM;
    settings.averaging_count = 1;
    settings.fields = RFBENCH_POWER_FREQUENCY | RFBENCH_POWER_AVERAGING | RFBENCH_POWER_UNIT;
    shared.sensor_frequency_hz = settings.frequency_hz;
    shared.power_cap = &cap;
  }

  Result limits(RfbenchPowerSensorLimits &limits) const;
  Result configure(RfbenchPowerSensorSettings const &requested, RfbenchPowerSensorSettings &applied);
  Result read(std::int64_t timeout_ns, RfbenchPowerReading &reading, RfbenchPowerSensorSettings &applied);

  [[nodiscard]] RfbenchCapability ops() noexcept override { return {.self = this, .ops = &rfbench::driver::power_sensor_v1<ScnSensor>}; }

private:
  Shared &shared;
  CapSpec const &cap;
  RfbenchPowerSensorSettings settings{}; // every field set here or in the constructor

  /**
   * Copies the settings the instrument has.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchPowerSensorSettings &applied) const;

  /**
   * The level the sensor would read at a frequency before the zero.
   *
   * @param frequency_hz the frequency
   * @param random the generator of the instrument
   *
   * @return the level in dBm
   */
  [[nodiscard]] double raw_dbm(double frequency_hz, std::mt19937_64 &random) const;
};

void ScnSensor::report(RfbenchPowerSensorSettings &applied) const {
  applied.fields = RFBENCH_POWER_FREQUENCY | RFBENCH_POWER_AVERAGING | RFBENCH_POWER_UNIT;
  applied.frequency_hz = settings.frequency_hz;
  applied.unit = settings.unit;
  applied.averaging_count = settings.averaging_count;
  applied.zero_offset_db = shared.zero_offset_db;
  applied.settings_generation = shared.generation;
}

Result ScnSensor::limits(RfbenchPowerSensorLimits &limits) const {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  limits.fields = RFBENCH_POWER_FREQUENCY | RFBENCH_POWER_AVERAGING | RFBENCH_POWER_UNIT;
  limits.frequency_hz = cap.frequency_hz;
  limits.level_dbm = cap.level_dbm;
  limits.averaging_count = cap.averaging_count;
  limits.calibration_uncertainty_db = cap.accuracy_db;
  return {};
}

Result ScnSensor::configure(RfbenchPowerSensorSettings const &requested, RfbenchPowerSensorSettings &applied) {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  report(applied);
  if(std::uint64_t const unknown = requested.fields & ~(RFBENCH_POWER_FREQUENCY | RFBENCH_POWER_AVERAGING | RFBENCH_POWER_UNIT); unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the scenario sensor does not have this setting", unknown & -unknown);
  }
  RfbenchPowerSensorSettings next = settings;
  if((requested.fields & RFBENCH_POWER_FREQUENCY) != 0) {
    next.frequency_hz = requested.frequency_hz;
    // the comparisons are written so that NaN fails them
    if(!(cap.frequency_hz.min <= next.frequency_hz && next.frequency_hz <= cap.frequency_hz.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the frequency is out of range", RFBENCH_POWER_FREQUENCY);
    }
  }
  if((requested.fields & RFBENCH_POWER_AVERAGING) != 0) {
    next.averaging_count = requested.averaging_count;
    if(!(cap.averaging_count.min <= static_cast<double>(next.averaging_count) &&
         static_cast<double>(next.averaging_count) <= cap.averaging_count.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the averaging count is out of range", RFBENCH_POWER_AVERAGING);
    }
  }
  if((requested.fields & RFBENCH_POWER_UNIT) != 0) {
    if(requested.unit != RFBENCH_UNIT_DBM && requested.unit != RFBENCH_UNIT_W) {
      return fail(RFBENCH_ERROR_UNSUPPORTED, "the unit is dBm or W", RFBENCH_POWER_UNIT);
    }
    next.unit = requested.unit;
  }
  if(std::memcmp(&next, &settings, sizeof(next)) != 0) {
    settings = next;
    shared.sensor_frequency_hz = next.frequency_hz;
    ++shared.generation;
  }
  report(applied);
  return {};
}

double ScnSensor::raw_dbm(double frequency_hz, std::mt19937_64 &random) const {
  std::normal_distribution<double> noise{0.0, 0.05}; // the sensor's own noise, averaged down by the averaging count
  double sum = 0.0;
  for(std::uint32_t draw = 0; draw < settings.averaging_count; ++draw) {
    sum += noise(random);
  }
  return cap.reading_dbm + cap.cal_factor_db_per_ghz * frequency_hz / 1e9 + sum / settings.averaging_count;
}

Result ScnSensor::read(std::int64_t timeout_ns, RfbenchPowerReading &reading, RfbenchPowerSensorSettings &applied) {
  shared.hang_data(); // a hang fault parks here, ignoring abort, until the test releases it
  shared.wait(cap);   // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(true); !checked.has_value()) {
    return checked;
  }
  report(applied);
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  double const raw = raw_dbm(settings.frequency_hz, shared.random);
  shared.sensor_raw_dbm = raw;
  shared.sensor_read_once = true;
  double const value_dbm = raw - shared.zero_offset_db;
  reading.flags = 0;
  std::ignore = shared.delivered(cap); // a scalar reading counts for disconnect_blocks but carries no gap
  reading.value = settings.unit == RFBENCH_UNIT_W ? std::pow(10.0, value_dbm / 10.0) / 1000.0 : value_dbm;
  reading.unit = settings.unit;
  reading.time = {.ns = now_ns(), .fs = 0, .source = RFBENCH_TIME_HOST};
  reading.accuracy_db = cap.accuracy_db;
  reading.calibration = RFBENCH_CALIBRATION_INSTRUMENT;
  reading.settings_generation = shared.generation;
  return {};
}

// The s-parameters instance: a two-port DUT whose S21 and S12 are an attenuator of loss_db with a linear phase of dut_delay_s and whose
// S11 and S22 are a real reflection of return_loss_db. The stimulus level is stored with applied_level_offset_db added — the fault that
// tests the engine's output safety — and it stays across outputs_off, as a device's level does when it enters the VNA mode again.
class ScnVna final : public InstanceBase {
public:
  static constexpr std::uint32_t all_parameters =
      RFBENCH_S_PARAMETER(1, 1) | RFBENCH_S_PARAMETER(2, 1) | RFBENCH_S_PARAMETER(1, 2) | RFBENCH_S_PARAMETER(2, 2);
  static constexpr std::uint64_t all_fields = RFBENCH_S_PARAMETERS_FREQUENCY | RFBENCH_S_PARAMETERS_POINTS | RFBENCH_S_PARAMETERS_IF_BANDWIDTH |
                                              RFBENCH_S_PARAMETERS_STIMULUS_LEVEL | RFBENCH_S_PARAMETERS_PARAMETERS | RFBENCH_S_PARAMETERS_AVERAGING;

  ScnVna(Shared &shared, CapSpec const &cap) : shared{shared}, cap{cap} {
    settings.struct_size = sizeof(settings);
    settings.points = static_cast<std::uint32_t>(std::clamp(201.0, cap.points.min, cap.points.max));
    settings.fields = all_fields;
    settings.start_hz = cap.frequency_hz.min;
    settings.stop_hz = cap.frequency_hz.max;
    settings.if_bandwidth_hz = std::clamp(1e3, cap.if_bandwidth_hz.min, cap.if_bandwidth_hz.max);
    settings.stimulus_level_dbm = std::clamp(-20.0, cap.level_dbm.min, cap.level_dbm.max);
    settings.parameters = all_parameters;
    settings.average_count = 1;
  }

  Result limits(RfbenchSParametersLimits &limits) const;
  Result configure(RfbenchSParametersSettings const &requested, RfbenchSParametersSettings &applied);
  Result acquire(std::int64_t timeout_ns, RfbenchSParametersSweep &sweep, RfbenchSParametersSettings &applied);

  [[nodiscard]] RfbenchCapability ops() noexcept override { return {.self = this, .ops = &rfbench::driver::s_parameters_v1<ScnVna>}; }

private:
  Shared &shared;
  CapSpec const &cap;
  RfbenchSParametersSettings settings{}; // every field set here or in the constructor

  /**
   * Copies the settings the instrument has.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSParametersSettings &applied) const {
    applied = settings;
    applied.settings_generation = shared.generation;
  }
};

Result ScnVna::limits(RfbenchSParametersLimits &limits) const {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  limits.ports = 2;
  limits.fields = all_fields;
  limits.parameters = all_parameters;
  limits.frequency_hz = cap.frequency_hz;
  limits.points = cap.points;
  limits.if_bandwidth_hz = cap.if_bandwidth_hz;
  limits.stimulus_level_dbm = cap.level_dbm;
  limits.average_count = cap.averaging_count;
  limits.reference_impedance_ohm = 50.0;
  return {};
}

Result ScnVna::configure(RfbenchSParametersSettings const &requested, RfbenchSParametersSettings &applied) {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  report(applied);
  if(std::uint64_t const unknown = requested.fields & ~all_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the scenario VNA does not have this setting", unknown & -unknown);
  }
  RfbenchSParametersSettings next = settings;
  // the comparisons are written so that NaN fails them
  if((requested.fields & RFBENCH_S_PARAMETERS_FREQUENCY) != 0) {
    next.start_hz = requested.start_hz;
    next.stop_hz = requested.stop_hz;
    if(!(cap.frequency_hz.min <= next.start_hz && next.start_hz < next.stop_hz && next.stop_hz <= cap.frequency_hz.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the frequency range is empty or out of range", RFBENCH_S_PARAMETERS_FREQUENCY);
    }
  }
  if((requested.fields & RFBENCH_S_PARAMETERS_POINTS) != 0) {
    next.points = requested.points;
    if(!(cap.points.min <= static_cast<double>(next.points) && static_cast<double>(next.points) <= cap.points.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the number of points is out of range", RFBENCH_S_PARAMETERS_POINTS);
    }
  }
  if((requested.fields & RFBENCH_S_PARAMETERS_IF_BANDWIDTH) != 0) {
    next.if_bandwidth_hz = requested.if_bandwidth_hz;
    if(!(cap.if_bandwidth_hz.min <= next.if_bandwidth_hz && next.if_bandwidth_hz <= cap.if_bandwidth_hz.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the IF bandwidth is out of range", RFBENCH_S_PARAMETERS_IF_BANDWIDTH);
    }
  }
  if((requested.fields & RFBENCH_S_PARAMETERS_STIMULUS_LEVEL) != 0) {
    if(!(cap.level_dbm.min <= requested.stimulus_level_dbm && requested.stimulus_level_dbm <= cap.level_dbm.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the stimulus level is out of range", RFBENCH_S_PARAMETERS_STIMULUS_LEVEL);
    }
    next.stimulus_level_dbm = requested.stimulus_level_dbm + cap.applied_level_offset_db; // the fault: it applies above the ask
  }
  if((requested.fields & RFBENCH_S_PARAMETERS_PARAMETERS) != 0) {
    next.parameters = requested.parameters;
    if(next.parameters == 0 || (next.parameters & ~all_parameters) != 0) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the parameters are none or not among S11, S21, S12 and S22", RFBENCH_S_PARAMETERS_PARAMETERS);
    }
  }
  if((requested.fields & RFBENCH_S_PARAMETERS_AVERAGING) != 0) {
    next.average_count = requested.average_count;
    if(!(cap.averaging_count.min <= static_cast<double>(next.average_count) && static_cast<double>(next.average_count) <= cap.averaging_count.max)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the average count is out of range", RFBENCH_S_PARAMETERS_AVERAGING);
    }
  }
  if(std::memcmp(&next, &settings, sizeof(next)) != 0) {
    settings = next;
    ++shared.generation;
  }
  report(applied);
  return {};
}

Result ScnVna::acquire(std::int64_t timeout_ns, RfbenchSParametersSweep &sweep, RfbenchSParametersSettings &applied) {
  shared.hang_data(); // a hang fault parks here, ignoring abort, until the test releases it
  shared.wait(cap);   // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(true); !checked.has_value()) {
    return checked;
  }
  report(applied);
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  std::uint32_t const channels = static_cast<std::uint32_t>(std::popcount(settings.parameters));
  std::uint64_t const stride = static_cast<std::uint64_t>(settings.points) * sizeof(std::complex<float>);
  if(sweep.data.capacity_bytes < stride * channels) {
    sweep.points = settings.points; // the points the sweep needs
    return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, "the sweep needs " + std::to_string(stride * channels) + " bytes");
  }
  sweep.start = {.ns = now_ns(), .fs = 0, .source = RFBENCH_TIME_HOST};
  double const step = (settings.stop_hz - settings.start_hz) / (settings.points - 1U);
  double const transmission = std::pow(10.0, -cap.loss_db / 20.0);
  double const reflection = std::pow(10.0, -cap.return_loss_db / 20.0);
  auto *const base = static_cast<std::byte *>(sweep.data.data);
  std::uint32_t channel = 0;
  for(std::uint32_t bit = 0; bit < 32; ++bit) {
    if((settings.parameters & (1U << bit)) == 0) {
      continue;
    }
    bool const is_reflection = (1U << bit) == RFBENCH_S_PARAMETER(1, 1) || (1U << bit) == RFBENCH_S_PARAMETER(2, 2);
    auto *const values = reinterpret_cast<std::complex<float> *>(base + channel * (channels == 1 ? 0 : stride));
    for(std::uint32_t point = 0; point < settings.points; ++point) {
      double const frequency_hz = settings.start_hz + step * point;
      values[point] = is_reflection ? std::complex<float>{static_cast<float>(reflection), 0.0F}
                                    : std::complex<float>{std::polar(static_cast<float>(transmission),
                                                                     static_cast<float>(-2.0 * std::numbers::pi * frequency_hz * cap.dut_delay_s))};
    }
    ++channel;
  }
  sweep.points = settings.points;
  sweep.parameters = settings.parameters;
  sweep.flags = shared.delivered(cap);
  sweep.data.channels = channels;
  sweep.start_hz = settings.start_hz;
  sweep.stop_hz = settings.stop_hz;
  sweep.reference_impedance_ohm = 50.0;
  sweep.end = {.ns = now_ns(), .fs = 0, .source = RFBENCH_TIME_HOST};
  sweep.calibration = RFBENCH_CALIBRATION_INSTRUMENT;
  sweep.settings_generation = shared.generation;
  return {};
}

// The signal source instance: a stored frequency and level and an output switch that puts nothing anywhere. With
// applied_level_offset_db it applies a level above what it was asked for — the fault that tests the engine's output safety.
class ScnSource final : public InstanceBase {
public:
  ScnSource(Shared &shared, CapSpec const &cap) : shared{shared}, cap{cap} {
    settings.struct_size = sizeof(settings);
    settings.frequency_hz = std::clamp(1e9, cap.frequency_hz.min, cap.frequency_hz.max);
    settings.level_dbm = std::clamp(-40.0, cap.level_dbm.min, cap.level_dbm.max);
    settings.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  }

  Result limits(RfbenchSignalSourceLimits &limits) const;
  Result configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied);

  [[nodiscard]] RfbenchCapability ops() noexcept override { return {.self = this, .ops = &rfbench::driver::signal_source_v1<ScnSource>}; }

  void switch_output_off() noexcept override { output_on = false; }

private:
  Shared &shared;
  CapSpec const &cap;
  RfbenchSignalSourceSettings settings{}; // every field set here or in the constructor
  bool output_on = false;

  /**
   * Copies the settings the instrument has.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSignalSourceSettings &applied) const;
};

void ScnSource::report(RfbenchSignalSourceSettings &applied) const {
  applied.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  applied.frequency_hz = settings.frequency_hz;
  applied.level_dbm = settings.level_dbm;
  applied.output_on = output_on;
  applied.settings_generation = shared.generation;
}

Result ScnSource::limits(RfbenchSignalSourceLimits &limits) const {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  limits.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
  limits.frequency_hz = cap.frequency_hz;
  limits.level_dbm = cap.level_dbm;
  return {};
}

Result ScnSource::configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied) {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  report(applied);
  if(std::uint64_t const unknown = requested.fields & ~settings.fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the scenario source does not have this setting", unknown & -unknown);
  }
  // the comparisons are written so that NaN fails them
  if((requested.fields & RFBENCH_SOURCE_FREQUENCY) != 0 &&
     !(cap.frequency_hz.min <= requested.frequency_hz && requested.frequency_hz <= cap.frequency_hz.max)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the frequency is out of range", RFBENCH_SOURCE_FREQUENCY);
  }
  if((requested.fields & RFBENCH_SOURCE_LEVEL) != 0 && !(cap.level_dbm.min <= requested.level_dbm && requested.level_dbm <= cap.level_dbm.max)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the level is out of range", RFBENCH_SOURCE_LEVEL);
  }
  RfbenchSignalSourceSettings next = settings;
  bool on = output_on;
  if((requested.fields & RFBENCH_SOURCE_FREQUENCY) != 0) {
    next.frequency_hz = requested.frequency_hz;
  }
  if((requested.fields & RFBENCH_SOURCE_LEVEL) != 0) {
    next.level_dbm = requested.level_dbm + cap.applied_level_offset_db; // the fault: it applies above the ask
  }
  if((requested.fields & RFBENCH_SOURCE_OUTPUT) != 0) {
    on = requested.output_on;
  }
  if(std::memcmp(&next, &settings, sizeof(next)) != 0 || on != output_on) {
    settings = next;
    output_on = on;
    ++shared.generation;
  }
  report(applied);
  return {};
}

// The device_settings instance: the scenario's settings, and its actions described among them with type RFBENCH_VALUE_ACTION.
// The actions this simulator gives meaning to are zero (subtract the sensor's current reading), autoset (aim the scope's trigger
// at CH1) and force_trigger (take the next record without a crossing).
class ScnSettings final : public InstanceBase {
public:
  ScnSettings(Shared &shared, CapSpec const &cap) : shared{shared}, cap{cap} {
    values.reserve(cap.settings.size());
    texts.resize(cap.settings.size());
    choice_lists.resize(cap.settings.size());
    for(std::size_t index = 0; index < cap.settings.size(); ++index) {
      Setting const &spec = cap.settings[index];
      RfbenchValue value = rfbench::driver::bool_value(false);
      value.type = spec.type;
      switch(spec.type) {
      case RFBENCH_VALUE_BOOL:
        value.boolean = spec.boolean;
        break;
      case RFBENCH_VALUE_INTEGER:
        value.integer = spec.integer;
        break;
      case RFBENCH_VALUE_NUMBER:
        value.number = spec.number;
        break;
      case RFBENCH_VALUE_CHOICE:
      case RFBENCH_VALUE_TEXT:
        texts[index] = spec.text;
        value.text = texts[index].c_str();
        break;
      case RFBENCH_VALUE_UNKNOWN:
      case RFBENCH_VALUE_ACTION:
        break;
      }
      values.push_back(value);
      for(std::string const &choice : spec.choices) {
        choice_lists[index].push_back(choice.c_str());
      }
      choice_lists[index].push_back(nullptr);
    }
  }

  std::uint32_t describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) const;
  Result get(std::string_view name, RfbenchValue &value) const;
  Result set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied);
  Result run(std::string_view name);

  [[nodiscard]] RfbenchCapability ops() noexcept override { return {.self = this, .ops = &rfbench::driver::device_settings_v1<ScnSettings>}; }

  void switch_output_off() noexcept override;

private:
  Shared &shared;
  CapSpec const &cap;
  std::vector<RfbenchValue> values;                    // the setting values; get() refreshes their texts from texts
  std::vector<std::string> texts;                      // the choice and text values, storage for the returned pointers
  std::vector<std::vector<char const *>> choice_lists; // one nullptr-terminated list per setting, empty for the others
};

std::uint32_t ScnSettings::describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) const {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return UINT32_MAX; // the ABI's "cannot describe": a gone or faulting instrument offers no list
  }
  std::uint32_t const count = static_cast<std::uint32_t>(cap.settings.size() + cap.actions.size());
  if(descriptor == nullptr || index >= count) {
    return count;
  }
  if(index < cap.settings.size()) {
    Setting const &spec = cap.settings[index];
    descriptor->type = spec.type;
    descriptor->name = spec.name.c_str();
    descriptor->label = spec.label.c_str();
    descriptor->help = spec.help.c_str();
    descriptor->unit = spec.unit.c_str();
    descriptor->range = spec.range;
    descriptor->choices = spec.choices.empty() ? nullptr : choice_lists[index].data();
    descriptor->flags = spec.flags;
  } else {
    Action const &action = cap.actions[index - cap.settings.size()];
    descriptor->type = RFBENCH_VALUE_ACTION;
    descriptor->name = action.name.c_str();
    descriptor->label = action.label.c_str();
    descriptor->help = action.help.c_str();
    descriptor->unit = "";
    descriptor->range = {.min = nan, .max = nan};
    descriptor->choices = nullptr;
    descriptor->flags = 0;
  }
  return count;
}

Result ScnSettings::get(std::string_view name, RfbenchValue &value) const {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  for(std::size_t index = 0; index < cap.settings.size(); ++index) {
    if(cap.settings[index].name == name) {
      value = values[index];
      if(value.type == RFBENCH_VALUE_CHOICE || value.type == RFBENCH_VALUE_TEXT) {
        value.text = texts[index].c_str();
      }
      return {};
    }
  }
  for(Action const &action : cap.actions) {
    if(action.name == name) {
      return fail(RFBENCH_ERROR_UNSUPPORTED, "an action has no value to read: run it");
    }
  }
  return fail(RFBENCH_ERROR_UNSUPPORTED, "the simulated instrument has no setting " + std::string{name});
}

Result ScnSettings::set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied) {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  for(std::size_t index = 0; index < cap.settings.size(); ++index) {
    Setting const &spec = cap.settings[index];
    if(spec.name != name) {
      continue;
    }
    applied = values[index];
    if((spec.flags & RFBENCH_SETTING_READ_ONLY) != 0) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " is read-only");
    }
    if(requested.type != spec.type) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " has another type");
    }
    bool changed = false;
    switch(spec.type) {
    case RFBENCH_VALUE_BOOL:
      changed = requested.boolean != values[index].boolean;
      values[index].boolean = requested.boolean;
      break;
    case RFBENCH_VALUE_INTEGER: { // a NaN range means the setting has none and takes any number
      bool const inside = !std::isfinite(spec.range.min) || !std::isfinite(spec.range.max) || spec.range.min >= spec.range.max ||
                          (spec.range.min <= static_cast<double>(requested.integer) && static_cast<double>(requested.integer) <= spec.range.max);
      if(!inside) {
        return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("{} must be {:g} to {:g}", name, spec.range.min, spec.range.max));
      }
      changed = requested.integer != values[index].integer;
      values[index].integer = requested.integer;
      break;
    }
    case RFBENCH_VALUE_NUMBER: {
      bool const inside = !std::isfinite(spec.range.min) || !std::isfinite(spec.range.max) || spec.range.min >= spec.range.max ||
                          (spec.range.min <= requested.number && requested.number <= spec.range.max);
      if(!inside) {
        return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("{} must be {:g} to {:g}", name, spec.range.min, spec.range.max));
      }
      changed = requested.number != values[index].number;
      values[index].number = requested.number;
      break;
    }
    case RFBENCH_VALUE_CHOICE: {
      std::string_view const incoming{requested.text == nullptr ? "" : requested.text};
      if(std::ranges::none_of(spec.choices, [&](std::string const &choice) { return choice == incoming; })) {
        return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " takes one of its choices");
      }
      changed = texts[index] != incoming;
      texts[index].assign(incoming);
      break;
    }
    case RFBENCH_VALUE_TEXT: {
      std::string_view const incoming{requested.text == nullptr ? "" : requested.text};
      changed = texts[index] != incoming;
      texts[index].assign(incoming);
      break;
    }
    case RFBENCH_VALUE_UNKNOWN:
    case RFBENCH_VALUE_ACTION:
      break;
    }
    applied = values[index];
    if(applied.type == RFBENCH_VALUE_CHOICE || applied.type == RFBENCH_VALUE_TEXT) {
      applied.text = texts[index].c_str();
    }
    if(changed) {
      ++shared.generation;
    }
    return {};
  }
  for(Action const &action : cap.actions) {
    if(action.name == name) {
      return fail(RFBENCH_ERROR_UNSUPPORTED, std::string{name} + " is an action: run it, do not set it");
    }
  }
  return fail(RFBENCH_ERROR_UNSUPPORTED, "the simulated instrument has no setting " + std::string{name});
}

Result ScnSettings::run(std::string_view name) {
  shared.wait(cap); // the delay sleeps before the lock: it must not block the instrument's other calls
  std::scoped_lock const lock{shared.mutex};
  if(Result const checked = shared.check(false); !checked.has_value()) {
    return checked;
  }
  if(std::ranges::none_of(cap.actions, [&](Action const &action) { return action.name == name; })) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the simulated instrument has no action " + std::string{name});
  }
  if(name == "zero") {
    double const wanted = shared.sensor_read_once
                              ? shared.sensor_raw_dbm
                              : (shared.power_cap == nullptr
                                     ? 0.0
                                     : shared.power_cap->reading_dbm + shared.power_cap->cal_factor_db_per_ghz * shared.sensor_frequency_hz / 1e9);
    if(wanted != shared.zero_offset_db) { // the generation grows only when the zeroing changes what readings say
      shared.zero_offset_db = wanted;
      ++shared.generation;
    }
    return {};
  }
  if(name == "force_trigger") {
    shared.force_next = true;
    return {};
  }
  if(name == "autoset") {
    if(shared.scope == nullptr) {
      return fail(RFBENCH_ERROR_UNSUPPORTED, "the simulated instrument has no waveform to autoset");
    }
    if(shared.scope->autoset()) {
      ++shared.generation;
    }
    return {};
  }
  return fail(RFBENCH_ERROR_UNSUPPORTED, "this simulator cannot run the action " + std::string{name});
}

void ScnSettings::switch_output_off() noexcept {
  bool changed = false;
  for(std::size_t index = 0; index < cap.settings.size(); ++index) {
    if((cap.settings[index].flags & RFBENCH_SETTING_OUTPUT) != 0 && cap.settings[index].type == RFBENCH_VALUE_BOOL && values[index].boolean) {
      values[index].boolean = false;
      changed = true;
    }
  }
  if(changed) {
    ++shared.generation; // an output switched off changes what the settings report, so the reference drivers treat it as a new generation
  }
}

// The instrument a scenario describes: one instance per capability entry, one shared state, and the fault bookkeeping.
class ScenarioInstrument {
public:
  ScenarioInstrument(RfbenchHost const &host, Scenario scenario) : shared{host, std::move(scenario)} {
    for(CapSpec const &cap : shared.scenario.caps) {
      if(cap.id == RFBENCH_SPECTRUM_V1) {
        instances.push_back(std::make_unique<ScnSpectrum>(shared, cap));
      } else if(cap.id == RFBENCH_IQ_V1) {
        instances.push_back(std::make_unique<ScnIq>(shared, cap));
      } else if(cap.id == RFBENCH_WAVEFORM_V1) {
        instances.push_back(std::make_unique<ScnScope>(shared, cap));
      } else if(cap.id == RFBENCH_POWER_SENSOR_V1) {
        instances.push_back(std::make_unique<ScnSensor>(shared, cap));
      } else if(cap.id == RFBENCH_S_PARAMETERS_V1) {
        instances.push_back(std::make_unique<ScnVna>(shared, cap));
      } else if(cap.id == RFBENCH_SIGNAL_SOURCE_V1) {
        instances.push_back(std::make_unique<ScnSource>(shared, cap));
      } else {
        instances.push_back(std::make_unique<ScnSettings>(shared, cap));
      }
    }
    for(CapSpec const &cap : shared.scenario.caps) {
      if(std::ranges::none_of(id_list, [&](char const *id) { return std::string_view{id} == cap.id; })) {
        id_list.push_back(cap.id.c_str());
      }
    }
    id_list.push_back(nullptr);
  }

  ScenarioInstrument(ScenarioInstrument const &) = delete;
  ScenarioInstrument &operator=(ScenarioInstrument const &) = delete;
  ScenarioInstrument(ScenarioInstrument &&) = delete;
  ScenarioInstrument &operator=(ScenarioInstrument &&) = delete;

  /**
   * Fills the identity.
   *
   * @param identity the structure to fill
   *
   * @return success
   */
  Result identity(RfbenchIdentity &identity) const {
    identity.vendor = shared.scenario.vendor.c_str();
    identity.model = shared.scenario.model.c_str();
    identity.serial = shared.scenario.serial.c_str();
    identity.firmware = shared.scenario.firmware.c_str();
    identity.options = "";
    identity.capabilities = id_list.data();
    active_list.clear(); // the classes usable in the current mode; the engine re-reads identity after a mode switch, all on the control thread
    for(CapSpec const &cap : shared.scenario.caps) {
      if(shared.active_for(cap) && std::ranges::none_of(active_list, [&](char const *id) { return std::string_view{id} == cap.id; })) {
        active_list.push_back(cap.id.c_str());
      }
    }
    active_list.push_back(nullptr);
    identity.active_capabilities = active_list.data();
    return {};
  }

  /**
   * The capability instances of this instrument.
   *
   * @return one per capability the scenario names
   */
  [[nodiscard]] std::uint32_t capability_count() const noexcept { return static_cast<std::uint32_t>(instances.size()); }

  /**
   * Fills the info of one instance; its index is its number within its class.
   *
   * @param index the instance's number
   * @param info the structure to fill
   *
   * @return success, or INVALID_ARGUMENT for an index the instrument does not have
   */
  [[nodiscard]] Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) const {
    if(index >= instances.size()) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the simulated instrument has " + std::to_string(instances.size()) + " capability instances");
    }
    CapSpec const &cap = shared.scenario.caps[index];
    info.index = static_cast<std::uint32_t>(std::ranges::count(shared.scenario.caps | std::views::take(index), cap.id, &CapSpec::id));
    info.id = cap.id.c_str();
    info.name = cap.name.c_str();
    info.flags = shared.active_for(cap) ? RFBENCH_CAPABILITY_ACTIVE : 0U; // usable in the current mode only
    return {};
  }

  /**
   * Returns one instance: its own self with its class table.
   *
   * @param index the instance's number
   *
   * @return the instance, with both members null for an index the instrument does not have
   */
  [[nodiscard]] RfbenchCapability capability_ops(std::uint32_t index) noexcept {
    if(index >= instances.size()) {
      return {};
    }
    return instances[index]->ops();
  }

  /** Ends a blocking call of this instrument. */
  /// Raises the abort counter; a blocking read in flight notices the change and ends with ABORTED, one that starts later sees a stable
  /// counter and is unaffected.
  void abort() noexcept { ++shared.abort_seq; }

  /**
   * Switches every simulated output off.
   *
   * @return success
   */
  Result outputs_off() {
    std::scoped_lock const lock{shared.mutex};
    for(std::unique_ptr<InstanceBase> const &instance : instances) {
      instance->switch_output_off();
    }
    ++outputs_off_count;
    return {};
  }

private:
  Shared shared;
  std::vector<std::unique_ptr<InstanceBase>> instances; // capability_ops' index is their position
  std::vector<char const *> id_list;                    // the distinct class IDs the instrument offers, ending with nullptr
  mutable std::vector<char const *> active_list;        // those usable in the current mode, rebuilt by identity(), ending with nullptr
};

// The built-in scenario sim:scenario: every capability class at once, no faults.
constexpr char const *builtin_scenario = R"({
  "identity": {"model": "Simulated multi-instrument"},
  "capabilities": [
    {"class": "spectrum.v1", "name": "analyzer", "frequency_hz": [0, 6e9], "points": [11, 10001], "rbw_hz": [1e3, 10e3, 100e3, 1e6],
     "reference_level_dbm": [-150, 30], "noise_floor_dbm_at_1khz": -100, "tones": [{"frequency_hz": 1e9, "level_dbm": -30}]},
    {"class": "waveform.v1", "name": "scope", "sample_rate_hz": [1e5, 1e8], "record_samples": [10, 100000], "segments": [1, 16],
     "trigger_level": [-10, 10], "position": [0, 1], "holdoff_s": [0, 1],
     "channels": [{"name": "CH1", "unit": "V", "scale": 1, "offset": 0, "frequency_hz": 1e6, "amplitude": 2},
                  {"name": "CH2", "unit": "V", "scale": 0.1, "offset": 0, "frequency_hz": 5e5, "amplitude": 4}]},
    {"class": "power_sensor.v1", "name": "sensor", "frequency_hz": [1e6, 26.5e9], "level_dbm": [-60, 20], "reading_dbm": -20,
     "cal_factor_db_per_ghz": 0.02, "accuracy_db": 0.2, "averaging_count": [1, 64]},
    {"class": "signal_source.v1", "name": "output", "frequency_hz": [1e6, 6e9], "level_dbm": [-100, 20]},
    {"class": "device_settings.v1", "name": "settings",
     "settings": [{"name": "sim.note", "type": "text"}, {"name": "sim.output_on", "type": "bool", "flags": ["output"], "value": false}],
     "actions": [{"name": "zero", "label": "Zero", "help": "Subtracts the sensor's current reading from every reading from now on."},
                 {"name": "autoset", "label": "Autoset", "help": "Aims the scope's trigger at CH1."},
                 {"name": "force_trigger", "label": "Force trigger", "help": "Takes the next record without waiting for a crossing."}]}
  ]})";

} // namespace

bool is_scenario(std::string_view rest) {
  return rest == "scenario" || (!rest.empty() && rest.front() == '{') || rest.find('/') != std::string_view::npos || rest.ends_with(".json");
}

Outcome<RfbenchInstrument> open(RfbenchHost const &host, std::string_view rest) {
  constexpr std::size_t max_file_bytes = 1U << 20U; // a scenario file of more than this is not a scenario
  std::string text;
  if(rest == "scenario") {
    text = builtin_scenario;
  } else if(!rest.empty() && rest.front() == '{') {
    text = std::string{rest};
  } else if(rest.find('/') != std::string_view::npos || rest.ends_with(".json")) {
    std::error_code file_error;
    // a directory, a device, a FIFO or a /proc entry is not a scenario: a regular file has a size an endless read cannot exceed
    if(!std::filesystem::is_regular_file(rest, file_error)) { // a missing file lands here too, and every one of them says cannot be read
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the scenario file " + std::string{rest} + " cannot be read");
    }
    std::ifstream file{std::string{rest}, std::ios::binary};
    if(!file.is_open()) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the scenario file " + std::string{rest} + " cannot be read");
    }
    std::string bytes(max_file_bytes + 1U, '\0'); // the one byte past the limit tells too large from fits, and nothing more is ever read
    file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    auto const got = static_cast<std::size_t>(file.gcount());
    if(got > max_file_bytes) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the scenario file " + std::string{rest} + " is too large");
    }
    text = bytes.substr(0, got);
  } else {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                "the simulated driver has sim:spectrum, sim:iq, sim:dual, sim:scenario, sim:{...} and sim:<file>.json");
  }
  auto scenario = parse(text);
  if(!scenario.has_value()) {
    return std::unexpected{scenario.error()};
  }
  if(scenario->faults.until_reopen) {
    // An until_reopen address loses its device on the first open and gets it back on a later one: the faults strike only the first
    // instrument opened at this exact address in this process, so the engine's reopen sees a working device. The counter lives for the
    // whole process: a scenario test runs once per process (ctest starts a process per test); repeating one inside a single process
    // (--gtest_repeat) misses the fault from the second round on.
    static std::mutex seen_mutex;
    static std::map<std::string, std::uint64_t> opens; // address -> times opened, the reference of until_reopen
    std::scoped_lock const lock{seen_mutex};
    scenario->faults_live = ++opens[std::string{rest}] == 1;
  }
  RfbenchInstrument instrument{.self = std::make_unique<ScenarioInstrument>(host, std::move(scenario).value()).release(),
                               .ops = &rfbench::driver::instrument_ops<ScenarioInstrument, RFBENCH_INSTRUMENT_CONCURRENT_READ>};
  return instrument;
}

} // namespace rfbench::sim
