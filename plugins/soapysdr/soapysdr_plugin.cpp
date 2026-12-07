// The generic SoapySDR driver: iq.v1 on one receive channel of any device that a SoapySDR module serves, and signal_source.v1 on the
// transmit channel of the same number when the device has one. An address is soapy:<the device's SoapySDR arguments>[,channel=<n>], and a
// profile in soapysdr_profiles/<driver>.json next to the module adds what SoapySDR does not tell. device_settings.v1 lists what the device
// reports for the receive channel: the gain and its stages, the antenna, the automatic gain and DC offset, and the module's settings.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <fmt/format.h>

// SoapySDR 0.8 includes <ciso646>, which warns since C++20
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcpp"
#include <SoapySDR/Device.hpp>
#include <SoapySDR/Errors.hpp>
#include <SoapySDR/Formats.hpp> // SOAPY_SDR_CF32
#pragma GCC diagnostic pop
#include <dlfcn.h>

#include "rfbench/driver.hpp"
#include "rfbench/plugin.h"
#include "soapysdr_profile.hpp"

namespace {

using namespace std::chrono_literals;
using rfbench::driver::fail;
using rfbench::driver::Outcome;
using rfbench::driver::Result;
using rfbench::soapysdr::Arguments;
using rfbench::soapysdr::Profile;

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr RfbenchRange none{.min = nan, .max = nan};          // a setting without a range
constexpr std::chrono::milliseconds read_slice = 10ms;        // the longest readStream call, so that stop, abort and configure get in
constexpr std::chrono::milliseconds control_wait_slice = 1ms; // how long a read sleeps while a control call has the stream
constexpr double fallback_sample_rate_hz = 2e6;               // set at open when neither the profile nor the device has a rate
constexpr double fallback_center_hz = 100e6;                  // tuned at open when the device is not tuned
constexpr std::array<char const *, 3> receiver_capabilities{RFBENCH_IQ_V1, RFBENCH_DEVICE_SETTINGS_V1, nullptr};
constexpr std::array<char const *, 4> transceiver_capabilities{RFBENCH_IQ_V1, RFBENCH_SIGNAL_SOURCE_V1, RFBENCH_DEVICE_SETTINGS_V1, nullptr};
constexpr std::size_t tone_block = 4096; // samples per writeStream call, a whole number of periods of rfbench::soapysdr::tx_tone_period
constexpr long tone_write_timeout_us = 100'000;
constexpr std::array<std::string_view, 1> own_drivers{"rfbench"}; // SoapySDR modules that serve RFBench's own instruments, which would loop

/**
 * Tells the current time as UTC nanoseconds.
 *
 * @return nanoseconds since the Unix epoch
 */
[[nodiscard]] std::int64_t now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

/**
 * Logs through a host.
 *
 * @param host the host
 * @param level the message's level
 * @param message the text
 */
void log(RfbenchHost const *host, RfbenchLogLevel level, std::string const &message) { host->log(host->context, level, message.c_str()); }

/**
 * Finds the folder of the profiles: soapysdr_profiles next to this module (next to the program for the built-in plugin, which has none).
 *
 * @return the folder
 */
[[nodiscard]] std::filesystem::path profile_folder() {
  Dl_info info{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): dladdr takes any address in the module
  if(dladdr(reinterpret_cast<void const *>(&profile_folder), &info) == 0 || info.dli_fname == nullptr) {
    return {};
  }
  return std::filesystem::path{info.dli_fname}.parent_path() / "soapysdr_profiles";
}

/**
 * Loads the profile of a Soapy driver; a missing file is the default profile, and a malformed one is logged and replaced by it.
 *
 * @param host the host to log through
 * @param driver the Soapy driver name, as in driver=
 * @param hardware_key the device's hardware key, empty when not known
 *
 * @return the profile
 */
[[nodiscard]] Profile load_profile(RfbenchHost const *host, std::string const &driver, std::string_view hardware_key) {
  std::filesystem::path const file = profile_folder() / (driver + ".json");
  std::ifstream stream{file};
  if(!stream.is_open()) {
    return {};
  }
  std::stringstream text;
  text << stream.rdbuf();
  auto profile = rfbench::soapysdr::parse_profile(text.str(), hardware_key);
  if(!profile.has_value()) {
    log(host, RFBENCH_LOG_WARNING, file.string() + " is ignored: " + profile.error());
    return {};
  }
  log(host, RFBENCH_LOG_DEBUG, "the profile is " + file.string());
  return *std::move(profile);
}

/**
 * Spans a list of ranges.
 *
 * @param ranges the ranges
 *
 * @return from the lowest minimum to the highest maximum, or nothing for an empty list
 */
[[nodiscard]] std::optional<RfbenchRange> span(SoapySDR::RangeList const &ranges) {
  if(ranges.empty()) {
    return std::nullopt;
  }
  RfbenchRange result{.min = ranges.front().minimum(), .max = ranges.front().maximum()};
  for(SoapySDR::Range const &range : ranges) {
    result.min = std::min(result.min, range.minimum());
    result.max = std::max(result.max, range.maximum());
  }
  return result;
}

/**
 * Tells whether a value lies in a range; NaN does not.
 *
 * @param range the range
 * @param value the value
 *
 * @return whether min <= value <= max
 */
[[nodiscard]] bool is_within(RfbenchRange const &range, double value) { return range.min <= value && value <= range.max; }

/**
 * Tells the level range the transmitter's gain range gives its tone, or nothing when the level is unknown: it is in dBm only through
 * the profile's tx_full_scale_dbm and a gain range the device reported.
 *
 * @param profile the device's profile
 * @param gain_range the transmit gain range
 *
 * @return the levels, or nothing
 */
[[nodiscard]] std::optional<RfbenchRange> tx_levels(Profile const &profile, RfbenchRange const &gain_range) {
  if(!profile.tx_full_scale_dbm.has_value() || std::isnan(gain_range.min)) {
    return std::nullopt;
  }
  return RfbenchRange{.min = rfbench::soapysdr::tx_tone_level_dbm(gain_range.min, gain_range.max, *profile.tx_full_scale_dbm),
                      .max = rfbench::soapysdr::tx_tone_level_dbm(gain_range.max, gain_range.max, *profile.tx_full_scale_dbm)};
}

// One device setting: what describe says about it, and what the driver calls to read and write it.
struct SettingEntry {
  enum class Kind : std::uint8_t { gain, gain_stage, antenna, gain_auto, dc_offset_auto, device_setting, channel_setting };

  Kind kind;
  std::string key; // the gain stage's name or the SoapySDR setting's key
  std::string name;
  std::string label;
  std::string help;
  std::string unit;
  RfbenchValueType type;
  RfbenchRange range;
  std::vector<std::string> choices;
  std::vector<char const *> choice_pointers; // choices, ending with nullptr
};

// One receive channel of a SoapySDR device. The control thread and the acquisition thread share the stream: a read holds stream_mutex for one
// readStream call at a time, and a control call that changes the stream or a setting waits for it with control_waiting set, so that the read
// lets it in. A change of settings restarts a running stream, so no block mixes samples of two settings.
class SoapyInstrument {
public:
  /**
   * Opens the device of an address and sets the profile's defaults.
   *
   * @param host the instrument's host
   * @param address the address
   *
   * @return the instrument, or why it could not be opened
   */
  [[nodiscard]] static Outcome<std::unique_ptr<SoapyInstrument>> open(RfbenchHost const *host, std::string_view address);

  SoapyInstrument(SoapyInstrument const &) = delete;
  SoapyInstrument &operator=(SoapyInstrument const &) = delete;

  /** Stops the stream and releases the device. */
  ~SoapyInstrument();

  /**
   * Fills the identity.
   *
   * @param identity the structure to fill
   *
   * @return success
   */
  Result identity(RfbenchIdentity &identity) const;

  /**
   * The capability instances of this instrument: the receive channel, the transmit channel of the same number when the device has one,
   * and the settings.
   *
   * @return 2 or 3
   */
  [[nodiscard]] std::uint32_t capability_count() const noexcept { return has_transmitter() ? 3U : 2U; }

  /**
   * Fills the info of one instance.
   *
   * @param index the instance's number
   * @param info the structure to fill
   *
   * @return success, or INVALID_ARGUMENT for an index the instrument does not have
   */
  [[nodiscard]] Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) const;

  /**
   * Returns one instance: the instrument as its own instance self, with its table.
   *
   * @param index the instance's number
   *
   * @return the instance, with both members null for an index the instrument does not have
   */
  [[nodiscard]] RfbenchCapability capability_ops(std::uint32_t index) noexcept;

  /** Ends a blocking read; a control call ends when SoapySDR returns. */
  void abort() noexcept;

  /**
   * Tells whether the device has the transmit channel that signal_source.v1 uses.
   *
   * @return true when it has one
   */
  [[nodiscard]] bool has_transmitter() const noexcept;

  /**
   * Switches the transmitter off: the gain to its lowest, and the stream closed. Nothing is touched while it is off.
   *
   * @return success, or the device's failure
   */
  Result outputs_off();

  /**
   * Fills the transmitter's limits: its frequency range, and the levels its gain range gives.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  Result limits(RfbenchSignalSourceLimits &limits) const;

  /**
   * Applies the requested transmitter groups after checking them. While the output is off they are only kept; switching it on sets the gain
   * first, then the frequency, and starts the tone.
   *
   * @param requested the groups to change
   * @param applied the transmitter's settings now
   *
   * @return success, or why the request was refused or the device failed
   */
  Result configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied);

  /**
   * Fills the limits that the device reported at open.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  Result limits(RfbenchIqLimits &limits) const;

  /**
   * Applies the requested groups after checking all of them against the limits, and reads the settings back.
   *
   * @param requested the groups to change
   * @param applied the settings of the device now
   *
   * @return success, or why the request was refused or failed
   */
  Result configure(RfbenchIqSettings const &requested, RfbenchIqSettings &applied);

  /**
   * Describes a device setting.
   *
   * @param index the setting's number
   * @param descriptor the structure to fill, nullptr to only count
   *
   * @return the number of settings
   */
  [[nodiscard]] std::uint32_t describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) const noexcept;

  /**
   * Reads a device setting from the device.
   *
   * @param name the setting's name
   * @param value the structure to fill
   *
   * @return success, UNSUPPORTED for an unknown name, or the device's failure
   */
  Result get(std::string_view name, RfbenchValue &value);

  /**
   * Sets a device setting. The stream restarts, and a change starts a new settings generation.
   *
   * @param name the setting's name
   * @param requested the new value
   * @param applied the structure to fill with the value the device has now
   *
   * @return success, or why the value was refused or the device failed
   */
  Result set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied);

  /**
   * Starts streaming; first_sample starts at 0.
   *
   * @return success, or the device's failure
   */
  Result start();

  /**
   * Reads the next samples.
   *
   * @param timeout_ns how long to wait for a sample
   * @param block the block to fill
   *
   * @return success, TIMEOUT, ABORTED by abort or stop, INVALID_ARGUMENT when not started, or the device's failure
   */
  Result read(std::int64_t timeout_ns, RfbenchIqBlock &block);

  /** Deactivates the stream. */
  void stop();

private:
  SoapyInstrument(SoapySDR::Device *device, std::size_t channel, Arguments arguments);

  /**
   * Lets the control thread take the stream from a read.
   *
   * @return the lock
   */
  [[nodiscard]] std::unique_lock<std::mutex> lock_stream();

  /**
   * Sets the receive stream up once and activates it; the caller holds the stream.
   *
   * @return success, or the device's failure
   */
  Result activate();

  /** Reads every setting back from the device into settings, and counts a generation when one changed. */
  void read_back();

  /** Lists the settings that this receive channel has into entries. */
  void list_settings();

  /**
   * Reads a device setting's value; the text it carries points into value_text.
   *
   * @param entry the setting
   *
   * @return its value
   */
  [[nodiscard]] RfbenchValue read_value(SettingEntry const &entry);

  /**
   * Writes a device setting's value.
   *
   * @param entry the setting
   * @param value the value, of the setting's type and within its range or choices
   */
  void write_value(SettingEntry const &entry, RfbenchValue const &value) const;

  /**
   * Tunes the center frequency and switches to the profile's antenna port for it.
   *
   * @param center_hz the center frequency
   */
  void tune(double center_hz);

  /**
   * Sets the sample rate, and the analog bandwidth to the same value when the device has one.
   *
   * @param rate_hz the sample rate
   */
  void set_rate(double rate_hz);

  /**
   * Tells the output level that a transmit gain gives.
   *
   * @param gain_db the gain
   *
   * @return the level of the tone
   */
  [[nodiscard]] double level_of(double gain_db) const noexcept;

  /**
   * Tells whether the LO for the tone at the frequency lies in the transmit range on the tone's side.
   *
   * @return true when it does
   */
  [[nodiscard]] bool is_tone_side_valid() const;

  /**
   * Sets the transmit rate to the receive rate (they share a clock on many devices), the LO beside the tone and the profile's port.
   */
  void tune_tx();

  /**
   * Sets the gain for the level and reads the level back.
   */
  void set_tx_level();

  /**
   * Switches the transmitter on: the gain first, then the rate, the LO and the port, then the stream and the thread that writes the tone.
   *
   * @return success, or the device's failure
   */
  Result start_tx();

  /**
   * Stops the writer thread and closes the transmit stream; the caller must not hold stream_mutex, which the writer never takes. Nothing
   * is touched when no stream is open.
   */
  void stop_tx();

  /**
   * Writes the tone to the transmit stream until stop is requested; runs on the writer thread.
   *
   * @param stop the writer's stop token
   */
  void tx_loop(std::stop_token stop);

  /**
   * Copies the transmitter's settings to a structure.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSignalSourceSettings &applied) const;

  SoapySDR::Device *device;
  std::size_t channel;
  Arguments arguments;
  Profile profile;
  double stream_latency_s = 0.0; // how long a sample waits in the driver before the host reads it; from the profile, 0 when it does not tell
  std::vector<SettingEntry> entries;
  bool antenna_chosen = false; // a client set the antenna: a retune keeps it
  RfbenchIqLimits device_limits{};
  RfbenchIqSettings settings{}; // as read back after the last change
  std::string vendor, model, serial, firmware;
  std::string rx_name, tx_name;          // the instance names "rx<n>" and "tx<n>", filled at open
  rfbench::driver::ValueText value_text; // the texts of the values get and set return; the device_settings table clears it before each call

  rfbench::driver::AbortGate read_gate;
  std::mutex stream_mutex; // guards the stream and the members below it
  std::atomic<bool> control_waiting = false;
  SoapySDR::Stream *stream = nullptr;
  bool running = false;
  bool overflowed = false;           // samples were lost since the last block
  std::uint64_t next_sample = 0;     // first_sample of the next block
  std::optional<long long> end_time; // the device time just after the last block, while the device reports one

  // the transmitter; control thread only, but for the stream that the writer thread uses until it is joined
  std::optional<std::size_t> tx_channel; // nothing for a device without one
  RfbenchRange tx_frequency_range{.min = nan, .max = nan};
  RfbenchRange tx_gain_range{.min = nan, .max = nan};
  double tx_frequency_hz = nan; // as kept or applied; nothing is written to the device while it is off
  double tx_level_dbm = nan;
  bool tx_on = false;
  double tone_side = 1.0;         // +1: the tone above the LO, -1: below
  double tx_sample_rate_hz = nan; // the rate of the running transmit stream, the receive rate
  SoapySDR::Stream *tx_stream = nullptr;
  std::jthread tx_writer;
};

SoapyInstrument::SoapyInstrument(SoapySDR::Device *device, std::size_t channel, Arguments arguments)
    : device{device}, channel{channel}, arguments{std::move(arguments)} {}

Outcome<std::unique_ptr<SoapyInstrument>> SoapyInstrument::open(RfbenchHost const *host, std::string_view address) {
  auto parsed = rfbench::soapysdr::parse_address(address);
  if(!parsed.has_value()) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, parsed.error());
  }
  std::size_t channel = 0;
  if(auto const node = parsed->extract("channel"); !node.empty()) {
    channel = std::stoul(node.mapped()); // parse_address checked the number
  }
  SoapySDR::Kwargs const kwargs{parsed->begin(), parsed->end()};
  SoapySDR::Device *device = nullptr;
  try {
    device = SoapySDR::Device::make(kwargs);
  } catch(std::exception const &error) {
    return fail(RFBENCH_ERROR_DEVICE, std::string{"SoapySDR cannot open "} + std::string{address} + ": " + error.what());
  }
  std::unique_ptr<SoapyInstrument> instrument{new SoapyInstrument{device, channel, *std::move(parsed)}};
  try {
    if(channel >= device->getNumChannels(SOAPY_SDR_RX)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the device has " + std::to_string(device->getNumChannels(SOAPY_SDR_RX)) + " receive channels");
    }
    instrument->rx_name = "rx" + std::to_string(channel);
    instrument->profile = load_profile(host, instrument->arguments.at("driver"), device->getHardwareKey());
    instrument->vendor = instrument->profile.vendor.empty() ? device->getDriverKey() : instrument->profile.vendor;
    instrument->model = device->getHardwareKey();
    SoapySDR::Kwargs const info = device->getHardwareInfo();
    auto const value = [&](Arguments const &from, std::string const &key) { return from.contains(key) ? from.at(key) : std::string{}; };
    Arguments const hardware{info.begin(), info.end()};
    instrument->serial = value(instrument->arguments, "serial");
    instrument->firmware = !value(hardware, "firmwareVersion").empty() ? value(hardware, "firmwareVersion") : value(hardware, "fw_version");

    RfbenchIqLimits &limits = instrument->device_limits;
    limits.struct_size = sizeof(limits);
    limits.formats = 1U << RFBENCH_SAMPLES_CF32;
    limits.fields = RFBENCH_IQ_FORMAT;
    limits.frequency_hz = limits.sample_rate_hz = limits.bandwidth_hz = limits.reference_level_dbm = limits.gain_db = {.min = nan, .max = nan};
    auto add = [&](RfbenchIqField field, RfbenchRange &range, std::optional<RfbenchRange> const &reported) {
      if(reported.has_value()) {
        range = *reported;
        limits.fields |= field;
      }
    };
    add(RFBENCH_IQ_FREQUENCY, limits.frequency_hz, span(device->getFrequencyRange(SOAPY_SDR_RX, channel)));
    add(RFBENCH_IQ_SAMPLE_RATE, limits.sample_rate_hz, span(device->getSampleRateRange(SOAPY_SDR_RX, channel)));
    add(RFBENCH_IQ_BANDWIDTH, limits.bandwidth_hz, span(device->getBandwidthRange(SOAPY_SDR_RX, channel)));
    SoapySDR::Range const gain = device->getGainRange(SOAPY_SDR_RX, channel);
    add(RFBENCH_IQ_GAIN, limits.gain_db,
        gain.maximum() > gain.minimum() ? std::optional{RfbenchRange{.min = gain.minimum(), .max = gain.maximum()}} : std::nullopt);

    Profile const &profile = instrument->profile;
    limits.usable_bandwidth_fraction = profile.usable_bandwidth_fraction;
    limits.dc_exclusion_hz = profile.dc_exclusion_hz;
    limits.settle_time_s = profile.settle_time_s;
    instrument->stream_latency_s = profile.stream_latency_s.value_or(0.0);
    if(device->hasGainMode(SOAPY_SDR_RX, channel)) {
      device->setGainMode(SOAPY_SDR_RX, channel, false); // a fixed gain, which the samples' levels depend on
    }
    if(profile.dc_offset_auto.has_value() && device->hasDCOffsetMode(SOAPY_SDR_RX, channel)) {
      device->setDCOffsetMode(SOAPY_SDR_RX, channel, *profile.dc_offset_auto);
    }
    if((limits.fields & RFBENCH_IQ_SAMPLE_RATE) != 0) {
      double const current = device->getSampleRate(SOAPY_SDR_RX, channel);
      double const fallback = std::clamp(fallback_sample_rate_hz, limits.sample_rate_hz.min, limits.sample_rate_hz.max);
      instrument->set_rate(!profile.sample_rates_hz.empty() ? profile.sample_rates_hz.front() : current > 0.0 ? current : fallback);
    }
    if(profile.gain_db.has_value() && (limits.fields & RFBENCH_IQ_GAIN) != 0) {
      device->setGain(SOAPY_SDR_RX, channel, *profile.gain_db);
    }
    if((limits.fields & RFBENCH_IQ_FREQUENCY) != 0) {
      double const current = device->getFrequency(SOAPY_SDR_RX, channel);
      double const fallback = std::clamp(fallback_center_hz, limits.frequency_hz.min, limits.frequency_hz.max);
      instrument->tune(current > 0.0 && is_within(limits.frequency_hz, current) ? current : fallback);
    }

    // the transmitter: a channel of the same number, if the device has one; only read here, nothing is written while the output is off
    try {
      if(channel < device->getNumChannels(SOAPY_SDR_TX)) {
        instrument->tx_channel = channel;
        instrument->tx_name = "tx" + std::to_string(channel);
        if(auto const range = span(device->getFrequencyRange(SOAPY_SDR_TX, channel)); range.has_value()) {
          instrument->tx_frequency_range = *range;
        }
        SoapySDR::Range const gain = device->getGainRange(SOAPY_SDR_TX, channel);
        if(gain.maximum() > gain.minimum()) {
          instrument->tx_gain_range = {.min = gain.minimum(), .max = gain.maximum()};
        }
        double const tuned = device->getFrequency(SOAPY_SDR_TX, channel);
        instrument->tx_frequency_hz = is_within(instrument->tx_frequency_range, tuned)
                                          ? tuned
                                          : (is_within(instrument->tx_frequency_range, fallback_center_hz) ? fallback_center_hz : nan);
        instrument->tx_level_dbm = instrument->level_of(device->getGain(SOAPY_SDR_TX, channel)); // NaN when the level is unknown
      }
    } catch(std::exception const &error) { // a device that cannot speak about its transmitter is a receiver
      log(host, RFBENCH_LOG_DEBUG, "no transmitter: " + std::string{error.what()});
      instrument->tx_channel.reset();
    }
    instrument->settings.struct_size = sizeof(RfbenchIqSettings);
    instrument->read_back();
    instrument->settings.settings_generation = 1;
    instrument->list_settings();
  } catch(std::exception const &error) {
    return fail(RFBENCH_ERROR_DEVICE, std::string{"SoapySDR failed to set the device up: "} + error.what());
  }
  return instrument;
}

SoapyInstrument::~SoapyInstrument() {
  try {
    stop_tx();   // the transmitter goes off with the device
  } catch(...) { // the device is released below in any case
  }
  try {
    if(stream != nullptr) {
      if(running) {
        std::ignore = device->deactivateStream(stream); // the device goes away anyway
      }
      device->closeStream(stream);
    }
  } catch(...) { // the device is released below in any case
  }
  SoapySDR::Device::unmake(device);
}

Result SoapyInstrument::identity(RfbenchIdentity &identity) const {
  identity.vendor = vendor.c_str();
  identity.model = model.c_str();
  identity.serial = serial.c_str();
  identity.firmware = firmware.c_str();
  identity.options = "";
  auto const caps = has_transmitter() ? transceiver_capabilities.data() : receiver_capabilities.data();
  identity.capabilities = caps;
  identity.active_capabilities = caps; // the receive and the transmit direction work at the same time; the device has no modes
  return {};
}

Result SoapyInstrument::capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) const {
  if(index >= capability_count()) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the device has " + std::to_string(capability_count()) + " capability instances");
  }
  bool const transceiver = has_transmitter();
  info.index = 0;                         // this instrument serves one channel, so it is the first instance of its class; the number is in the name
  info.flags = RFBENCH_CAPABILITY_ACTIVE; // the receive and the transmit direction work at the same time; the device has no modes
  if(index == 0) {
    info.id = RFBENCH_IQ_V1;
    info.name = rx_name.c_str();
  } else if(transceiver && index == 1) {
    info.id = RFBENCH_SIGNAL_SOURCE_V1;
    info.name = tx_name.c_str();
  } else {
    info.id = RFBENCH_DEVICE_SETTINGS_V1;
    info.name = "settings";
  }
  return {};
}

RfbenchCapability SoapyInstrument::capability_ops(std::uint32_t index) noexcept {
  bool const transceiver = has_transmitter();
  switch(index) {
  case 0:
    return {.self = this, .ops = &rfbench::driver::iq_v1<SoapyInstrument>};
  case 1:
    return {.self = this,
            .ops = transceiver ? static_cast<void const *>(&rfbench::driver::signal_source_v1<SoapyInstrument>)
                               : static_cast<void const *>(&rfbench::driver::device_settings_v1<SoapyInstrument>)};
  case 2:
    return transceiver ? RfbenchCapability{.self = this, .ops = static_cast<void const *>(&rfbench::driver::device_settings_v1<SoapyInstrument>)}
                       : RfbenchCapability{};
  default:
    return {};
  }
}

void SoapyInstrument::abort() noexcept { read_gate.abort(); }

Result SoapyInstrument::limits(RfbenchIqLimits &limits) const {
  std::uint32_t const size = limits.struct_size;
  limits = device_limits;
  limits.struct_size = size;
  return {};
}

std::unique_lock<std::mutex> SoapyInstrument::lock_stream() {
  control_waiting = true;
  std::unique_lock lock{stream_mutex};
  control_waiting = false;
  return lock;
}

void SoapyInstrument::read_back() {
  RfbenchIqSettings next = settings;
  next.format = RFBENCH_SAMPLES_CF32;
  next.fields = device_limits.fields;
  auto has = [&](RfbenchIqField field) { return (device_limits.fields & field) != 0; };
  next.center_hz = has(RFBENCH_IQ_FREQUENCY) ? device->getFrequency(SOAPY_SDR_RX, channel) : nan;
  next.sample_rate_hz = has(RFBENCH_IQ_SAMPLE_RATE) ? device->getSampleRate(SOAPY_SDR_RX, channel) : nan;
  next.bandwidth_hz = has(RFBENCH_IQ_BANDWIDTH) ? device->getBandwidth(SOAPY_SDR_RX, channel) : nan;
  next.gain_db = has(RFBENCH_IQ_GAIN) ? device->getGain(SOAPY_SDR_RX, channel) : nan;
  next.reference_level_dbm = next.external_reference_hz = nan;
  // the structure has no padding, so equal settings are equal bytes
  if(std::memcmp(&next, &settings, sizeof(next)) != 0) {
    ++next.settings_generation;
  }
  settings = next;
}

void SoapyInstrument::list_settings() {
  auto const add = [&](SettingEntry entry) {
    for(std::string const &choice : entry.choices) {
      entry.choice_pointers.push_back(choice.c_str());
    }
    entry.choice_pointers.push_back(nullptr);
    entries.push_back(std::move(entry));
  };
  auto const reported = [](SoapySDR::Range const &range) {
    return range.maximum() > range.minimum() ? RfbenchRange{.min = range.minimum(), .max = range.maximum()} : none;
  };
  using Kind = SettingEntry::Kind;
  if((device_limits.fields & RFBENCH_IQ_GAIN) != 0) {
    add({.kind = Kind::gain,
         .key = "",
         .name = "soapy.gain_db",
         .label = "Gain",
         .help = "The overall receive gain, which the device distributes among its gain stages.",
         .unit = "dB",
         .type = RFBENCH_VALUE_NUMBER,
         .range = device_limits.gain_db,
         .choices = {},
         .choice_pointers = {}});
    for(std::string const &stage : device->listGains(SOAPY_SDR_RX, channel)) {
      add({.kind = Kind::gain_stage,
           .key = stage,
           .name = "soapy.gain_" + stage + "_db",
           .label = "Gain " + stage,
           .help = "The receive gain of the stage " + stage + ".",
           .unit = "dB",
           .type = RFBENCH_VALUE_NUMBER,
           .range = reported(device->getGainRange(SOAPY_SDR_RX, channel, stage)),
           .choices = {},
           .choice_pointers = {}});
    }
  }
  if(std::vector<std::string> const antennas = device->listAntennas(SOAPY_SDR_RX, channel); !antennas.empty()) {
    add({.kind = Kind::antenna,
         .key = "",
         .name = "soapy.antenna",
         .label = "Antenna",
         .help = "The receive port. Until it is set, the profile picks the port for the center frequency.",
         .unit = "",
         .type = RFBENCH_VALUE_CHOICE,
         .range = none,
         .choices = antennas,
         .choice_pointers = {}});
  }
  if(device->hasGainMode(SOAPY_SDR_RX, channel)) {
    add({.kind = Kind::gain_auto,
         .key = "",
         .name = "soapy.gain_auto",
         .label = "Automatic gain",
         .help = "The device's automatic gain control. The levels of the samples depend on the gain, so it is off at open.",
         .unit = "",
         .type = RFBENCH_VALUE_BOOL,
         .range = none,
         .choices = {},
         .choice_pointers = {}});
  }
  if(device->hasDCOffsetMode(SOAPY_SDR_RX, channel)) {
    add({.kind = Kind::dc_offset_auto,
         .key = "",
         .name = "soapy.dc_offset_auto",
         .label = "Automatic DC offset",
         .help = "The device's automatic DC offset correction.",
         .unit = "",
         .type = RFBENCH_VALUE_BOOL,
         .range = none,
         .choices = {},
         .choice_pointers = {}});
  }
  auto const add_module_settings = [&](Kind kind, SoapySDR::ArgInfoList const &infos) {
    for(SoapySDR::ArgInfo const &info : infos) {
      if(std::ranges::find(profile.hidden_settings, info.key) != profile.hidden_settings.end()) {
        continue;
      }
      using enum SoapySDR::ArgInfo::Type;
      bool const is_choice = !info.options.empty();
      RfbenchValueType const type = is_choice            ? RFBENCH_VALUE_CHOICE
                                    : info.type == BOOL  ? RFBENCH_VALUE_BOOL
                                    : info.type == INT   ? RFBENCH_VALUE_INTEGER
                                    : info.type == FLOAT ? RFBENCH_VALUE_NUMBER
                                                         : RFBENCH_VALUE_TEXT;
      add({.kind = kind,
           .key = info.key,
           .name = "soapy." + (kind == Kind::channel_setting ? "rx." : std::string{}) + info.key,
           .label = info.name.empty() ? info.key : info.name,
           .help = info.description,
           .unit = info.units,
           .type = type,
           .range = type == RFBENCH_VALUE_INTEGER || type == RFBENCH_VALUE_NUMBER ? reported(info.range) : none,
           .choices = info.options,
           .choice_pointers = {}});
    }
  };
  add_module_settings(Kind::device_setting, device->getSettingInfo());
  add_module_settings(Kind::channel_setting, device->getSettingInfo(SOAPY_SDR_RX, channel));
}

std::uint32_t SoapyInstrument::describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) const noexcept {
  if(descriptor != nullptr && index < entries.size()) {
    SettingEntry const &entry = entries[index];
    descriptor->type = entry.type;
    descriptor->name = entry.name.c_str();
    descriptor->label = entry.label.c_str();
    descriptor->help = entry.help.c_str();
    descriptor->unit = entry.unit.c_str();
    descriptor->range = entry.range;
    descriptor->choices = entry.type == RFBENCH_VALUE_CHOICE ? entry.choice_pointers.data() : nullptr;
    descriptor->flags = 0;
  }
  return static_cast<std::uint32_t>(entries.size());
}

RfbenchValue SoapyInstrument::read_value(SettingEntry const &entry) {
  using Kind = SettingEntry::Kind;
  using rfbench::driver::bool_value;
  using rfbench::driver::number_value;
  using rfbench::driver::text_value;
  switch(entry.kind) {
  case Kind::gain:
    return number_value(device->getGain(SOAPY_SDR_RX, channel));
  case Kind::gain_stage:
    return number_value(device->getGain(SOAPY_SDR_RX, channel, entry.key));
  case Kind::antenna:
    return text_value(RFBENCH_VALUE_CHOICE, value_text.store(device->getAntenna(SOAPY_SDR_RX, channel)));
  case Kind::gain_auto:
    return bool_value(device->getGainMode(SOAPY_SDR_RX, channel));
  case Kind::dc_offset_auto:
    return bool_value(device->getDCOffsetMode(SOAPY_SDR_RX, channel));
  case Kind::device_setting:
    return rfbench::soapysdr::setting_value(value_text, entry.type, device->readSetting(entry.key));
  case Kind::channel_setting:
    break;
  }
  return rfbench::soapysdr::setting_value(value_text, entry.type, device->readSetting(SOAPY_SDR_RX, channel, entry.key));
}

void SoapyInstrument::write_value(SettingEntry const &entry, RfbenchValue const &value) const {
  using Kind = SettingEntry::Kind;
  switch(entry.kind) {
  case Kind::gain:
    device->setGain(SOAPY_SDR_RX, channel, value.number);
    return;
  case Kind::gain_stage:
    device->setGain(SOAPY_SDR_RX, channel, entry.key, value.number);
    return;
  case Kind::antenna:
    device->setAntenna(SOAPY_SDR_RX, channel, value.text);
    return;
  case Kind::gain_auto:
    device->setGainMode(SOAPY_SDR_RX, channel, value.boolean);
    return;
  case Kind::dc_offset_auto:
    device->setDCOffsetMode(SOAPY_SDR_RX, channel, value.boolean);
    return;
  case Kind::device_setting:
    device->writeSetting(entry.key, rfbench::soapysdr::setting_text(value));
    return;
  case Kind::channel_setting:
    break;
  }
  device->writeSetting(SOAPY_SDR_RX, channel, entry.key, rfbench::soapysdr::setting_text(value));
}

Result SoapyInstrument::get(std::string_view name, RfbenchValue &value) {
  auto const entry = std::ranges::find(entries, name, &SettingEntry::name);
  if(entry == entries.end()) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the device has no setting " + std::string{name});
  }
  auto const lock = lock_stream();
  try {
    value = read_value(*entry);
  } catch(std::exception const &error) {
    return fail(RFBENCH_ERROR_DEVICE, std::string{"SoapySDR cannot read "} + std::string{name} + ": " + error.what());
  }
  return {};
}

Result SoapyInstrument::set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied) {
  auto const entry = std::ranges::find(entries, name, &SettingEntry::name);
  if(entry == entries.end()) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the device has no setting " + std::string{name});
  }
  if(requested.type != entry->type) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " has another type");
  }
  if(entry->type == RFBENCH_VALUE_NUMBER && !std::isnan(entry->range.min) && !is_within(entry->range, requested.number)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("{} must lie within {:g} to {:g}", name, entry->range.min, entry->range.max));
  }
  if(entry->type == RFBENCH_VALUE_INTEGER && !std::isnan(entry->range.min) && !is_within(entry->range, static_cast<double>(requested.integer))) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("{} must lie within {:g} to {:g}", name, entry->range.min, entry->range.max));
  }
  if(entry->type == RFBENCH_VALUE_CHOICE && (requested.text == nullptr || !std::ranges::contains(entry->choices, requested.text))) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " takes one of its choices");
  }
  auto const lock = lock_stream();
  std::optional<rfbench::driver::Failure> failure;
  try {
    RfbenchValue const before = read_value(*entry);
    if(running) {
      std::ignore = device->deactivateStream(stream); // a failure shows when the stream is activated again
    }
    try {
      write_value(*entry, requested);
    } catch(std::exception const &error) {
      failure = rfbench::driver::Failure{.status = RFBENCH_ERROR_DEVICE, .message = error.what(), .field = 0};
    }
    antenna_chosen = antenna_chosen || (entry->kind == SettingEntry::Kind::antenna && !failure.has_value());
    applied = read_value(*entry);
    read_back();
    // a failed write may have changed the device, and equal values may carry different text pointers
    if(failure.has_value() || !rfbench::driver::value_equals(before, applied)) {
      ++settings.settings_generation;
    }
  } catch(std::exception const &error) {
    failure = rfbench::driver::Failure{.status = RFBENCH_ERROR_DEVICE, .message = error.what(), .field = 0};
    ++settings.settings_generation;
  }
  end_time.reset();
  if(Result const activated = running ? activate() : Result{}; !activated.has_value()) {
    running = false;
    failure = activated.error();
  }
  if(failure.has_value()) {
    return std::unexpected{*failure};
  }
  return {};
}

void SoapyInstrument::tune(double center_hz) {
  device->setFrequency(SOAPY_SDR_RX, channel, center_hz);
  auto const antenna = antenna_chosen ? std::nullopt : rfbench::soapysdr::antenna_for(profile.antennas, center_hz);
  // setting the antenna that is set already costs a recalibration on some devices (LimeSuite's, 140 ms at the next activation)
  if(antenna.has_value() && *antenna != device->getAntenna(SOAPY_SDR_RX, channel) &&
     std::ranges::contains(device->listAntennas(SOAPY_SDR_RX, channel), *antenna)) {
    device->setAntenna(SOAPY_SDR_RX, channel, *antenna);
  }
}

void SoapyInstrument::set_rate(double rate_hz) {
  device->setSampleRate(SOAPY_SDR_RX, channel, rate_hz);
  if((device_limits.fields & RFBENCH_IQ_BANDWIDTH) != 0) {
    device->setBandwidth(SOAPY_SDR_RX, channel, std::clamp(rate_hz, device_limits.bandwidth_hz.min, device_limits.bandwidth_hz.max));
  }
}

Result SoapyInstrument::configure(RfbenchIqSettings const &requested, RfbenchIqSettings &applied) {
  auto report = [&] {
    std::uint32_t const size = applied.struct_size;
    applied = settings;
    applied.struct_size = size;
  };
  report();
  auto has = [&](RfbenchIqField field) { return (requested.fields & field) != 0; };
  if(std::uint64_t const unknown = requested.fields & ~device_limits.fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the device does not have this setting", unknown & -unknown);
  }
  if(has(RFBENCH_IQ_FORMAT) && requested.format != RFBENCH_SAMPLES_CF32) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the format is CF32", RFBENCH_IQ_FORMAT);
  }
  struct Check {
    RfbenchIqField field;
    RfbenchRange range;
    double value;
    char const *name;
  };
  for(Check const &check : {Check{RFBENCH_IQ_FREQUENCY, device_limits.frequency_hz, requested.center_hz, "center frequency"},
                            Check{RFBENCH_IQ_SAMPLE_RATE, device_limits.sample_rate_hz, requested.sample_rate_hz, "sample rate"},
                            Check{RFBENCH_IQ_BANDWIDTH, device_limits.bandwidth_hz, requested.bandwidth_hz, "bandwidth"},
                            Check{RFBENCH_IQ_GAIN, device_limits.gain_db, requested.gain_db, "gain"}}) {
    if(has(check.field) && !is_within(check.range, check.value)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                  std::string{"the "} + check.name + " must lie within " + std::to_string(check.range.min) + " to " + std::to_string(check.range.max),
                  check.field);
    }
  }
  if((requested.fields & ~RFBENCH_IQ_FORMAT) == 0) {
    return {};
  }
  auto const lock = lock_stream();
  std::optional<rfbench::driver::Failure> failure;
  std::uint64_t field = 0;
  try {
    if(running) {
      std::ignore = device->deactivateStream(stream); // a failure shows when the stream is activated again
    }
    if(field = RFBENCH_IQ_SAMPLE_RATE; has(RFBENCH_IQ_SAMPLE_RATE)) {
      set_rate(requested.sample_rate_hz);
    }
    if(field = RFBENCH_IQ_BANDWIDTH; has(RFBENCH_IQ_BANDWIDTH)) {
      device->setBandwidth(SOAPY_SDR_RX, channel, requested.bandwidth_hz);
    }
    if(field = RFBENCH_IQ_FREQUENCY; has(RFBENCH_IQ_FREQUENCY)) {
      tune(requested.center_hz);
    }
    if(field = RFBENCH_IQ_GAIN; has(RFBENCH_IQ_GAIN)) {
      device->setGain(SOAPY_SDR_RX, channel, requested.gain_db);
    }
    field = 0;
    read_back();
  } catch(std::exception const &error) {
    failure = rfbench::driver::Failure{.status = RFBENCH_ERROR_DEVICE, .message = error.what(), .field = field};
  }
  end_time.reset();
  if(Result const activated = running ? activate() : Result{}; !activated.has_value()) {
    running = false;
    failure = activated.error();
  }
  report();
  if(failure.has_value()) {
    return std::unexpected{*failure};
  }
  return {};
}

Result SoapyInstrument::activate() {
  try {
    if(stream == nullptr) {
      stream = device->setupStream(SOAPY_SDR_RX, SOAPY_SDR_CF32, {channel});
    }
    if(int const status = device->activateStream(stream); status != 0) {
      return fail(RFBENCH_ERROR_DEVICE, std::string{"activateStream: "} + SoapySDR::errToStr(status));
    }
  } catch(std::exception const &error) {
    return fail(RFBENCH_ERROR_DEVICE, std::string{"SoapySDR cannot start the stream: "} + error.what());
  }
  return {};
}

Result SoapyInstrument::start() {
  auto const lock = lock_stream();
  if(running) {
    return {};
  }
  if(Result const activated = activate(); !activated.has_value()) {
    return activated;
  }
  running = true;
  overflowed = false;
  next_sample = 0;
  end_time.reset();
  return {};
}

void SoapyInstrument::stop() {
  auto const lock = lock_stream();
  if(running) {
    std::ignore = device->deactivateStream(stream); // the next start activates it again, and reports a failure then
    running = false;
  }
}

Result SoapyInstrument::read(std::int64_t timeout_ns, RfbenchIqBlock &block) {
  rfbench::driver::AbortGate::Call const call{read_gate};
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  auto const deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds{timeout_ns};
  for(bool streamed = false;;) {
    // a control call that waits for the stream goes first; meanwhile the read keeps to its timeout and abort
    if(std::unique_lock lock{stream_mutex, std::defer_lock}; !control_waiting && lock.try_lock()) {
      if(!running) {
        return streamed ? fail(RFBENCH_ERROR_ABORTED, "stopped") : fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the stream is not started");
      }
      streamed = true;
      auto const left = std::chrono::duration_cast<std::chrono::microseconds>(deadline - std::chrono::steady_clock::now());
      std::array<void *, 1> const buffers{block.samples.data};
      int flags = 0;
      long long time_ns = 0;
      auto const capacity = static_cast<std::size_t>(rfbench::driver::buffer_capacity(block.samples, sizeof(std::complex<float>)));
      int const count = device->readStream(stream, buffers.data(), capacity, flags, time_ns,
                                           static_cast<long>(std::clamp<std::chrono::microseconds>(left, 0us, read_slice).count()));
      if(count > 0) {
        double const rate = settings.sample_rate_hz;
        bool const timed = (flags & SOAPY_SDR_HAS_TIME) != 0;
        if(timed && overflowed && end_time.has_value() && time_ns > *end_time) {
          next_sample += static_cast<std::uint64_t>(std::llround(static_cast<double>(time_ns - *end_time) * rate / 1e9)); // the samples lost
        }
        end_time = timed ? std::optional{time_ns + std::llround(count * 1e9 / rate)} : std::nullopt;
        block.count = static_cast<std::uint32_t>(count);
        block.samples.channels = 1;
        block.flags = overflowed ? RFBENCH_RESULT_GAP : 0U;
        block.first_sample = next_sample;
        block.settings_generation = settings.settings_generation;
        block.full_scale = profile.full_scale;
        block.level_accuracy_db = profile.level_accuracy_db;
        // when the first sample was taken, about: the host read it after the block's length plus the time it spent in the driver
        block.time = {
            .ns = now_ns() - std::llround((static_cast<double>(count) / rate + stream_latency_s) * 1e9), .fs = 0, .source = RFBENCH_TIME_HOST};
        block.calibration = profile.calibration;
        next_sample += static_cast<std::uint64_t>(count);
        overflowed = false;
        return {};
      }
      if(count == SOAPY_SDR_OVERFLOW) {
        overflowed = true;
      } else if(count != SOAPY_SDR_TIMEOUT && count != 0) {
        return fail(RFBENCH_ERROR_DEVICE, std::string{"readStream: "} + SoapySDR::errToStr(count));
      }
    } else {
      std::this_thread::sleep_for(control_wait_slice);
    }
    if(read_gate.aborted()) {
      return fail(RFBENCH_ERROR_ABORTED, "aborted");
    }
    if(std::chrono::steady_clock::now() >= deadline) {
      return fail(RFBENCH_ERROR_TIMEOUT, "no samples yet");
    }
  }
}

bool SoapyInstrument::has_transmitter() const noexcept { return tx_channel.has_value(); }

double SoapyInstrument::level_of(double gain_db) const noexcept {
  return profile.tx_full_scale_dbm.has_value() && !std::isnan(tx_gain_range.max)
             ? rfbench::soapysdr::tx_tone_level_dbm(gain_db, tx_gain_range.max, *profile.tx_full_scale_dbm)
             : nan;
}

bool SoapyInstrument::is_tone_side_valid() const {
  return !std::isnan(tx_frequency_hz) && !std::isnan(tx_sample_rate_hz) &&
         is_within(tx_frequency_range, tx_frequency_hz - tone_side * rfbench::soapysdr::tx_tone_offset_hz(tx_sample_rate_hz));
}

Result SoapyInstrument::limits(RfbenchSignalSourceLimits &limits) const {
  limits.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_OUTPUT;
  limits.frequency_hz = tx_frequency_range;
  limits.level_dbm = none;
  if(auto const levels = tx_levels(profile, tx_gain_range); levels.has_value()) {
    limits.fields |= RFBENCH_SOURCE_LEVEL;
    limits.level_dbm = *levels;
  }
  return {};
}

void SoapyInstrument::set_tx_level() {
  auto const levels = tx_levels(profile, tx_gain_range);
  if(!levels.has_value() || std::isnan(tx_level_dbm)) {
    return; // without the profile's fact the level is unknown, and the gain stays as the device has it
  }
  device->setGain(SOAPY_SDR_TX, *tx_channel,
                  std::clamp(rfbench::soapysdr::tx_tone_gain_db(tx_level_dbm, tx_gain_range.max, *profile.tx_full_scale_dbm), tx_gain_range.min,
                             tx_gain_range.max));
  double const set = device->getGain(SOAPY_SDR_TX, *tx_channel); // the device rounds the gain: an applied level must not pass the wanted one
  double const over = level_of(set) - tx_level_dbm;
  if(over > 0.001) {
    device->setGain(SOAPY_SDR_TX, *tx_channel, std::max(tx_gain_range.min, set - over));
  }
  tx_level_dbm = level_of(device->getGain(SOAPY_SDR_TX, *tx_channel));
}

void SoapyInstrument::tune_tx() {
  device->setSampleRate(SOAPY_SDR_TX, *tx_channel, settings.sample_rate_hz); // the directions share a clock on many devices
  tx_sample_rate_hz = device->getSampleRate(SOAPY_SDR_TX, *tx_channel);
  device->setFrequency(SOAPY_SDR_TX, *tx_channel, tx_frequency_hz - tone_side * rfbench::soapysdr::tx_tone_offset_hz(tx_sample_rate_hz));
  auto const port = rfbench::soapysdr::antenna_for(profile.tx_antennas, tx_frequency_hz);
  if(port.has_value() && *port != device->getAntenna(SOAPY_SDR_TX, *tx_channel) &&
     std::ranges::contains(device->listAntennas(SOAPY_SDR_TX, *tx_channel), *port)) {
    device->setAntenna(SOAPY_SDR_TX, *tx_channel, *port);
  }
  tx_frequency_hz = static_cast<double>(
      std::llround(device->getFrequency(SOAPY_SDR_TX, *tx_channel) + tone_side * rfbench::soapysdr::tx_tone_offset_hz(tx_sample_rate_hz)));
}

Result SoapyInstrument::start_tx() {
  if(tx_on) {
    return {};
  }
  if(!is_within(tx_frequency_range, tx_frequency_hz)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the transmitter's frequency is not set or outside the device's range", RFBENCH_SOURCE_FREQUENCY);
  }
  tx_sample_rate_hz = settings.sample_rate_hz;
  tone_side = 1.0; // the tone above the LO, unless its LO lies beyond the range
  if(!is_tone_side_valid()) {
    tone_side = -1.0;
    if(!is_tone_side_valid()) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "no local oscillator within the device's range puts the tone at this frequency",
                  RFBENCH_SOURCE_FREQUENCY);
    }
  }
  try {
    set_tx_level(); // the gain first, so the tone never starts from too high a level
    tune_tx();
    SoapySDR::Stream *transmit = device->setupStream(SOAPY_SDR_TX, SOAPY_SDR_CF32, {*tx_channel});
    int const status = device->activateStream(transmit);
    if(status != 0) {
      device->closeStream(transmit);
      return fail(RFBENCH_ERROR_DEVICE, std::string{"activateStream: "} + SoapySDR::errToStr(status));
    }
    tx_stream = transmit;
    tx_on = true;
    tx_writer = std::jthread{[this](std::stop_token stop) { tx_loop(std::move(stop)); }};
  } catch(std::exception const &error) {
    stop_tx(); // whatever was opened goes away again; it also joins a writer that started
    return fail(RFBENCH_ERROR_DEVICE, std::string{"SoapySDR cannot start the transmitter: "} + error.what());
  }
  return {};
}

void SoapyInstrument::stop_tx() {
  tx_writer = {}; // asks the writer to stop and waits for it: it is the only other user of the transmit stream
  if(tx_stream != nullptr) {
    if(tx_on) {
      std::ignore = device->deactivateStream(tx_stream); // the stream goes away with the device in any case
    }
    device->closeStream(tx_stream);
    tx_stream = nullptr;
  }
  tx_on = false;
}

void SoapyInstrument::tx_loop(std::stop_token stop) {
  std::vector<std::complex<float>> samples(tone_block);
  rfbench::soapysdr::tx_tone_fill(samples); // a whole number of periods: every block is this one
  std::array<void *, 1> buffers{samples.data()};
  while(!stop.stop_requested()) {
    int flags = 0;
    int const written = device->writeStream(tx_stream, buffers.data(), samples.size(), flags, 0, tone_write_timeout_us);
    if(written < 0 && written != SOAPY_SDR_TIMEOUT && written != SOAPY_SDR_OVERFLOW) {
      return; // the stream ended: no tone can reach the antenna any more, and outputs_off still closes the stream
    }
  }
}

Result SoapyInstrument::outputs_off() {
  if(!tx_on) {
    return {}; // nothing is touched while the output is off
  }
  try {
    stop_tx();
    if(!std::isnan(tx_gain_range.min)) {
      device->setGain(SOAPY_SDR_TX, *tx_channel, tx_gain_range.min); // the position it waits in: the lowest gain
    }
  } catch(std::exception const &error) {
    tx_on = false;
    return fail(RFBENCH_ERROR_DEVICE, std::string{"SoapySDR cannot switch the transmitter off: "} + error.what());
  }
  return {};
}

void SoapyInstrument::report(RfbenchSignalSourceSettings &applied) const {
  applied.fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_OUTPUT;
  if(tx_levels(profile, tx_gain_range).has_value()) {
    applied.fields |= RFBENCH_SOURCE_LEVEL;
  }
  applied.frequency_hz = tx_frequency_hz;
  applied.level_dbm = tx_level_dbm;
  applied.output_on = tx_on;
  applied.settings_generation = settings.settings_generation;
}

Result SoapyInstrument::configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied) {
  if(!tx_channel.has_value()) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the device has no transmit channel");
  }
  report(applied);
  if(requested.fields == 0) {
    return {}; // a read: the directions work together, so no mode could be inactive
  }
  if(std::uint64_t const unknown = requested.fields & ~applied.fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "this device's transmitter does not have this setting", unknown & -unknown);
  }
  auto const has = [&](RfbenchSignalSourceField field) { return (requested.fields & field) != 0; };
  if(has(RFBENCH_SOURCE_FREQUENCY) && !is_within(tx_frequency_range, requested.frequency_hz)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                fmt::format("the frequency must lie within {:g} to {:g} Hz", tx_frequency_range.min, tx_frequency_range.max),
                RFBENCH_SOURCE_FREQUENCY);
  }
  if(auto const levels = tx_levels(profile, tx_gain_range); has(RFBENCH_SOURCE_LEVEL) && !is_within(*levels, requested.level_dbm)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("the level must lie within {:g} to {:g} dBm", levels->min, levels->max),
                RFBENCH_SOURCE_LEVEL);
  }
  bool const was_on = tx_on;
  bool const value_changed = (has(RFBENCH_SOURCE_FREQUENCY) && std::abs(std::round(requested.frequency_hz) - tx_frequency_hz) > 0.5) ||
                             (has(RFBENCH_SOURCE_LEVEL) && std::abs(requested.level_dbm - tx_level_dbm) > 0.005);
  bool const wants_on = has(RFBENCH_SOURCE_OUTPUT) ? requested.output_on : tx_on;
  // the values are kept either way; they reach the device only while the output runs, and never before it is switched on
  if(has(RFBENCH_SOURCE_FREQUENCY)) {
    tx_frequency_hz = std::round(requested.frequency_hz);
  }
  if(has(RFBENCH_SOURCE_LEVEL)) {
    tx_level_dbm = std::round(requested.level_dbm * 100.0) / 100.0;
  }
  Result result;
  if(was_on && !wants_on) {
    result = outputs_off();
  } else if(wants_on && was_on && value_changed) {
    try {
      if(has(RFBENCH_SOURCE_FREQUENCY)) {
        tone_side = 1.0;
        if(!is_tone_side_valid()) {
          tone_side = -1.0;
        }
        if(!is_tone_side_valid()) {
          result = fail(RFBENCH_ERROR_INVALID_ARGUMENT, "no local oscillator within the device's transmit range puts the tone at this frequency",
                        RFBENCH_SOURCE_FREQUENCY);
        } else {
          tune_tx();
        }
      }
      if(has(RFBENCH_SOURCE_LEVEL) && result.has_value()) {
        set_tx_level();
      }
    } catch(std::exception const &error) {
      result = fail(RFBENCH_ERROR_DEVICE, std::string{"SoapySDR failed on the transmitter: "} + error.what());
    }
  } else if(wants_on && !was_on) {
    result = start_tx();
  }
  if(value_changed || wants_on != was_on) {
    ++settings.settings_generation; // a device that may have changed counts as changed
  }
  report(applied);
  return result;
}

/**
 * Tells whether a device that SoapyRemote serves is also found directly: the same driver and serial number.
 *
 * @param device the remote device's arguments
 * @param devices every enumerated device
 *
 * @return whether it is a duplicate
 */
[[nodiscard]] bool is_remote_duplicate(SoapySDR::Kwargs const &device, SoapySDR::KwargsList const &devices) {
  auto const remote_driver = device.find("remote:driver");
  auto const serial = device.find("serial");
  if(remote_driver == device.end() || serial == device.end() || serial->second.empty()) {
    return false;
  }
  return std::ranges::any_of(devices, [&](SoapySDR::Kwargs const &other) {
    return !other.contains("remote") && other.contains("driver") && other.at("driver") == remote_driver->second && other.contains("serial") &&
           other.at("serial") == serial->second;
  });
}

RfbenchStatus discover(RfbenchHost const *host, RfbenchDeviceFound found, void *context, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    SoapySDR::KwargsList const devices = SoapySDR::Device::enumerate();
    for(SoapySDR::Kwargs const &device : devices) {
      Arguments const arguments{device.begin(), device.end()};
      auto const value = [&](std::string const &key) { return arguments.contains(key) ? arguments.at(key) : std::string{}; };
      std::string const driver = value("driver");
      if(driver.empty() || std::ranges::contains(own_drivers, driver) || is_remote_duplicate(device, devices)) {
        continue;
      }
      std::string const address = rfbench::soapysdr::make_address(arguments);
      Profile const profile = load_profile(host, driver, "");
      std::string const vendor = profile.vendor.empty() ? driver : profile.vendor;
      std::string const model = !value("name").empty() ? value("name") : !value("device").empty() ? value("device") : driver;
      std::string const serial = value("serial");
      std::string const label = !value("label").empty() ? value("label") : address;
      RfbenchDeviceInfo const info{.struct_size = sizeof(RfbenchDeviceInfo),
                                   .reserved0 = 0,
                                   .address = address.c_str(),
                                   .vendor = vendor.c_str(),
                                   .model = model.c_str(),
                                   .serial = serial.c_str(),
                                   .label = label.c_str()};
      found(context, &info);
    }
    return {};
  });
}

RfbenchStatus open(RfbenchHost const *host, char const *address, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    auto opened = SoapyInstrument::open(host, address);
    if(!opened.has_value()) {
      return std::unexpected{opened.error()};
    }
    instrument->self = opened->release();
    instrument->ops = &rfbench::driver::instrument_ops<SoapyInstrument, RFBENCH_INSTRUMENT_CONCURRENT_READ>;
    return {};
  });
}

constexpr RfbenchDriver driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "soapy", .discover = discover, .open = open};
constexpr std::array<RfbenchDriver const *, 1> drivers{&driver};
constexpr RfbenchPlugin plugin{.struct_size = sizeof(RfbenchPlugin),
                               .revision = RFBENCH_PLUGIN_ABI_REVISION,
                               .name = "soapysdr",
                               .version = "0.0.1",
                               .drivers = drivers.data(),
                               .driver_count = static_cast<std::uint32_t>(drivers.size()),
                               .reserved0 = 0,
                               .shutdown = nullptr};

} // namespace

RFBENCH_PLUGIN_DEFINE_ENTRY {
  RFBENCH_PLUGIN_CHECK_HOST(host);
  return &plugin;
}
