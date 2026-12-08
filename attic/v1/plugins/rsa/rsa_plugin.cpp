// The Tektronix RSA driver for the RSA500A family, over the vendor library RSA_API: spectrum.v1 (SPECTRUM_), iq.v1 (IQSTREAM_), signal_source.v1 (the
// tracking generator) and device_settings.v1. The spectrum and the IQ stream exclude each other, so the instrument has two modes; an address is
// rsa:<serial>.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <expected>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "rfbench/driver.hpp"
#include "rfbench/plugin.h"

#include "rsa_api.hpp"

namespace {

namespace vendor = RSA_API;
using namespace std::chrono_literals;
using rfbench::driver::fail;
using rfbench::driver::Outcome;
using rfbench::driver::Result;
using rfbench::rsa::Api;

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr std::string_view driver_name = "rsa";
constexpr std::uint64_t spectrum_fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_VBW |
                                          RFBENCH_SPECTRUM_DETECTOR | RFBENCH_SPECTRUM_REFERENCE_LEVEL;
constexpr std::uint64_t iq_fields =
    RFBENCH_IQ_FREQUENCY | RFBENCH_IQ_SAMPLE_RATE | RFBENCH_IQ_BANDWIDTH | RFBENCH_IQ_REFERENCE_LEVEL | RFBENCH_IQ_FORMAT;
constexpr std::uint64_t source_fields = RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
// The reference level range of CONFIG_SetReferenceLevel and the attenuator's, which the vendor header does not give (RSA500A data sheet and
// measurement); the tracking generator's output range is the data sheet's too, and the library clamps below it and accepts above it.
constexpr RfbenchRange reference_level_range_dbm{.min = -130.0, .max = 30.0};
constexpr double max_attenuation_db = 51.0;
constexpr RfbenchRange tracking_generator_dbm{.min = -43.0, .max = -3.0};
// The IQ stream's bandwidth is 5/7 of its sample rate, which is the library's maximum bandwidth over 2^N times 7/5.
constexpr double bandwidth_per_rate = 5.0 / 7.0;
constexpr double impedance_ohm = 50.0;
constexpr double default_iq_bandwidth_hz = 10e6;
constexpr std::chrono::milliseconds wait_slice = 10ms; // between two looks at the abort flag while a trace is awaited
constexpr std::chrono::microseconds read_poll = 500us; // IQSTREAM_GetIQData does not wait: a read polls it
constexpr std::int64_t ns_per_s = 1'000'000'000;
constexpr std::array<char const *, 3> reference_choices{"internal", "external", nullptr};
constexpr std::array<char const *, 4> reference_choices_gnss{"internal", "external", "gnss", nullptr};
constexpr std::array<char const *, 7> window_choices{"kaiser", "mil_6db", "blackman_harris", "rectangle", "flat_top", "hann", nullptr};

// The detectors the library has; auto peak uses the first two traces.
constexpr std::array<std::pair<RfbenchDetector, vendor::SpectrumDetectors>, 4> detectors{
    {{RFBENCH_DETECTOR_PEAK, vendor::SpectrumDetector_PosPeak},
     {RFBENCH_DETECTOR_NEGATIVE_PEAK, vendor::SpectrumDetector_NegPeak},
     {RFBENCH_DETECTOR_SAMPLE, vendor::SpectrumDetector_Sample},
     {RFBENCH_DETECTOR_RMS, vendor::SpectrumDetector_AverageVRMS}}};

enum class Mode : std::uint8_t { spectrum, iq };

// A device the library found.
struct FoundDevice {
  int id;
  std::string serial;
  std::string model;
};

// The settings of device_settings.v1, in the order they are listed.
enum class Setting : std::uint8_t {
  preamp,
  attenuation_auto,
  attenuation_db,
  frequency_reference,
  window,
  gnss_antenna_power,
  over_temperature,
  warmed_up,
  alignment_needed
};

struct SettingEntry {
  Setting setting;
  char const *name;
  char const *label;
  char const *help;
  char const *unit;
  RfbenchValueType type;
  RfbenchRange range;
  std::uint32_t flags;
};

constexpr std::array<SettingEntry, 9> setting_entries{{
    {.setting = Setting::preamp,
     .name = "rsa.preamp",
     .label = "Preamp",
     .help = "The RF preamp; on it lowers the noise floor by about 20 dB, down to a reference level of -50 dBm.",
     .unit = "",
     .type = RFBENCH_VALUE_BOOL,
     .range = {nan, nan},
     .flags = 0},
    {.setting = Setting::attenuation_auto,
     .name = "rsa.attenuation_auto",
     .label = "Automatic attenuator",
     .help = "The analyzer picks the RF attenuator for the reference level.",
     .unit = "",
     .type = RFBENCH_VALUE_BOOL,
     .range = {nan, nan},
     .flags = 0},
    {.setting = Setting::attenuation_db,
     .name = "rsa.attenuation_db",
     .label = "Attenuator",
     .help = "The RF attenuator in whole decibels; it is used when the automatic one is off.",
     .unit = "dB",
     .type = RFBENCH_VALUE_INTEGER,
     .range = {0.0, max_attenuation_db},
     .flags = 0},
    {.setting = Setting::frequency_reference,
     .name = "rsa.frequency_reference",
     .label = "Frequency reference",
     .help = "The 10 MHz reference: the internal oscillator, the external input (it fails without a signal there) or the GNSS receiver.",
     .unit = "",
     .type = RFBENCH_VALUE_CHOICE,
     .range = {nan, nan},
     .flags = 0},
    {.setting = Setting::window,
     .name = "rsa.window",
     .label = "Spectrum window",
     .help = "The window of the spectrum's FFT; the RBW is that of this window.",
     .unit = "",
     .type = RFBENCH_VALUE_CHOICE,
     .range = {nan, nan},
     .flags = 0},
    {.setting = Setting::gnss_antenna_power,
     .name = "rsa.gnss_antenna_power",
     .label = "GNSS antenna power",
     .help = "The bias voltage at the GNSS antenna input for an active antenna.",
     .unit = "",
     .type = RFBENCH_VALUE_BOOL,
     .range = {nan, nan},
     .flags = RFBENCH_SETTING_OUTPUT},
    {.setting = Setting::over_temperature,
     .name = "rsa.over_temperature",
     .label = "Over temperature",
     .help = "The analyzer is too hot; the library gives no temperature.",
     .unit = "",
     .type = RFBENCH_VALUE_BOOL,
     .range = {nan, nan},
     .flags = RFBENCH_SETTING_READ_ONLY},
    {.setting = Setting::warmed_up,
     .name = "rsa.warmed_up",
     .label = "Warmed up",
     .help = "The analyzer reached its operating temperature.",
     .unit = "",
     .type = RFBENCH_VALUE_BOOL,
     .range = {nan, nan},
     .flags = RFBENCH_SETTING_READ_ONLY},
    {.setting = Setting::alignment_needed,
     .name = "rsa.alignment_needed",
     .label = "Alignment needed",
     .help = "The library asks for an alignment, which this driver never runs (it shifts the levels on Linux); the results are then not calibrated.",
     .unit = "",
     .type = RFBENCH_VALUE_BOOL,
     .range = {nan, nan},
     .flags = RFBENCH_SETTING_READ_ONLY},
}};

/**
 * Turns a status of the library into the ABI's.
 *
 * @param status what the library returned, not noError
 *
 * @return the status for the engine
 */
[[nodiscard]] RfbenchStatus status_of(vendor::ReturnStatus status) {
  switch(status) {
  case vendor::errorNotConnected:
  case vendor::errorDisconnectedDeviceRemoved:
    return RFBENCH_ERROR_DISCONNECTED;
  case vendor::errorParameter:
  case vendor::errorParameterTraceLength:
  case vendor::errorSpanIsLessThanRBW:
  case vendor::errorFrequencyOutOfRange:
  case vendor::errorStreamingInvalidParameters:
  case vendor::errorIQStreamBandwidthOutOfRange:
    return RFBENCH_ERROR_INVALID_ARGUMENT;
  default:
    return RFBENCH_ERROR_DEVICE;
  }
}

/**
 * Names the setting of a spectrum request that a refused SPECTRUM_SetSettings concerns.
 *
 * @param status what the library returned
 *
 * @return the fields bit, 0 when the status names none
 */
[[nodiscard]] std::uint64_t spectrum_field_of(vendor::ReturnStatus status) {
  switch(status) {
  case vendor::errorParameterTraceLength:
    return RFBENCH_SPECTRUM_POINTS;
  case vendor::errorSpanIsLessThanRBW:
    return RFBENCH_SPECTRUM_RBW;
  case vendor::errorFrequencyOutOfRange:
    return RFBENCH_SPECTRUM_FREQUENCY;
  default:
    return 0;
  }
}

/**
 * Logs through the engine's host.
 *
 * @param host the engine's services, may be nullptr
 * @param level the severity
 * @param message the text
 */
void log(RfbenchHost const *host, RfbenchLogLevel level, std::string const &message) {
  if(host != nullptr && host->struct_size >= RFBENCH_PLUGIN_HOST_HAS_LOG && host->log != nullptr) {
    host->log(host->context, level, message.c_str());
  }
}

// The device this process has claimed or connected: the library takes one connection per process, and a search while connected is not known to be
// safe, so discovery reports a claimed device from memory.
struct Claim {
  std::mutex mutex;
  std::optional<FoundDevice> device;
};

/**
 * Gives the process-wide claim.
 *
 * @return the claim
 */
[[nodiscard]] Claim &claim() {
  static Claim instance;
  return instance;
}

/**
 * Searches for analyzers.
 *
 * @param api the library's functions
 *
 * @return the analyzers found, or why the search failed
 */
[[nodiscard]] std::expected<std::vector<FoundDevice>, std::string> search(Api const &api) {
  int count = 0;
  // DEVICE_Search takes C arrays (char[][N] for the strings)
  // NOLINTBEGIN(cppcoreguidelines-avoid-c-arrays,hicpp-avoid-c-arrays,modernize-avoid-c-arrays)
  std::array<int, vendor::DEVSRCH_MAX_NUM_DEVICES> ids{};
  char serials[vendor::DEVSRCH_MAX_NUM_DEVICES][vendor::DEVSRCH_SERIAL_MAX_STRLEN] = {};
  char types[vendor::DEVSRCH_MAX_NUM_DEVICES][vendor::DEVSRCH_TYPE_MAX_STRLEN] = {};
  // NOLINTEND(cppcoreguidelines-avoid-c-arrays,hicpp-avoid-c-arrays,modernize-avoid-c-arrays)
  if(auto const status = api.DEVICE_Search(&count, ids.data(), serials, types); status != vendor::noError) {
    return std::unexpected{std::string{"DEVICE_Search: "} + api.DEVICE_GetErrorString(status)};
  }
  std::vector<FoundDevice> found;
  for(int index = 0; index < count && index < vendor::DEVSRCH_MAX_NUM_DEVICES; ++index) {
    auto const at = static_cast<std::size_t>(index);
    found.push_back(
        {.id = ids.at(at), .serial = serials[at], .model = types[at]}); // NOLINT(cppcoreguidelines-pro-bounds-constant-array-index): bounded above
  }
  return found;
}

// An open RSA.
class Rsa {
public:
  /**
   * Connects to an analyzer and makes the instrument: the configuration goes back to the preset, the outputs are off and the limits are read.
   *
   * @param host the engine's services
   * @param api the library's functions
   * @param device the analyzer, which the process has claimed
   *
   * @return the instrument, or why the analyzer cannot be used
   */
  [[nodiscard]] static Outcome<std::unique_ptr<Rsa>> make(RfbenchHost const *host, Api const &api, FoundDevice const &device);

  /**
   * Makes the object of a connected analyzer; make() fills the rest.
   *
   * @param host the engine's services
   * @param api the library's functions
   * @param device the analyzer
   */
  Rsa(RfbenchHost const *host, Api const &api, FoundDevice device);
  Rsa(Rsa const &) = delete;
  Rsa &operator=(Rsa const &) = delete;
  Rsa(Rsa &&) = delete;
  Rsa &operator=(Rsa &&) = delete;

  /** Stops the acquisition, switches the outputs off, goes back to the internal reference and disconnects (about 4 s). */
  ~Rsa();

  /**
   * Fills the identity.
   *
   * @param identity the structure to fill
   *
   * @return success
   */
  Result identity(RfbenchIdentity &identity) const;

  /**
   * Tells the number of capability instances.
   *
   * @return spectrum, IQ, the tracking generator when the analyzer has it, and the settings
   */
  [[nodiscard]] std::uint32_t capability_count() const noexcept;

  /**
   * Fills the info of one instance; the spectrum and the IQ stream are active in their mode, the others always.
   *
   * @param index the instance's number
   * @param info the structure to fill
   *
   * @return success, or INVALID_ARGUMENT for an index the instrument does not have
   */
  [[nodiscard]] Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info);

  /**
   * Returns one instance: the instrument as its own self, with the instance's table.
   *
   * @param index the instance's number
   *
   * @return the instance, with both members null for an index the instrument does not have
   */
  [[nodiscard]] RfbenchCapability capability_ops(std::uint32_t index) noexcept;

  /** Ends the call that runs: a wait for a trace, a read of IQ samples; a call into the library that hangs cannot be ended. */
  void abort() noexcept;

  /**
   * Switches the tracking generator and the GNSS antenna power off, in either mode.
   *
   * @return success, or why the library did not take it
   */
  Result outputs_off();

  /**
   * Fills the spectrum limits.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  Result limits(RfbenchSpectrumLimits &limits) const;

  /**
   * Applies the requested spectrum groups, switching to the spectrum mode, and reads the settings back.
   *
   * @param requested the groups to change
   * @param applied the settings of the instrument now
   *
   * @return success, WRONG_MODE for a read in the IQ mode, or why the request was refused
   */
  Result configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied);

  /**
   * Takes one trace: starts an acquisition, waits for it in slices that look at the abort flag and reads the traces. A timeout leaves the
   * acquisition running, and the next call waits for it.
   *
   * @param timeout_ns how long to wait
   * @param trace the trace to fill
   * @param applied the settings the trace was taken with
   *
   * @return success, TIMEOUT, ABORTED, WRONG_MODE in the IQ mode, or BUFFER_TOO_SMALL with the points needed
   */
  Result acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied);

  /**
   * Fills the IQ limits.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  Result limits(RfbenchIqLimits &limits) const;

  /**
   * Applies the requested IQ groups, switching to the IQ mode, restarts a running stream and reads the settings back.
   *
   * @param requested the groups to change
   * @param applied the settings of the instrument now
   *
   * @return success, WRONG_MODE for a read in the spectrum mode, or why the request was refused
   */
  Result configure(RfbenchIqSettings const &requested, RfbenchIqSettings &applied);

  /**
   * Starts the IQ stream.
   *
   * @return success, or WRONG_MODE in the spectrum mode
   */
  Result start();

  /**
   * Starts the spectrum sweep: the engine's call of its own for the sweep start, with the time a call gets. Starting a running
   * sweep does nothing.
   *
   * @return success, WRONG_MODE in the IQ mode, or why the library refuses to run
   */
  Result start_spectrum();

  /**
   * Reads the next samples: the blocks of the library are whole, so a block is handed out in as many reads as the buffer needs.
   *
   * @param timeout_ns how long to wait for the first sample
   * @param block the block to fill
   *
   * @return success, TIMEOUT, ABORTED, or INVALID_ARGUMENT when the stream is not started
   */
  Result read(std::int64_t timeout_ns, RfbenchIqBlock &block);

  /** Stops the IQ stream. */
  void stop();

  /**
   * Fills the tracking generator limits.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  Result limits(RfbenchSignalSourceLimits &limits) const;

  /**
   * Applies the requested tracking generator groups. The level can be set only while the output is on, so a level asked for while it is off is
   * kept and set when it goes on.
   *
   * @param requested the groups to change
   * @param applied the settings of the generator now
   *
   * @return success, or why the request was refused
   */
  Result configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied);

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
   * Reads a device setting from the library.
   *
   * @param name the setting's name
   * @param value the value to fill
   *
   * @return success, UNSUPPORTED for a name the instrument does not have, or why the library failed
   */
  Result get(std::string_view name, RfbenchValue &value);

  /**
   * Sets a device setting; the acquisition stops for it and a running IQ stream starts again.
   *
   * @param name the setting's name
   * @param requested the new value
   * @param applied the value the library has afterwards
   *
   * @return success, or why the value was refused
   */
  Result set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied);

private:
  // The settings that decide whether a configure changed anything.
  struct Snapshot {
    double center_hz;
    double reference_level_dbm;
    double span_hz;
    double rbw_hz;
    double vbw_hz;
    double iq_rate_hz;
    double iq_bandwidth_limits_hz;
    int points;
    bool vbw_on;
    int window;
    RfbenchDetector detector;
    bool operator==(Snapshot const &) const = default;
  };

  struct Instance {
    char const *id;
    char const *name;
    void const *ops;
    std::optional<Mode> mode; // the mode in which it is active, empty for every mode
  };

  /**
   * Turns a status of the library into a failure.
   *
   * @param status what the library returned
   * @param what the function's name
   * @param field the fields bit of the setting concerned, 0 when none
   *
   * @return success, or the failure that names the function, the library's text and the code
   */
  [[nodiscard]] Result check(vendor::ReturnStatus status, char const *what, std::uint64_t field = 0) const;

  /**
   * Reads the library's state into the members: the center, the reference level, the spectrum settings and the IQ parameters.
   *
   * @return success, or why a call failed
   */
  [[nodiscard]] Result read_back();

  /**
   * Takes what decides whether a configure changed anything.
   *
   * @return the snapshot of the members
   */
  [[nodiscard]] Snapshot snapshot() const;

  /** Stops the IQ stream and the acquisition and forgets what they delivered; the library changes settings only when it is stopped. */
  void halt();

  /**
   * Starts the IQ stream again after a change.
   *
   * @param was_running whether the IQ stream ran before halt()
   *
   * @return success, or why the stream does not start
   */
  [[nodiscard]] Result resume(bool was_running);

  /**
   * Starts the library's IQ stream with the settings it has.
   *
   * @return success, or why it does not start
   */
  [[nodiscard]] Result start_stream();

  /**
   * Enables the spectrum and runs the device; starting a running sweep does nothing. acquire calls it too, for a sweep the
   * engine did not start in a call of its own.
   *
   * @return success, or why the library refuses to run
   */
  [[nodiscard]] Result start_sweep();

  /**
   * Switches to a mode: stops what runs, leaves the spectrum measurement, and tells the engine.
   *
   * @param next the mode
   *
   * @return success
   */
  [[nodiscard]] Result enter(Mode next);

  /**
   * Fills the spectrum settings from the members.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSpectrumSettings &applied) const;

  /**
   * Fills the IQ settings from the members.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchIqSettings &applied) const;

  /**
   * Fills the tracking generator settings from the members.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSignalSourceSettings &applied) const;

  /**
   * Checks and applies a spectrum request.
   *
   * @param requested the groups to change
   *
   * @return success, or why the request was refused
   */
  [[nodiscard]] Result apply(RfbenchSpectrumSettings const &requested);

  /**
   * Checks and applies an IQ request.
   *
   * @param requested the groups to change
   *
   * @return success, or why the request was refused
   */
  [[nodiscard]] Result apply(RfbenchIqSettings const &requested);

  /**
   * Selects the detector of the first trace, and the second one's negative peaks for auto peak.
   *
   * @param detector the detector
   *
   * @return success, or why the library refused it
   */
  [[nodiscard]] Result apply_detector(RfbenchDetector detector);

  /**
   * Changes a device setting, with the acquisition stopped.
   *
   * @param setting the setting
   * @param value the new value, of the setting's type
   *
   * @return success, or why the value was refused
   */
  [[nodiscard]] Result apply_setting(Setting setting, RfbenchValue const &value);

  /**
   * Reads a device setting.
   *
   * @param setting the setting
   * @param value the value to fill
   *
   * @return success, or why the library failed
   */
  [[nodiscard]] Result read_setting(Setting setting, RfbenchValue &value);

  /**
   * Switches the GNSS antenna power; on needs the receiver enabled.
   *
   * @param on whether the bias voltage is on
   *
   * @return success, or why the library refused it
   */
  [[nodiscard]] Result set_gnss_power(bool on);

  /**
   * Tells where the library's time comes from, as the timestamps' source.
   *
   * @return the source
   */
  [[nodiscard]] RfbenchTimeSource read_time_source() const;

  /**
   * Converts a timestamp counter value into UTC.
   *
   * @param ticks the counter
   *
   * @return the time, with the source of the library's reference time
   */
  [[nodiscard]] Outcome<RfbenchTimestamp> time_of(std::uint64_t ticks) const;

  /**
   * Reads whether the library asks for an alignment.
   *
   * @return the calibration of the results: INSTRUMENT, or RELATIVE when an alignment is needed (the driver never runs one)
   */
  [[nodiscard]] RfbenchCalibration read_calibration() const;

  /**
   * Fetches the next block of the IQ stream when the last one is used up.
   *
   * @return success, also when no block is ready, or why the library failed
   */
  [[nodiscard]] Result fetch_block();

  /**
   * Takes the library's note about a delivered block: its place in the counters, its gap and its overrange.
   *
   * @param pairs the pairs the library delivered
   * @param info what it reported with them
   *
   * @return success
   */
  [[nodiscard]] Result note_fetched(int pairs, vendor::IQSTRMIQINFO const &info);

  /**
   * Lists the nearest sample rate of the library's to a requested one.
   *
   * @param rate_hz the request
   *
   * @return the sample rate, the maximum over 2^N
   */
  [[nodiscard]] double nearest_rate_hz(double rate_hz) const;

  RfbenchHost const *host;
  Api const &api;
  FoundDevice device;
  std::string firmware;
  std::string options;
  bool has_tracking_generator = false;
  bool has_gnss = false;
  RfbenchRange frequency_hz{};
  vendor::Spectrum_Limits spectrum_limits{};
  RfbenchRange iq_bandwidth_limits_hz{};
  std::uint64_t tick_rate_hz = 0;
  std::vector<Instance> instances;
  std::vector<Setting> settings;
  std::array<char const *, 5> all_ids{};
  std::array<char const *, 5> spectrum_ids{};
  std::array<char const *, 5> iq_ids{};

  rfbench::driver::AbortGate gate;
  Mode mode = Mode::spectrum;
  std::uint64_t generation = 1;
  bool connected = false;
  double center_hz = nan;
  double reference_level_dbm = nan;
  vendor::Spectrum_Settings spectrum{};
  RfbenchDetector detector = RFBENCH_DETECTOR_PEAK;
  vendor::FREQREF_SOURCE reference_source = vendor::FRS_INTERNAL;
  double iq_rate_hz = nan;
  double iq_bandwidth_hz = nan;
  bool tg_on = false;
  double tg_level_dbm = nan;
  bool gnss_power = false;

  bool spectrum_running = false; // DEVICE_Run for the spectrum
  bool pending = false;          // an acquisition is started and not collected
  std::vector<float> held;       // the traces of a collected acquisition that did not fit, per channel
  std::uint32_t held_channels = 0;
  std::size_t held_points = 0; // the points per channel held holds, so a settings change while held drops it
  bool iq_running = false;
  std::vector<float> block;      // the library's block, interleaved I and Q in volts into 50 ohm
  std::size_t block_pairs = 0;   // the pairs of the last block
  std::size_t unread_pairs = 0;  // the pairs of it not handed out yet
  std::uint64_t block_ticks = 0; // the timestamp counter at the block's first pair
  std::uint64_t next_ticks = 0;  // where the counter stands after the block
  std::uint64_t next_sample = 0; // the index of the next sample handed out
  bool lost_samples = false;     // the library reported a gap before the block
  bool block_overrange = false;
  RfbenchCalibration iq_calibration = RFBENCH_CALIBRATION_INSTRUMENT;
  RfbenchTimeSource time_source = RFBENCH_TIME_UNKNOWN;
};

inline void Rsa::abort() noexcept { gate.abort(); }

Rsa::Rsa(RfbenchHost const *host, Api const &api, FoundDevice device) : host{host}, api{api}, device{std::move(device)} {}

Result Rsa::check(vendor::ReturnStatus status, char const *what, std::uint64_t field) const {
  if(status == vendor::noError) {
    return {};
  }
  return fail(status_of(status), fmt::format("RSA {} failed: {} ({})", what, api.DEVICE_GetErrorString(status), static_cast<int>(status)), field);
}

Outcome<std::unique_ptr<Rsa>> Rsa::make(RfbenchHost const *host, Api const &api, FoundDevice const &device) {
  if(auto const status = api.DEVICE_Connect(device.id); status != vendor::noError) {
    return fail(status_of(status), fmt::format("RSA DEVICE_Connect failed: {} ({})", api.DEVICE_GetErrorString(status), static_cast<int>(status)));
  }
  auto instrument = std::make_unique<Rsa>(host, api, device);
  instrument->connected = true; // from here on the destructor disconnects
  auto const fact = [&](auto &&call, bool &value) {
    bool flag = false;
    value = call(&flag) == vendor::noError && flag;
  };
  // never ALIGN_RunAlignment: on Linux it shifts every level by several dB until the USB cable is replugged
  Result ready = instrument->check(api.CONFIG_Preset(), "CONFIG_Preset");
  if(ready.has_value()) {
    fact(api.TRKGEN_GetHwInstalled, instrument->has_tracking_generator);
    fact(api.GNSS_GetHwInstalled, instrument->has_gnss);
    ready = instrument->outputs_off();
  }
  vendor::DEVICE_INFO info{};
  if(ready.has_value()) {
    ready = instrument->check(api.DEVICE_GetInfo(&info), "DEVICE_GetInfo");
  }
  if(ready.has_value()) {
    ready = instrument->check(api.CONFIG_GetMinCenterFreq(&instrument->frequency_hz.min), "CONFIG_GetMinCenterFreq");
  }
  if(ready.has_value()) {
    ready = instrument->check(api.CONFIG_GetMaxCenterFreq(&instrument->frequency_hz.max), "CONFIG_GetMaxCenterFreq");
  }
  if(ready.has_value()) {
    ready = instrument->check(api.SPECTRUM_GetLimits(&instrument->spectrum_limits), "SPECTRUM_GetLimits");
  }
  if(ready.has_value()) {
    ready = instrument->check(api.IQSTREAM_GetMinAcqBandwidth(&instrument->iq_bandwidth_limits_hz.min), "IQSTREAM_GetMinAcqBandwidth");
  }
  if(ready.has_value()) {
    ready = instrument->check(api.IQSTREAM_GetMaxAcqBandwidth(&instrument->iq_bandwidth_limits_hz.max), "IQSTREAM_GetMaxAcqBandwidth");
  }
  if(ready.has_value()) {
    ready = instrument->check(api.REFTIME_GetTimestampRate(&instrument->tick_rate_hz), "REFTIME_GetTimestampRate");
  }
  if(ready.has_value() && instrument->tick_rate_hz == 0) {
    ready = fail(RFBENCH_ERROR_DEVICE, "RSA REFTIME_GetTimestampRate returned 0");
  }
  // the spectrum starts as the library's defaults with one trace of positive peaks; the IQ stream goes to the client as float
  if(ready.has_value()) {
    ready = instrument->check(api.SPECTRUM_SetDefault(), "SPECTRUM_SetDefault");
  }
  if(ready.has_value()) {
    ready = instrument->apply_detector(RFBENCH_DETECTOR_PEAK);
  }
  if(ready.has_value()) {
    ready = instrument->check(api.IQSTREAM_SetOutputConfiguration(vendor::IQSOD_CLIENT, vendor::IQSODT_SINGLE), "IQSTREAM_SetOutputConfiguration");
  }
  if(ready.has_value()) {
    ready = instrument->check(api.IQSTREAM_SetAcqBandwidth(default_iq_bandwidth_hz), "IQSTREAM_SetAcqBandwidth");
  }
  if(ready.has_value()) {
    ready = instrument->read_back();
  }
  if(!ready.has_value()) {
    return std::unexpected{ready.error()}; // the destructor of the instrument disconnects
  }
  instrument->firmware = fmt::format("{} (FPGA {}, hardware {})", info.fwVersion, info.fpgaVersion, info.hwVersion);
  instrument->options = std::string{instrument->has_tracking_generator ? "tracking generator" : ""} +
                        (instrument->has_tracking_generator && instrument->has_gnss ? ", " : "") + (instrument->has_gnss ? "GNSS receiver" : "");
  instrument->instances = {{RFBENCH_SPECTRUM_V1, "spectrum", &rfbench::driver::spectrum_v1<Rsa>, Mode::spectrum},
                           {RFBENCH_IQ_V1, "iq", &rfbench::driver::iq_v1<Rsa>, Mode::iq}};
  if(instrument->has_tracking_generator) {
    instrument->instances.push_back({RFBENCH_SIGNAL_SOURCE_V1, "tracking_generator", &rfbench::driver::signal_source_v1<Rsa>, std::nullopt});
  }
  instrument->instances.push_back({RFBENCH_DEVICE_SETTINGS_V1, "settings", &rfbench::driver::device_settings_v1<Rsa>, std::nullopt});
  std::size_t all = 0;
  std::size_t in_spectrum = 0;
  std::size_t in_iq = 0;
  for(Instance const &instance : instrument->instances) {
    instrument->all_ids.at(all++) = instance.id;
    if(!instance.mode.has_value() || *instance.mode == Mode::spectrum) {
      instrument->spectrum_ids.at(in_spectrum++) = instance.id;
    }
    if(!instance.mode.has_value() || *instance.mode == Mode::iq) {
      instrument->iq_ids.at(in_iq++) = instance.id;
    }
  }
  for(SettingEntry const &entry : setting_entries) {
    if(entry.setting != Setting::gnss_antenna_power || instrument->has_gnss) {
      instrument->settings.push_back(entry.setting);
    }
  }
  return instrument;
}

Rsa::~Rsa() {
  if(connected) {
    halt();
    std::ignore = outputs_off(); // the destructor cannot report, and the library's disconnect follows anyway
    if(reference_source != vendor::FRS_INTERNAL) {
      std::ignore = api.CONFIG_SetFrequencyReferenceSource(vendor::FRS_INTERNAL); // as a new device expects it
    }
    std::ignore = api.DEVICE_Disconnect(); // takes about 4 s
  }
  std::scoped_lock const lock{claim().mutex};
  claim().device.reset();
}

Result Rsa::identity(RfbenchIdentity &identity) const {
  identity.vendor = "Tektronix";
  identity.model = device.model.c_str();
  identity.serial = device.serial.c_str();
  identity.firmware = firmware.c_str();
  identity.options = options.c_str();
  identity.capabilities = all_ids.data();
  identity.active_capabilities = mode == Mode::spectrum ? spectrum_ids.data() : iq_ids.data();
  return {};
}

std::uint32_t Rsa::capability_count() const noexcept { return static_cast<std::uint32_t>(instances.size()); }

Result Rsa::capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) {
  if(index >= instances.size()) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("the RSA has {} capability instances", instances.size()));
  }
  Instance const &instance = instances[index];
  info.index = 0;
  info.id = instance.id;
  info.name = instance.name;
  info.flags = !instance.mode.has_value() || *instance.mode == mode ? RFBENCH_CAPABILITY_ACTIVE : 0U;
  return {};
}

RfbenchCapability Rsa::capability_ops(std::uint32_t index) noexcept {
  if(index >= instances.size()) {
    return {};
  }
  return {.self = this, .ops = instances[index].ops};
}

void Rsa::halt() {
  bool const was_streaming = iq_running;
  if(iq_running) {
    std::ignore = api.IQSTREAM_Stop(); // the next start reports a library that is gone
    iq_running = false;
  }
  if(spectrum_running || was_streaming) {
    std::ignore = api.DEVICE_Stop();
    spectrum_running = false;
  }
  pending = false;
  held.clear();
  block_pairs = 0;
  unread_pairs = 0;
}

Result Rsa::resume(bool was_running) {
  if(!was_running) {
    return {};
  }
  ++generation;
  return start_stream();
}

Result Rsa::start_stream() {
  // the smallest block the library allows, which it delivers whole and which depends on the rate: a large one at a low rate arrives in bursts. The
  // size is asked for again at every start, because a change of the bandwidth gives it back its default.
  int pairs = 0;
  if(Result const sized = check(api.IQSTREAM_SetIQDataBufferSize(1), "IQSTREAM_SetIQDataBufferSize"); !sized.has_value()) {
    return sized;
  }
  if(Result const sized = check(api.IQSTREAM_GetIQDataBufferSize(&pairs), "IQSTREAM_GetIQDataBufferSize"); !sized.has_value()) {
    return sized;
  }
  if(pairs <= 0) {
    return fail(RFBENCH_ERROR_DEVICE, fmt::format("RSA IQSTREAM_GetIQDataBufferSize returned {} pairs", pairs));
  }
  block.assign(2 * static_cast<std::size_t>(pairs), 0.0F);
  api.IQSTREAM_ClearAcqStatus();
  if(Result const run = check(api.DEVICE_Run(), "DEVICE_Run"); !run.has_value()) {
    return run;
  }
  if(Result const started = check(api.IQSTREAM_Start(), "IQSTREAM_Start"); !started.has_value()) {
    std::ignore = api.DEVICE_Stop(); // back to the stopped device the next change needs
    return started;
  }
  iq_running = true;
  lost_samples = false;
  block_pairs = 0;
  unread_pairs = 0;
  time_source = read_time_source();
  iq_calibration = read_calibration();
  return {};
}

Result Rsa::start_sweep() {
  if(spectrum_running) {
    return {};
  }
  if(Result const enabled = check(api.SPECTRUM_SetEnable(true), "SPECTRUM_SetEnable"); !enabled.has_value()) {
    return enabled;
  }
  if(Result const run = check(api.DEVICE_Run(), "DEVICE_Run"); !run.has_value()) {
    return run;
  }
  spectrum_running = true;
  return {};
}

Result Rsa::enter(Mode next) {
  if(next == mode) {
    return {};
  }
  halt();
  if(mode == Mode::spectrum) {
    std::ignore = api.SPECTRUM_SetEnable(false); // the library does not run a spectrum measurement beside the IQ stream
  }
  mode = next;
  ++generation;
  log(host, RFBENCH_LOG_DEBUG, next == Mode::spectrum ? "RSA: spectrum mode" : "RSA: IQ mode");
  if(host != nullptr && host->event != nullptr) {
    host->event(host->context, RFBENCH_EVENT_MODE_CHANGED, nullptr, 0, next == Mode::spectrum ? "spectrum" : "iq");
  }
  return {};
}

Rsa::Snapshot Rsa::snapshot() const {
  return {.center_hz = center_hz,
          .reference_level_dbm = reference_level_dbm,
          .span_hz = spectrum.span,
          .rbw_hz = spectrum.actualRBW,
          .vbw_hz = spectrum.vbw,
          .iq_rate_hz = iq_rate_hz,
          .iq_bandwidth_limits_hz = iq_bandwidth_hz,
          .points = spectrum.traceLength,
          .vbw_on = spectrum.enableVBW,
          .window = static_cast<int>(spectrum.window),
          .detector = detector};
}

Result Rsa::read_back() {
  if(Result const read = check(api.CONFIG_GetCenterFreq(&center_hz), "CONFIG_GetCenterFreq"); !read.has_value()) {
    return read;
  }
  if(Result const read = check(api.CONFIG_GetReferenceLevel(&reference_level_dbm), "CONFIG_GetReferenceLevel"); !read.has_value()) {
    return read;
  }
  if(Result const read = check(api.SPECTRUM_GetSettings(&spectrum), "SPECTRUM_GetSettings"); !read.has_value()) {
    return read;
  }
  if(Result const read = check(api.CONFIG_GetFrequencyReferenceSource(&reference_source), "CONFIG_GetFrequencyReferenceSource"); !read.has_value()) {
    return read;
  }
  return check(api.IQSTREAM_GetAcqParameters(&iq_bandwidth_hz, &iq_rate_hz), "IQSTREAM_GetAcqParameters");
}

RfbenchTimeSource Rsa::read_time_source() const {
  vendor::REFTIME_SRC source = vendor::RTSRC_NONE;
  if(api.REFTIME_GetReferenceTimeSource(&source) != vendor::noError) {
    return RFBENCH_TIME_UNKNOWN;
  }
  switch(source) {
  case vendor::RTSRC_GNSS:
    return RFBENCH_TIME_GNSS;
  case vendor::RTSRC_SYSTEM:
  case vendor::RTSRC_USER:
    return RFBENCH_TIME_INSTRUMENT; // the counter of the instrument, mapped to UTC by a reference time that was set once
  case vendor::RTSRC_NONE:
    break;
  }
  return RFBENCH_TIME_UNKNOWN;
}

Outcome<RfbenchTimestamp> Rsa::time_of(std::uint64_t ticks) const {
  std::time_t seconds = 0;
  std::uint64_t nanoseconds = 0;
  if(Result const read = check(api.REFTIME_GetTimeFromTimestamp(ticks, &seconds, &nanoseconds), "REFTIME_GetTimeFromTimestamp"); !read.has_value()) {
    return std::unexpected{read.error()};
  }
  return RfbenchTimestamp{.ns = (static_cast<std::int64_t>(seconds) * ns_per_s) + static_cast<std::int64_t>(nanoseconds),
                          .fs = 0,
                          .source = static_cast<std::uint32_t>(time_source)};
}

RfbenchCalibration Rsa::read_calibration() const {
  bool needed = false;
  // a library that does not answer is not called calibrated either
  return api.ALIGN_GetAlignmentNeeded(&needed) == vendor::noError && !needed ? RFBENCH_CALIBRATION_INSTRUMENT : RFBENCH_CALIBRATION_RELATIVE;
}

Result Rsa::outputs_off() {
  Result result;
  if(has_tracking_generator) {
    result = check(api.TRKGEN_SetEnable(false), "TRKGEN_SetEnable");
    tg_on = tg_on && !result.has_value(); // a refusal leaves it as it was
  }
  if(Result const gnss = has_gnss ? set_gnss_power(false) : Result{}; result.has_value() && !gnss.has_value()) {
    result = gnss;
  }
  return result;
}

Result Rsa::set_gnss_power(bool on) {
  if(on) {
    if(Result const enabled = check(api.GNSS_SetEnable(true), "GNSS_SetEnable"); !enabled.has_value()) {
      return enabled;
    }
  }
  auto const status = api.GNSS_SetAntennaPower(on);
  if(!on && status == vendor::errorGNSSNotEnabled) {
    gnss_power = false; // a receiver that is not enabled has no bias voltage
    return {};
  }
  Result const result = check(status, "GNSS_SetAntennaPower");
  gnss_power = on && result.has_value();
  if(!on && result.has_value() && reference_source != vendor::FRS_GNSS) {
    std::ignore = api.GNSS_SetEnable(false); // the receiver runs only for the reference or the antenna
  }
  return result;
}

Result Rsa::limits(RfbenchSpectrumLimits &limits) const {
  limits.fields = spectrum_fields;
  limits.frequency_hz = frequency_hz;
  limits.span_hz = {.min = spectrum_limits.minSpan, .max = spectrum_limits.maxSpan};
  limits.points = {.min = static_cast<double>(spectrum_limits.minTraceLength), .max = static_cast<double>(spectrum_limits.maxTraceLength)};
  limits.rbw_hz = {.min = spectrum_limits.minRBW, .max = spectrum_limits.maxRBW};
  limits.vbw_hz = {.min = spectrum_limits.minVBW, .max = spectrum_limits.maxVBW};
  limits.reference_level_dbm = reference_level_range_dbm;
  limits.rbw_enbw_ratio = nan; // it depends on the window, and the library does not say
  for(auto const &[detector_id, vendor_detector] : detectors) {
    limits.detectors |= 1U << detector_id;
  }
  limits.detectors |= 1U << RFBENCH_DETECTOR_AUTO_PEAK;
  limits.trace_modes = 1U << RFBENCH_TRACE_CLEAR_WRITE;
  limits.triggers = 1U << RFBENCH_TRIGGER_SOURCE_CHANNEL; // free-running trace; the RSA does not arm on a trigger yet (plan §2.1)
  limits.frequency_references = 1U << RFBENCH_REFERENCE_INTERNAL;
  limits.unit = RFBENCH_UNIT_DBM;
  return {};
}

void Rsa::report(RfbenchSpectrumSettings &applied) const {
  applied.fields = spectrum_fields;
  applied.center_hz = center_hz;
  applied.span_hz = spectrum.span;
  applied.points = static_cast<std::uint32_t>(spectrum.traceLength);
  applied.rbw_hz = spectrum.actualRBW;
  applied.rbw_auto = false;
  applied.vbw_hz = spectrum.enableVBW ? spectrum.actualVBW : nan;
  applied.vbw_auto = !spectrum.enableVBW;
  applied.detector = detector;
  applied.trace_mode = RFBENCH_TRACE_CLEAR_WRITE;
  applied.reference_level_dbm = reference_level_dbm;
  applied.settings_generation = generation;
}

Result Rsa::configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied) {
  rfbench::driver::AbortGate::Call const call{gate};
  report(applied);
  Snapshot const before = snapshot();
  Result result = apply(requested);
  if(Result const read = requested.fields != 0 ? read_back() : Result{}; result.has_value() && !read.has_value()) {
    result = read;
  }
  generation += !(snapshot() == before) ? 1U : 0U;
  report(applied);
  return result;
}

Result Rsa::apply_detector(RfbenchDetector next) {
  auto const found = std::ranges::find(detectors, next, &std::pair<RfbenchDetector, vendor::SpectrumDetectors>::first);
  bool const auto_peak = next == RFBENCH_DETECTOR_AUTO_PEAK;
  if(!auto_peak && found == detectors.end()) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the detector is peak, negative peak, sample, RMS or auto peak", RFBENCH_SPECTRUM_DETECTOR);
  }
  auto const first = auto_peak ? vendor::SpectrumDetector_PosPeak : found->second;
  for(Result const &set : {check(api.SPECTRUM_SetTraceType(vendor::SpectrumTrace1, true, first), "SPECTRUM_SetTraceType", RFBENCH_SPECTRUM_DETECTOR),
                           check(api.SPECTRUM_SetTraceType(vendor::SpectrumTrace2, auto_peak, vendor::SpectrumDetector_NegPeak),
                                 "SPECTRUM_SetTraceType", RFBENCH_SPECTRUM_DETECTOR),
                           check(api.SPECTRUM_SetTraceType(vendor::SpectrumTrace3, false, vendor::SpectrumDetector_AverageVRMS),
                                 "SPECTRUM_SetTraceType", RFBENCH_SPECTRUM_DETECTOR)}) {
    if(!set.has_value()) {
      return set;
    }
  }
  detector = next;
  return {};
}

Result Rsa::apply(RfbenchSpectrumSettings const &requested) {
  if(requested.fields == 0) {
    return mode == Mode::spectrum ? Result{} : fail(RFBENCH_ERROR_WRONG_MODE, "the RSA streams IQ now");
  }
  if(std::uint64_t const unknown = requested.fields & ~spectrum_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the RSA's spectrum does not have this setting", unknown & -unknown);
  }
  auto const has = [&](RfbenchSpectrumField field) { return (requested.fields & field) != 0; };
  // the comparisons are written so that NaN fails them
  auto const within = [](double value, double low, double high) { return low <= value && value <= high; };
  if(has(RFBENCH_SPECTRUM_FREQUENCY) && !(within(requested.center_hz, frequency_hz.min, frequency_hz.max) &&
                                          within(requested.span_hz, spectrum_limits.minSpan, spectrum_limits.maxSpan))) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                fmt::format("the center frequency must be {:g} to {:g} Hz and the span {:g} to {:g} Hz", frequency_hz.min, frequency_hz.max,
                            spectrum_limits.minSpan, spectrum_limits.maxSpan),
                RFBENCH_SPECTRUM_FREQUENCY);
  }
  if(has(RFBENCH_SPECTRUM_POINTS) &&
     !(within(requested.points, spectrum_limits.minTraceLength, spectrum_limits.maxTraceLength) && requested.points % 2 == 1)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                fmt::format("the points must be odd, {} to {}", spectrum_limits.minTraceLength, spectrum_limits.maxTraceLength),
                RFBENCH_SPECTRUM_POINTS);
  }
  if(has(RFBENCH_SPECTRUM_RBW) && (requested.rbw_auto || !within(requested.rbw_hz, spectrum_limits.minRBW, spectrum_limits.maxRBW))) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                fmt::format("the RBW is {:g} to {:g} Hz and has no automatic setting", spectrum_limits.minRBW, spectrum_limits.maxRBW),
                RFBENCH_SPECTRUM_RBW);
  }
  if(has(RFBENCH_SPECTRUM_VBW) && !requested.vbw_auto && !within(requested.vbw_hz, spectrum_limits.minVBW, spectrum_limits.maxVBW)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                fmt::format("the VBW is {:g} to {:g} Hz, or automatic", spectrum_limits.minVBW, spectrum_limits.maxVBW), RFBENCH_SPECTRUM_VBW);
  }
  if(has(RFBENCH_SPECTRUM_DETECTOR) &&
     !(requested.detector == RFBENCH_DETECTOR_AUTO_PEAK ||
       std::ranges::contains(detectors, requested.detector, &std::pair<RfbenchDetector, vendor::SpectrumDetectors>::first))) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the detector is peak, negative peak, sample, RMS or auto peak", RFBENCH_SPECTRUM_DETECTOR);
  }
  if(has(RFBENCH_SPECTRUM_REFERENCE_LEVEL) && !within(requested.reference_level_dbm, reference_level_range_dbm.min, reference_level_range_dbm.max)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                fmt::format("the reference level must be {:g} to {:g} dBm", reference_level_range_dbm.min, reference_level_range_dbm.max),
                RFBENCH_SPECTRUM_REFERENCE_LEVEL);
  }
  std::ignore = enter(Mode::spectrum); // cannot fail
  halt();
  if(has(RFBENCH_SPECTRUM_FREQUENCY)) {
    if(Result const set = check(api.CONFIG_SetCenterFreq(requested.center_hz), "CONFIG_SetCenterFreq", RFBENCH_SPECTRUM_FREQUENCY);
       !set.has_value()) {
      return set;
    }
  }
  if(has(RFBENCH_SPECTRUM_REFERENCE_LEVEL)) {
    if(Result const set =
           check(api.CONFIG_SetReferenceLevel(requested.reference_level_dbm), "CONFIG_SetReferenceLevel", RFBENCH_SPECTRUM_REFERENCE_LEVEL);
       !set.has_value()) {
      return set;
    }
  }
  if(has(RFBENCH_SPECTRUM_DETECTOR)) {
    if(Result const set = apply_detector(requested.detector); !set.has_value()) {
      return set;
    }
  }
  vendor::Spectrum_Settings next = spectrum;
  if(has(RFBENCH_SPECTRUM_FREQUENCY)) {
    next.span = requested.span_hz;
  }
  if(has(RFBENCH_SPECTRUM_POINTS)) {
    next.traceLength = static_cast<int>(requested.points);
  }
  if(has(RFBENCH_SPECTRUM_RBW)) {
    next.rbw = requested.rbw_hz;
  }
  if(has(RFBENCH_SPECTRUM_VBW)) {
    next.enableVBW = !requested.vbw_auto;
    next.vbw = requested.vbw_auto ? next.vbw : requested.vbw_hz;
  }
  next.verticalUnit = vendor::SpectrumVerticalUnit_dBm;
  if(requested.fields & (RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_VBW)) {
    vendor::ReturnStatus const status = api.SPECTRUM_SetSettings(next);
    return check(status, "SPECTRUM_SetSettings", spectrum_field_of(status));
  }
  return {};
}

Result Rsa::acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied) {
  rfbench::driver::AbortGate::Call const call{gate};
  report(applied);
  if(mode != Mode::spectrum) {
    return fail(RFBENCH_ERROR_WRONG_MODE, "the RSA streams IQ now");
  }
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  auto const deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds{timeout_ns};
  auto const points = static_cast<std::size_t>(spectrum.traceLength);
  bool const auto_peak = detector == RFBENCH_DETECTOR_AUTO_PEAK;
  std::uint32_t const channels = auto_peak ? 2U : 1U;
  if(!held.empty() && (held_points != points || held_channels != channels)) {
    held.clear(); // the settings changed while the trace was held: its samples no longer describe an acquisition of these points
  }
  if(held.empty()) {
    if(Result const sweep = start_sweep();
       !sweep.has_value()) { // the engine's own start call ran ahead of this as a rule; starting again does nothing
      return sweep;
    }
    if(!pending) {
      if(Result const started = check(api.SPECTRUM_AcquireTrace(), "SPECTRUM_AcquireTrace"); !started.has_value()) {
        return started;
      }
      pending = true;
    }
    for(bool ready = false; !ready;) {
      if(gate.aborted()) {
        return fail(RFBENCH_ERROR_ABORTED, "aborted");
      }
      auto const left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      if(Result const waited =
             check(api.SPECTRUM_WaitForTraceReady(static_cast<int>(std::clamp<std::chrono::milliseconds>(left, 0ms, wait_slice).count()), &ready),
                   "SPECTRUM_WaitForTraceReady");
         !waited.has_value()) {
        return waited;
      }
      if(!ready && std::chrono::steady_clock::now() >= deadline) {
        return fail(RFBENCH_ERROR_TIMEOUT, "the trace is not ready yet");
      }
    }
    pending = false;
    // the trace points are known before the read: when the engine's buffer holds them, the library writes into it and there is no copy;
    // a smaller buffer keeps the held path, which delivers this trace on the next call
    bool const fits = rfbench::driver::buffer_capacity(trace.levels, sizeof(float)) >= points && (!auto_peak || trace.levels.channels >= 2);
    if(!fits) {
      held.assign(points * channels, 0.0F);
      held_channels = channels;
      held_points = points;
    }
    for(std::uint32_t channel = 0; channel < channels; ++channel) {
      float *const into = fits ? rfbench::driver::buffer_channel<float>(trace.levels, channel) : held.data() + (channel * points);
      int delivered = 0;
      if(Result const got =
             check(api.SPECTRUM_GetTrace(channel == 0 ? vendor::SpectrumTrace1 : vendor::SpectrumTrace2, static_cast<int>(points), into, &delivered),
                   "SPECTRUM_GetTrace");
         !got.has_value() || static_cast<std::size_t>(delivered) != points) {
        held.clear();
        return got.has_value() ? fail(RFBENCH_ERROR_DEVICE, fmt::format("RSA SPECTRUM_GetTrace returned {} points, not {}", delivered, points)) : got;
      }
    }
    if(!fits) {
      trace.points = static_cast<std::uint32_t>(points);
      return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, fmt::format("the trace has {} points", points)); // the next call delivers the held trace
    }
  } else {
    trace.points = static_cast<std::uint32_t>(points);
    if(rfbench::driver::buffer_capacity(trace.levels, sizeof(float)) < points || (auto_peak && trace.levels.channels < 2)) {
      return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, fmt::format("the trace has {} points", points)); // the held trace stays for a later call
    }
  }
  trace.points = static_cast<std::uint32_t>(points);
  vendor::Spectrum_TraceInfo info{};
  if(Result const got = check(api.SPECTRUM_GetTraceInfo(&info), "SPECTRUM_GetTraceInfo"); !got.has_value()) {
    return got;
  }
  time_source = read_time_source();
  auto start = time_of(info.timestamp);
  if(!start.has_value()) {
    return std::unexpected{start.error()};
  }
  std::time_t seconds = 0;
  std::uint64_t nanoseconds = 0;
  std::uint64_t ticks = 0;
  if(Result const got = check(api.REFTIME_GetCurrentTime(&seconds, &nanoseconds, &ticks), "REFTIME_GetCurrentTime"); !got.has_value()) {
    return got;
  }
  if(!held.empty()) { // the held trace is copied and dropped only after every call that can fail has succeeded, so a failure keeps it for a retry
    for(std::uint32_t channel = 0; channel < held_channels; ++channel) {
      std::memcpy(rfbench::driver::buffer_channel<float>(trace.levels, channel), held.data() + (channel * points), points * sizeof(float));
    }
    held.clear();
  }
  trace.levels.channels = channels;
  trace.start_hz = spectrum.actualStartFreq;
  trace.stop_hz = spectrum.actualStopFreq;
  trace.level_accuracy_db = nan;
  trace.start = *start;
  trace.end = {.ns = (static_cast<std::int64_t>(seconds) * ns_per_s) + static_cast<std::int64_t>(nanoseconds), .fs = 0, .source = start->source};
  trace.flags = ((info.acqDataStatus & vendor::AcqDataStatus_ADC_OVERRANGE) != 0 ? RFBENCH_RESULT_ADC_OVERRANGE | RFBENCH_RESULT_OVERLOAD : 0U) |
                ((info.acqDataStatus & vendor::AcqDataStatus_REF_OSC_UNLOCK) != 0 ? RFBENCH_RESULT_UNCALIBRATED : 0U) |
                ((info.acqDataStatus & vendor::AcqDataStatus_ADC_DATA_LOST) != 0 ? RFBENCH_RESULT_GAP : 0U);
  trace.unit = RFBENCH_UNIT_DBM;
  trace.calibration = read_calibration();
  trace.settings_generation = generation;
  return {};
}

Result Rsa::limits(RfbenchIqLimits &limits) const {
  limits.formats = 1U << RFBENCH_SAMPLES_CF32;
  limits.fields = iq_fields;
  limits.frequency_hz = frequency_hz;
  limits.sample_rate_hz = {.min = iq_bandwidth_limits_hz.min / bandwidth_per_rate, .max = iq_bandwidth_limits_hz.max / bandwidth_per_rate};
  limits.bandwidth_hz = iq_bandwidth_limits_hz;
  limits.reference_level_dbm = reference_level_range_dbm;
  limits.gain_db = {.min = nan, .max = nan};
  limits.usable_bandwidth_fraction = bandwidth_per_rate;
  limits.dc_exclusion_hz = nan;
  limits.settle_time_s = nan;
  limits.read_block_samples = block.size() / 2; // the library's block of the running stream, 0 before it starts
  return {};
}

double Rsa::nearest_rate_hz(double rate_hz) const {
  double const maximum = iq_bandwidth_limits_hz.max / bandwidth_per_rate;
  double best = maximum;
  for(double candidate = maximum; candidate * bandwidth_per_rate >= iq_bandwidth_limits_hz.min * 0.999; candidate /= 2.0) {
    best = std::abs(std::log(candidate / rate_hz)) < std::abs(std::log(best / rate_hz)) ? candidate : best;
  }
  return best;
}

void Rsa::report(RfbenchIqSettings &applied) const {
  applied.fields = iq_fields;
  applied.format = RFBENCH_SAMPLES_CF32;
  applied.center_hz = center_hz;
  applied.sample_rate_hz = iq_rate_hz;
  applied.bandwidth_hz = iq_bandwidth_hz;
  applied.gain_db = nan;
  applied.reference_level_dbm = reference_level_dbm;
  applied.settings_generation = generation;
}

Result Rsa::configure(RfbenchIqSettings const &requested, RfbenchIqSettings &applied) {
  rfbench::driver::AbortGate::Call const call{gate};
  report(applied);
  Snapshot const before = snapshot();
  Result result = apply(requested);
  if(Result const read = requested.fields != 0 ? read_back() : Result{}; result.has_value() && !read.has_value()) {
    result = read;
  }
  generation += !(snapshot() == before) ? 1U : 0U;
  report(applied);
  return result;
}

Result Rsa::apply(RfbenchIqSettings const &requested) {
  if(requested.fields == 0) {
    return mode == Mode::iq ? Result{} : fail(RFBENCH_ERROR_WRONG_MODE, "the RSA measures the spectrum now");
  }
  if(std::uint64_t const unknown = requested.fields & ~iq_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the RSA's IQ stream does not have this setting", unknown & -unknown);
  }
  auto const has = [&](RfbenchIqField field) { return (requested.fields & field) != 0; };
  auto const within = [](double value, RfbenchRange range) { return range.min <= value && value <= range.max; };
  if(has(RFBENCH_IQ_FORMAT) && requested.format != RFBENCH_SAMPLES_CF32) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the format is CF32", RFBENCH_IQ_FORMAT);
  }
  RfbenchRange const rates{.min = iq_bandwidth_limits_hz.min / bandwidth_per_rate, .max = iq_bandwidth_limits_hz.max / bandwidth_per_rate};
  struct Check {
    RfbenchIqField field;
    RfbenchRange range;
    double value;
    char const *name;
  };
  for(Check const &check : {Check{RFBENCH_IQ_FREQUENCY, frequency_hz, requested.center_hz, "center frequency"},
                            Check{RFBENCH_IQ_SAMPLE_RATE, rates, requested.sample_rate_hz, "sample rate"},
                            Check{RFBENCH_IQ_BANDWIDTH, iq_bandwidth_limits_hz, requested.bandwidth_hz, "bandwidth"},
                            Check{RFBENCH_IQ_REFERENCE_LEVEL, reference_level_range_dbm, requested.reference_level_dbm, "reference level"}}) {
    if(has(check.field) && !within(check.value, check.range)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("the {} must be {:g} to {:g}", check.name, check.range.min, check.range.max),
                  check.field);
    }
  }
  std::ignore = enter(Mode::iq); // cannot fail
  bool const was_running = iq_running;
  halt();
  Result result;
  if(has(RFBENCH_IQ_FREQUENCY)) {
    result = check(api.CONFIG_SetCenterFreq(requested.center_hz), "CONFIG_SetCenterFreq", RFBENCH_IQ_FREQUENCY);
  }
  if(result.has_value() && has(RFBENCH_IQ_REFERENCE_LEVEL)) {
    result = check(api.CONFIG_SetReferenceLevel(requested.reference_level_dbm), "CONFIG_SetReferenceLevel", RFBENCH_IQ_REFERENCE_LEVEL);
  }
  // the library picks the sample rate for a bandwidth; a requested rate is one of its rates, which the bandwidth of that rate asks for, and wins over
  // a requested bandwidth
  if(result.has_value() && (has(RFBENCH_IQ_SAMPLE_RATE) || has(RFBENCH_IQ_BANDWIDTH))) {
    double const bandwidth = has(RFBENCH_IQ_SAMPLE_RATE) ? nearest_rate_hz(requested.sample_rate_hz) * bandwidth_per_rate : requested.bandwidth_hz;
    result = check(api.IQSTREAM_SetAcqBandwidth(bandwidth), "IQSTREAM_SetAcqBandwidth",
                   has(RFBENCH_IQ_SAMPLE_RATE) ? RFBENCH_IQ_SAMPLE_RATE : RFBENCH_IQ_BANDWIDTH);
  }
  if(Result const resumed = resume(was_running); result.has_value() && !resumed.has_value()) {
    result = resumed;
  }
  return result;
}

Result Rsa::start() {
  rfbench::driver::AbortGate::Call const call{gate};
  if(mode != Mode::iq) {
    return fail(RFBENCH_ERROR_WRONG_MODE, "the RSA measures the spectrum now");
  }
  if(iq_running) {
    return {};
  }
  next_sample = 0;
  next_ticks = 0;
  return start_stream();
}

Result Rsa::start_spectrum() {
  rfbench::driver::AbortGate::Call const call{gate};
  if(mode != Mode::spectrum) {
    return fail(RFBENCH_ERROR_WRONG_MODE, "the RSA streams IQ now");
  }
  return start_sweep();
}

void Rsa::stop() {
  if(iq_running) {
    halt();
  }
}

Result Rsa::note_fetched(int pairs, vendor::IQSTRMIQINFO const &info) {
  if(pairs <= 0) {
    return {};
  }
  block_pairs = std::min(static_cast<std::size_t>(pairs), block.size() / 2);
  unread_pairs = block_pairs;
  auto const status = info.acqStatus >> vendor::IQSTRM_STATUS_NONSTICKY_SHIFT;
  block_overrange = (status & vendor::IQSTRM_STATUS_OVERRANGE) != 0;
  // a discontinuity or an overflow lost samples before this block; the counter says how many
  if((status & (vendor::IQSTRM_STATUS_XFER_DISCONTINUITY | vendor::IQSTRM_STATUS_IBUFFOVFLOW | vendor::IQSTRM_STATUS_OBUFFOVFLOW)) != 0) {
    lost_samples = true;
    if(info.timestamp > next_ticks && next_ticks != 0) {
      next_sample +=
          static_cast<std::uint64_t>(std::llround(static_cast<double>(info.timestamp - next_ticks) * iq_rate_hz / static_cast<double>(tick_rate_hz)));
    }
  }
  block_ticks = info.timestamp;
  next_ticks =
      info.timestamp + static_cast<std::uint64_t>(std::llround(static_cast<double>(block_pairs) * static_cast<double>(tick_rate_hz) / iq_rate_hz));
  return {};
}

Result Rsa::fetch_block() {
  int length = static_cast<int>(block.size() / 2);
  vendor::IQSTRMIQINFO info{};
  if(Result const got = check(api.IQSTREAM_GetIQData(block.data(), &length, &info), "IQSTREAM_GetIQData"); !got.has_value()) {
    return got;
  }
  return note_fetched(length, info);
}

Result Rsa::read(std::int64_t timeout_ns, RfbenchIqBlock &out) {
  rfbench::driver::AbortGate::Call const call{gate};
  if(mode != Mode::iq) {
    return fail(RFBENCH_ERROR_WRONG_MODE, "the RSA measures the spectrum now");
  }
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  if(!iq_running) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the stream is not started");
  }
  auto const deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds{timeout_ns};
  // when the host's block holds one whole library block, the library writes into it directly; a smaller block keeps the copy through the driver's
  // own vector, which also serves the rest of a block a previous read left unread
  auto const capacity_pairs = rfbench::driver::buffer_capacity(out.samples, 2 * sizeof(float));
  bool const direct = unread_pairs == 0 && capacity_pairs >= block.size() / 2;
  bool in_place = false;
  while(true) {
    if(unread_pairs == 0) {
      if(direct) {
        int length = static_cast<int>(block.size() / 2);
        vendor::IQSTRMIQINFO info{};
        if(Result const got = check(api.IQSTREAM_GetIQData(out.samples.data, &length, &info), "IQSTREAM_GetIQData"); !got.has_value()) {
          return got;
        }
        if(Result const noted = note_fetched(length, info); !noted.has_value()) {
          return noted;
        }
        in_place = length > 0;
      } else if(Result const fetched = fetch_block(); !fetched.has_value()) {
        return fetched;
      }
    }
    if(unread_pairs > 0) {
      break;
    }
    if(gate.aborted()) {
      return fail(RFBENCH_ERROR_ABORTED, "aborted");
    }
    if(std::chrono::steady_clock::now() >= deadline) {
      return fail(RFBENCH_ERROR_TIMEOUT, "no samples yet");
    }
    std::this_thread::sleep_for(read_poll);
  }
  std::size_t const first = block_pairs - unread_pairs;
  std::size_t const count = std::min<std::size_t>(unread_pairs, capacity_pairs);
  auto const pair_ticks = std::llround(static_cast<double>(first) * static_cast<double>(tick_rate_hz) / iq_rate_hz);
  auto time = time_of(block_ticks + static_cast<std::uint64_t>(pair_ticks));
  if(!time.has_value()) {
    if(in_place) { // the failed call leaves the samples in a buffer the caller throws away: forget them, the stream has a gap
      unread_pairs = 0;
      lost_samples = true;
    }
    return std::unexpected{time.error()};
  }
  if(!in_place) {
    std::memcpy(out.samples.data, block.data() + (2 * first), count * 2 * sizeof(float));
  }
  unread_pairs -= count;
  out.samples.channels = 1;
  out.count = static_cast<std::uint32_t>(count);
  out.flags = (block_overrange ? RFBENCH_RESULT_ADC_OVERRANGE | RFBENCH_RESULT_OVERLOAD : 0U) | (lost_samples ? RFBENCH_RESULT_GAP : 0U);
  lost_samples = false;
  out.first_sample = next_sample;
  next_sample += count;
  out.settings_generation = generation;
  // the samples are peak volts into 50 ohm (measured: the mean of |x|^2 over 50 ohm is 3 dB above the spectrum's power), so a tone at the reference
  // level has the magnitude sqrt(2 * 50 ohm * power) and the levels in dBFS plus the reference level are dBm
  out.full_scale = std::sqrt(2.0 * impedance_ohm * 1e-3 * std::pow(10.0, reference_level_dbm / 10.0));
  out.level_accuracy_db = nan;
  out.time = *time;
  out.calibration = iq_calibration;
  return {};
}

Result Rsa::limits(RfbenchSignalSourceLimits &limits) const {
  limits.fields = source_fields;
  limits.frequency_hz = frequency_hz;
  limits.level_dbm = tracking_generator_dbm;
  return {};
}

void Rsa::report(RfbenchSignalSourceSettings &applied) const {
  applied.fields = source_fields | RFBENCH_SOURCE_FREQUENCY;
  applied.frequency_hz = center_hz; // the output is a carrier at the center frequency of the analyzer
  applied.level_dbm = tg_level_dbm;
  applied.output_on = tg_on;
  applied.settings_generation = generation;
}

Result Rsa::configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied) {
  rfbench::driver::AbortGate::Call const call{gate};
  if(bool enabled = false; api.TRKGEN_GetEnable(&enabled) == vendor::noError) {
    tg_on = enabled; // what the generator does, not what the driver last asked
  }
  report(applied);
  if(std::uint64_t const unknown = requested.fields & ~source_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the tracking generator follows the center frequency of the spectrum or the IQ stream",
                unknown & -unknown);
  }
  auto const has = [&](RfbenchSignalSourceField field) { return (requested.fields & field) != 0; };
  // the library clamps a level under its range and accepts one above it; the comparison is written so that NaN fails it
  if(has(RFBENCH_SOURCE_LEVEL) && !(tracking_generator_dbm.min <= requested.level_dbm && requested.level_dbm <= tracking_generator_dbm.max)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                fmt::format("the level must be {:g} to {:g} dBm", tracking_generator_dbm.min, tracking_generator_dbm.max), RFBENCH_SOURCE_LEVEL);
  }
  bool const output = has(RFBENCH_SOURCE_OUTPUT) ? requested.output_on : tg_on;
  double const level = has(RFBENCH_SOURCE_LEVEL) ? requested.level_dbm : tg_level_dbm;
  if(output && std::isnan(level)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "set the level before the output goes on", RFBENCH_SOURCE_OUTPUT);
  }
  bool const was_on = tg_on;
  double const was_level = tg_level_dbm;
  Result result;
  if(has(RFBENCH_SOURCE_OUTPUT) && !output) {
    result = check(api.TRKGEN_SetEnable(false), "TRKGEN_SetEnable", RFBENCH_SOURCE_OUTPUT);
    tg_on = tg_on && !result.has_value();
  }
  tg_level_dbm = has(RFBENCH_SOURCE_LEVEL) && result.has_value() ? level : tg_level_dbm;
  if(result.has_value() && output) {
    // the level can be set only while the generator is enabled, so it goes on first and a failed level takes it off again
    if(!was_on) {
      tg_on = true; // a command lost on the way may have been taken
      result = check(api.TRKGEN_SetEnable(true), "TRKGEN_SetEnable", RFBENCH_SOURCE_OUTPUT);
    }
    if(result.has_value() && (!was_on || has(RFBENCH_SOURCE_LEVEL))) {
      result = check(api.TRKGEN_SetOutputLevel(level), "TRKGEN_SetOutputLevel", RFBENCH_SOURCE_LEVEL);
    }
    if(!result.has_value()) {
      std::ignore = api.TRKGEN_SetEnable(false);
      tg_on = false;
      tg_level_dbm = was_level;
    }
  }
  generation += (was_on != tg_on || (was_level != tg_level_dbm && !(std::isnan(was_level) && std::isnan(tg_level_dbm)))) ? 1U : 0U;
  report(applied);
  return result;
}

std::uint32_t Rsa::describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) const noexcept {
  if(descriptor != nullptr && index < settings.size()) {
    auto const entry = std::ranges::find(setting_entries, settings[index], &SettingEntry::setting);
    descriptor->type = entry->type;
    descriptor->name = entry->name;
    descriptor->label = entry->label;
    descriptor->help = entry->help;
    descriptor->unit = entry->unit;
    descriptor->range = entry->range;
    descriptor->choices = nullptr;
    if(entry->setting == Setting::frequency_reference) {
      descriptor->choices = has_gnss ? reference_choices_gnss.data() : reference_choices.data();
    } else if(entry->setting == Setting::window) {
      descriptor->choices = window_choices.data();
    }
    descriptor->flags = entry->flags;
  }
  return static_cast<std::uint32_t>(settings.size());
}

Result Rsa::read_setting(Setting setting, RfbenchValue &value) {
  bool flag = false;
  double number = 0.0;
  switch(setting) {
  case Setting::preamp:
    if(Result const read = check(api.CONFIG_GetRFPreampEnable(&flag), "CONFIG_GetRFPreampEnable"); !read.has_value()) {
      return read;
    }
    value = rfbench::driver::bool_value(flag);
    return {};
  case Setting::attenuation_auto:
    if(Result const read = check(api.CONFIG_GetAutoAttenuationEnable(&flag), "CONFIG_GetAutoAttenuationEnable"); !read.has_value()) {
      return read;
    }
    value = rfbench::driver::bool_value(flag);
    return {};
  case Setting::attenuation_db:
    if(Result const read = check(api.CONFIG_GetRFAttenuator(&number), "CONFIG_GetRFAttenuator"); !read.has_value()) {
      return read;
    }
    value = rfbench::driver::integer_value(std::llround(-number)); // the library counts negative decibels
    return {};
  case Setting::frequency_reference: {
    vendor::FREQREF_SOURCE source = vendor::FRS_INTERNAL;
    if(Result const read = check(api.CONFIG_GetFrequencyReferenceSource(&source), "CONFIG_GetFrequencyReferenceSource"); !read.has_value()) {
      return read;
    }
    if(source == vendor::FRS_USER) {
      return fail(RFBENCH_ERROR_DEVICE, "the analyzer uses a user reference calibration, which the driver does not have");
    }
    value = rfbench::driver::text_value(RFBENCH_VALUE_CHOICE, reference_choices_gnss[static_cast<std::size_t>(source)]);
    return {};
  }
  case Setting::window:
    value = rfbench::driver::text_value(RFBENCH_VALUE_CHOICE, window_choices[static_cast<std::size_t>(spectrum.window)]);
    return {};
  case Setting::gnss_antenna_power: {
    auto const status = api.GNSS_GetAntennaPower(&flag);
    if(status != vendor::noError && status != vendor::errorGNSSNotEnabled) {
      return check(status, "GNSS_GetAntennaPower");
    }
    gnss_power = status == vendor::noError && flag; // a receiver that is not enabled has no bias voltage
    value = rfbench::driver::bool_value(gnss_power);
    return {};
  }
  case Setting::over_temperature:
    if(Result const read = check(api.DEVICE_GetOverTemperatureStatus(&flag), "DEVICE_GetOverTemperatureStatus"); !read.has_value()) {
      return read;
    }
    value = rfbench::driver::bool_value(flag);
    return {};
  case Setting::warmed_up:
    if(Result const read = check(api.ALIGN_GetWarmupStatus(&flag), "ALIGN_GetWarmupStatus"); !read.has_value()) {
      return read;
    }
    value = rfbench::driver::bool_value(flag);
    return {};
  case Setting::alignment_needed:
    if(Result const read = check(api.ALIGN_GetAlignmentNeeded(&flag), "ALIGN_GetAlignmentNeeded"); !read.has_value()) {
      return read;
    }
    value = rfbench::driver::bool_value(flag);
    return {};
  }
  return fail(RFBENCH_ERROR_INTERNAL, "unknown setting");
}

Result Rsa::get(std::string_view name, RfbenchValue &value) {
  rfbench::driver::AbortGate::Call const call{gate};
  auto const entry = std::ranges::find(setting_entries, name, &SettingEntry::name);
  if(entry == setting_entries.end() || !std::ranges::contains(settings, entry->setting)) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the RSA has no setting " + std::string{name});
  }
  return read_setting(entry->setting, value);
}

Result Rsa::apply_setting(Setting setting, RfbenchValue const &value) {
  switch(setting) {
  case Setting::preamp:
    return check(api.CONFIG_SetRFPreampEnable(value.boolean), "CONFIG_SetRFPreampEnable");
  case Setting::attenuation_auto:
    return check(api.CONFIG_SetAutoAttenuationEnable(value.boolean), "CONFIG_SetAutoAttenuationEnable");
  case Setting::attenuation_db: {
    if(!(0 <= value.integer && value.integer <= static_cast<std::int64_t>(max_attenuation_db))) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("the attenuator is 0 to {:g} dB", max_attenuation_db));
    }
    bool automatic = false;
    if(Result const read = check(api.CONFIG_GetAutoAttenuationEnable(&automatic), "CONFIG_GetAutoAttenuationEnable"); !read.has_value()) {
      return read;
    }
    if(automatic) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "switch off rsa.attenuation_auto first: the analyzer picks the attenuator");
    }
    // the library counts negative decibels
    return check(api.CONFIG_SetRFAttenuator(-static_cast<double>(value.integer)), "CONFIG_SetRFAttenuator");
  }
  case Setting::frequency_reference: {
    auto const found = std::ranges::find_if(reference_choices_gnss, [&](char const *choice) {
      return choice != nullptr && value.text != nullptr && std::string_view{choice} == value.text;
    });
    if(found == reference_choices_gnss.end() || *found == nullptr || (*found == reference_choices_gnss[2] && !has_gnss)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, has_gnss ? "the reference is internal, external or gnss" : "the reference is internal or external");
    }
    auto const source = static_cast<vendor::FREQREF_SOURCE>(found - reference_choices_gnss.begin());
    if(source == vendor::FRS_GNSS) {
      if(Result const enabled = check(api.GNSS_SetEnable(true), "GNSS_SetEnable"); !enabled.has_value()) {
        return enabled;
      }
    }
    Result const selected = check(api.CONFIG_SetFrequencyReferenceSource(source), "CONFIG_SetFrequencyReferenceSource");
    if(!selected.has_value()) {
      // a source without a signal does not lock: the analyzer goes back to the one it had
      std::ignore = api.CONFIG_SetFrequencyReferenceSource(reference_source);
    }
    return selected;
  }
  case Setting::window: {
    auto const found = std::ranges::find_if(
        window_choices, [&](char const *choice) { return choice != nullptr && value.text != nullptr && std::string_view{choice} == value.text; });
    if(found == window_choices.end() || *found == nullptr) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the window is kaiser, mil_6db, blackman_harris, rectangle, flat_top or hann");
    }
    vendor::Spectrum_Settings next = spectrum;
    next.window = static_cast<vendor::SpectrumWindows>(found - window_choices.begin());
    return check(api.SPECTRUM_SetSettings(next), "SPECTRUM_SetSettings");
  }
  case Setting::gnss_antenna_power:
    return set_gnss_power(value.boolean);
  case Setting::over_temperature:
  case Setting::warmed_up:
  case Setting::alignment_needed:
    break;
  }
  return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the setting is read-only");
}

Result Rsa::set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied) {
  rfbench::driver::AbortGate::Call const call{gate};
  auto const entry = std::ranges::find(setting_entries, name, &SettingEntry::name);
  if(entry == setting_entries.end() || !std::ranges::contains(settings, entry->setting)) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the RSA has no setting " + std::string{name});
  }
  if((entry->flags & RFBENCH_SETTING_READ_ONLY) != 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " is read-only");
  }
  if(requested.type != entry->type) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " has another type");
  }
  RfbenchValue before = rfbench::driver::bool_value(false);
  if(Result const read = read_setting(entry->setting, before); !read.has_value()) {
    return read;
  }
  bool const was_running = iq_running;
  halt(); // the library changes settings only when it is stopped
  Result result = apply_setting(entry->setting, requested);
  if(Result const resumed = resume(was_running); result.has_value() && !resumed.has_value()) {
    result = resumed;
  }
  std::ignore = read_back(); // the center and the settings of the spectrum follow some of them
  if(Result const read = read_setting(entry->setting, applied); !read.has_value()) {
    return result.has_value() ? read : result;
  }
  generation += rfbench::driver::value_equals(before, applied) ? 0U : 1U;
  return result;
}

// ---- The driver ----

/**
 * Splits the address of the driver.
 *
 * @param address "rsa:<serial>", the serial may be empty for the first analyzer
 *
 * @return the serial
 */
[[nodiscard]] std::string_view serial_of(std::string_view address) {
  address.remove_prefix(std::min(address.find(':') + 1, address.size()));
  return address;
}

/**
 * Reports the analyzers: an open one from memory, else the library's search; without the library nothing, and the reason is logged once.
 *
 * @param host the engine's services
 * @param found the callback for each device
 * @param context its argument
 * @param error the failure
 *
 * @return the status
 */
RfbenchStatus discover(RfbenchHost const *host, RfbenchDeviceFound found, void *context, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    std::vector<FoundDevice> devices;
    {
      std::scoped_lock const lock{claim().mutex}; // an open of this process finishes its search first
      if(claim().device.has_value()) {
        devices.push_back(*claim().device); // a search while connected is not known to be safe
      } else {
        auto const library = rfbench::rsa::api();
        if(!library.has_value()) {
          static std::atomic<bool> reported = false;
          if(!reported.exchange(true)) {
            log(host, RFBENCH_LOG_INFO, "RSA: no analyzers, the vendor library is not usable: " + library.error());
          }
          return {};
        }
        auto searched = search(**library);
        if(!searched.has_value()) {
          return fail(RFBENCH_ERROR_DEVICE, "RSA: " + searched.error());
        }
        devices = std::move(*searched);
      }
    }
    for(FoundDevice const &device : devices) {
      std::string const address = std::string{driver_name} + ":" + device.serial;
      std::string const label = "Tektronix " + device.model + " " + device.serial;
      RfbenchDeviceInfo const info{.struct_size = sizeof(RfbenchDeviceInfo),
                                   .reserved0 = 0,
                                   .address = address.c_str(),
                                   .vendor = "Tektronix",
                                   .model = device.model.c_str(),
                                   .serial = device.serial.c_str(),
                                   .label = label.c_str()};
      found(context, &info);
    }
    return {};
  });
}

/**
 * Opens the analyzer at an address, which takes seconds.
 *
 * @param host the engine's services
 * @param address "rsa:<serial>", the serial may be empty for the first analyzer
 * @param instrument the instrument to fill
 * @param error the failure
 *
 * @return the status
 */
RfbenchStatus open(RfbenchHost const *host, char const *address, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    auto const library = rfbench::rsa::api();
    if(!library.has_value()) {
      return fail(RFBENCH_ERROR_UNSUPPORTED, "RSA: " + library.error());
    }
    std::string_view const serial = serial_of(address);
    FoundDevice device;
    {
      std::scoped_lock const lock{claim().mutex};
      if(claim().device.has_value()) {
        return fail(RFBENCH_ERROR_IN_USE, "the library takes one RSA per process, and " + claim().device->serial + " is open");
      }
      auto const devices = search(**library);
      if(!devices.has_value()) {
        return fail(RFBENCH_ERROR_DEVICE, "RSA: " + devices.error());
      }
      auto const found = std::ranges::find_if(*devices, [&](FoundDevice const &candidate) { return serial.empty() || candidate.serial == serial; });
      if(found == devices->end()) {
        return fail(RFBENCH_ERROR_INVALID_ARGUMENT, serial.empty() ? "no RSA is connected" : "no RSA with the serial number " + std::string{serial});
      }
      device = *found;
      claim().device = device; // discovery lists it from memory while it connects, which takes seconds
    }
    auto opened = Rsa::make(host, **library, device);
    if(!opened.has_value()) {
      std::scoped_lock const lock{claim().mutex};
      claim().device.reset();
      return std::unexpected{opened.error()};
    }
    instrument->self = opened->release();
    instrument->ops = &rfbench::driver::instrument_ops<Rsa>;
    return {};
  });
}

constexpr RfbenchDriver driver{
    .struct_size = sizeof(RfbenchDriver), .flags = RFBENCH_DRIVER_ISOLATE, .name = driver_name.data(), .discover = discover, .open = open};
constexpr std::array<RfbenchDriver const *, 1> drivers{&driver};
constexpr RfbenchPlugin plugin{.struct_size = sizeof(RfbenchPlugin),
                               .revision = RFBENCH_PLUGIN_ABI_REVISION,
                               .name = "rsa",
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
