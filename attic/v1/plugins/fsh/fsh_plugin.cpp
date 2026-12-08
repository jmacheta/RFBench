// The R&S FSH4/8/13/20 driver: SCPI over a TCP connection to port 5555, on the LAN or over USB, where the FSH is a network device (RNDIS) at
// 172.16.10.10. The spectrum analyzer mode is spectrum.v1 and the network analyzer mode, with the vector option K42, s_parameters.v1; the two
// modes exclude each other, and the tracking generator runs only in the network analyzer. device_settings.v1 has the power source and the
// battery level. An address is fsh:<host>[:<port>][?record=<file>],
// or fsh:replay=<file> for a recorded session.
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "rfbench/driver.hpp"
#include "rfbench/plugin.h"
#include "rfbench/transport/scpi.hpp"
#include "rfbench/transport/stream.hpp"
#include "rfbench/transport/tcp_socket.hpp"
#include "rfbench/transport/usb_serial.hpp"

namespace {

using namespace std::chrono_literals;
using rfbench::driver::fail;
using rfbench::driver::Outcome;
using rfbench::driver::Result;
namespace transport = rfbench::transport;

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr std::uint16_t usb_vendor_id = 0x0aad;
constexpr std::string_view usb_address = "172.16.10.10"; // the FSH's own address on its USB network
constexpr std::uint16_t scpi_port = 5555;
constexpr std::chrono::milliseconds connect_time = 3s;
constexpr std::chrono::milliseconds mode_switch_time = 18s;  // INST SAN after the network analyzer takes about 15 s; the engine's watchdog 20 s
constexpr std::chrono::milliseconds mode_poll_time = 1s;     // for the answer to one INST? while the FSH switches
constexpr std::chrono::milliseconds poll_interval = 20ms;    // between two *ESR? while a sweep runs
constexpr std::chrono::milliseconds late_reply_time = 300ms; // a reply to an abandoned query arrives within it, 631 points included
constexpr std::uint32_t sweep_points = 631;
constexpr std::uint32_t uncal_bit = 1U << 10U;      // STAT:QUES: a measurement runs unaligned (UNCAL)
constexpr std::uint32_t temperature_bit = 1U << 4U; // STAT:QUES: the temperature is outside the specifications
constexpr std::uint32_t overload_bit = 1U << 2U;    // STAT:QUES:POW: the IF is overloaded (IFOVL)
constexpr std::uint64_t spectrum_fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_VBW |
                                          RFBENCH_SPECTRUM_DETECTOR | RFBENCH_SPECTRUM_TRACE_MODE | RFBENCH_SPECTRUM_REFERENCE_LEVEL |
                                          RFBENCH_SPECTRUM_REFERENCE_LEVEL_OFFSET | RFBENCH_SPECTRUM_ATTENUATION | RFBENCH_SPECTRUM_PREAMP |
                                          RFBENCH_SPECTRUM_SWEEP_TIME | RFBENCH_SPECTRUM_TRIGGER | RFBENCH_SPECTRUM_INPUT_IMPEDANCE |
                                          RFBENCH_SPECTRUM_FREQUENCY_REFERENCE;
constexpr std::array<char const *, 4> all_capabilities{RFBENCH_SPECTRUM_V1, RFBENCH_DEVICE_SETTINGS_V1, RFBENCH_S_PARAMETERS_V1, nullptr};
constexpr std::array<char const *, 3> spectrum_mode{RFBENCH_SPECTRUM_V1, RFBENCH_DEVICE_SETTINGS_V1, nullptr};
constexpr std::array<char const *, 3> vna_mode{RFBENCH_S_PARAMETERS_V1, RFBENCH_DEVICE_SETTINGS_V1, nullptr};
constexpr std::array<char const *, 2> no_mode{RFBENCH_DEVICE_SETTINGS_V1, nullptr};
constexpr std::array<char const *, 3> power_sources{"mains", "battery", nullptr}; // SYST:POW:SOUR? ADAP and BATT
constexpr std::string_view power_source_setting = "fsh.power_source";
constexpr std::string_view battery_setting = "fsh.battery_percent";
constexpr std::uint64_t vna_fields = RFBENCH_S_PARAMETERS_FREQUENCY | RFBENCH_S_PARAMETERS_POINTS | RFBENCH_S_PARAMETERS_IF_BANDWIDTH |
                                     RFBENCH_S_PARAMETERS_STIMULUS_LEVEL | RFBENCH_S_PARAMETERS_PARAMETERS | RFBENCH_S_PARAMETERS_AVERAGING;
// The FSH's VSWR bridge is on port 2, the tracking generator's: it measures the transmission into port 1 and the reflection at port 2.
constexpr std::uint32_t s12 = RFBENCH_S_PARAMETER(1, 2);
constexpr std::uint32_t s22 = RFBENCH_S_PARAMETER(2, 2);
constexpr std::array<std::pair<std::uint32_t, std::string_view>, 2> vna_parameters{{{s12, "S12"}, {s22, "S22"}}}; // ascending bits
constexpr std::array<double, 13> if_bandwidth_values{10, 30, 100, 300, 1e3, 3e3, 10e3, 30e3, 100e3, 200e3, 300e3, 1e6, 3e6};
constexpr double vna_min_hz = 100e3;
constexpr double vna_max_hz = 8e9; // the tracking generator's highest frequency
constexpr double lowest_stimulus_dbm = -40;
constexpr std::array<double, 16> rbw_values{1, 3, 10, 30, 100, 300, 1e3, 3e3, 10e3, 30e3, 100e3, 200e3, 300e3, 1e6, 3e6, 5e6};
constexpr std::array<double, 14> vbw_values{1, 3, 10, 30, 100, 300, 1e3, 3e3, 10e3, 30e3, 100e3, 300e3, 1e6, 3e6};
constexpr std::array<std::uint32_t, 1> points_values{sweep_points};
constexpr double external_reference_hz = 10e6;

// The models by the name *IDN? gives, with their highest frequency.
constexpr std::array<std::pair<std::string_view, double>, 4> models{{{"FSH4", 3.6e9}, {"FSH8", 8e9}, {"FSH13", 13.6e9}, {"FSH20", 20e9}}};

// The FSH's detectors by their SCPI names; the trace of the auto peak detector holds its positive peaks only.
constexpr std::array<std::pair<std::string_view, RfbenchDetector>, 5> detectors{{
    {"APE", RFBENCH_DETECTOR_AUTO_PEAK},
    {"POS", RFBENCH_DETECTOR_PEAK},
    {"NEG", RFBENCH_DETECTOR_NEGATIVE_PEAK},
    {"SAMP", RFBENCH_DETECTOR_SAMPLE},
    {"RMS", RFBENCH_DETECTOR_RMS},
}};

constexpr std::array<std::pair<std::string_view, RfbenchTraceMode>, 4> trace_modes{{
    {"WRIT", RFBENCH_TRACE_CLEAR_WRITE},
    {"MAXH", RFBENCH_TRACE_MAX_HOLD},
    {"MINH", RFBENCH_TRACE_MIN_HOLD},
    {"AVER", RFBENCH_TRACE_AVERAGE},
}};

// Every setting of the spectrum analyzer in one compound query; State::read takes the reply apart in this order.
constexpr std::string_view settings_query = "FREQ:CENT?;:FREQ:SPAN?;:BAND?;:BAND:AUTO?;:BAND:VID?;:BAND:VID:AUTO?;:DET?;:DISP:TRAC:MODE?;:SWE:COUN?;"
                                            ":DISP:TRAC:Y:RLEV?;:DISP:TRAC:Y:RLEV:OFFS?;:INP:ATT?;:INP:ATT:AUTO?;:INP:GAIN:STAT?;:SWE:TIME?;"
                                            ":SWE:TIME:AUTO?;:TRIG:SOUR?;:TRIG:SLOP?;:INP:IMP?;:ROSC:SOUR?";

/**
 * Tells the current time as UTC nanoseconds.
 *
 * @return nanoseconds since the Unix epoch
 */
[[nodiscard]] std::int64_t now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

/**
 * Turns a failure of the transport into the driver's.
 *
 * @param error what the transport reported
 *
 * @return the failure
 */
[[nodiscard]] std::unexpected<rfbench::driver::Failure> from_transport(transport::Error const &error) {
  switch(error.status) {
  case transport::Status::timeout:
    return fail(RFBENCH_ERROR_TIMEOUT, error.message);
  case transport::Status::disconnected:
    return fail(RFBENCH_ERROR_DISCONNECTED, "the FSH is gone: " + error.message);
  case transport::Status::in_use:
    return fail(RFBENCH_ERROR_IN_USE, error.message);
  case transport::Status::aborted:
    return fail(RFBENCH_ERROR_ABORTED, error.message);
  case transport::Status::device:
  case transport::Status::failed:
    break;
  }
  return fail(RFBENCH_ERROR_DEVICE, error.message);
}

/**
 * Reads a number.
 *
 * @param text the text, e.g. "869900000.000000"
 *
 * @return the number, or nothing when the whole text is not one
 */
[[nodiscard]] std::optional<double> parse_number(std::string_view text) {
  double value = nan;
  auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if(error != std::errc{} || end != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

/**
 * Cuts a text at every separator.
 *
 * @param text the text
 * @param separator the character between two parts
 *
 * @return the parts, views into text
 */
[[nodiscard]] std::vector<std::string_view> split(std::string_view text, char separator) {
  std::vector<std::string_view> parts;
  while(true) {
    auto const at = text.find(separator);
    parts.push_back(text.substr(0, at));
    if(at == std::string_view::npos) {
      return parts;
    }
    text.remove_prefix(at + 1);
  }
}

/**
 * Finds the SCPI name of a value in a table, or the value of a name.
 *
 * @param table pairs of name and value
 * @param value what to look up
 *
 * @return the matching pair, or nullptr
 */
template <class Table, class Value> [[nodiscard]] auto const *find_value(Table const &table, Value const &value) {
  auto const found = std::ranges::find_if(table, [&](auto const &entry) {
    if constexpr(std::is_convertible_v<Value, std::string_view>) {
      return entry.first == std::string_view{value};
    } else {
      return entry.second == value;
    }
  });
  return found == table.end() ? nullptr : &*found;
}

// The spectrum analyzer's settings as the FSH reports them.
struct State {
  double center_hz = nan;
  double span_hz = nan;
  double rbw_hz = nan;
  bool rbw_auto = false;
  double vbw_hz = nan;
  bool vbw_auto = false;
  RfbenchDetector detector = RFBENCH_DETECTOR_PEAK;
  RfbenchTraceMode trace_mode = RFBENCH_TRACE_CLEAR_WRITE;
  std::uint32_t sweep_count = 1;
  double reference_level_dbm = nan;
  double reference_level_offset_db = nan;
  double attenuation_db = nan;
  bool attenuation_auto = false;
  bool preamp = false;
  double sweep_time_s = nan;
  bool sweep_time_auto = false;
  bool external_trigger = false;
  bool falling_slope = false;
  double input_impedance_ohm = nan;
  bool external_reference = false;

  /**
   * Reads the reply to settings_query.
   *
   * @param reply the 20 values separated by semicolons
   *
   * @return the settings, or nothing when the reply is not what the query asks for
   */
  [[nodiscard]] static std::optional<State> read(std::string_view reply);
};

std::optional<State> State::read(std::string_view reply) {
  auto const parts = split(reply, ';');
  if(parts.size() != 20) {
    return std::nullopt;
  }
  std::array<double, 20> numbers{};
  for(std::size_t index : {0U, 1U, 2U, 3U, 4U, 5U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U, 18U}) {
    auto const value = parse_number(parts[index]);
    if(!value.has_value()) {
      return std::nullopt;
    }
    numbers[index] = *value;
  }
  auto const *const detector = find_value(detectors, parts[6]);
  auto const *const mode = find_value(trace_modes, parts[7]);
  if(detector == nullptr || mode == nullptr || (parts[16] != "IMM" && parts[16] != "EXT") || (parts[17] != "POS" && parts[17] != "NEG") ||
     (parts[19] != "INT" && parts[19] != "EXT")) {
    return std::nullopt;
  }
  return State{.center_hz = numbers[0],
               .span_hz = numbers[1],
               .rbw_hz = numbers[2],
               .rbw_auto = numbers[3] != 0,
               .vbw_hz = numbers[4],
               .vbw_auto = numbers[5] != 0,
               .detector = detector->second,
               .trace_mode = mode->second,
               .sweep_count = static_cast<std::uint32_t>(std::max(1.0, numbers[8])),
               .reference_level_dbm = numbers[9],
               .reference_level_offset_db = numbers[10],
               .attenuation_db = numbers[11],
               .attenuation_auto = numbers[12] != 0,
               .preamp = numbers[13] != 0,
               .sweep_time_s = numbers[14],
               .sweep_time_auto = numbers[15] != 0,
               .external_trigger = parts[16] == "EXT",
               .falling_slope = parts[17] == "NEG",
               .input_impedance_ohm = numbers[18],
               .external_reference = parts[19] == "EXT"};
}

// The network analyzer's settings as the FSH reports them, and the parameters the driver measures.
struct VnaState {
  double start_hz = nan;
  double stop_hz = nan;
  double if_bandwidth_hz = nan;
  double stimulus_dbm = nan;
  std::uint32_t average_count = 1;
  bool user_calibrated = false; // CAL:MODE? 1: a calibration the user made, else the factory's
  std::uint32_t parameters = s12;
};

// The FSH's operating modes the driver uses.
enum class Mode : std::uint8_t { spectrum, vna, unknown }; // unknown: a switch failed half way and the generator may run

// An open FSH.
class Fsh {
public:
  /**
   * Makes an instrument over a SCPI session: it checks the identity, reads the options, enters the spectrum analyzer mode, whose tracking
   * generator is off, in single sweeps, and reads the settings.
   *
   * @param stream the connection to the FSH's SCPI port
   * @param host the engine's services
   *
   * @return the instrument, or why the device cannot be used
   */
  [[nodiscard]] static Outcome<std::unique_ptr<Fsh>> make(std::unique_ptr<transport::Stream> stream, RfbenchHost const *host);

  Fsh(std::unique_ptr<transport::Stream> stream, RfbenchHost const *host);
  Fsh(Fsh const &) = delete;
  Fsh &operator=(Fsh const &) = delete;
  Fsh(Fsh &&) = delete;
  Fsh &operator=(Fsh &&) = delete;

  /** Switches the tracking generator off, leaving the network analyzer. */
  ~Fsh();

  /**
   * Fills the identity.
   *
   * @param identity the structure to fill
   *
   * @return success
   */
  Result identity(RfbenchIdentity &identity) const;

  /**
   * The capability instances of this instrument: the analyzer, the device settings, and the network analyzer with the option K42.
   *
   * @return 2 or 3
   */
  [[nodiscard]] std::uint32_t capability_count() const noexcept { return has_vna ? 3 : 2; }

  /**
   * Fills the info of one instance; the analyzers are active in their own mode only, the device settings in every mode.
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

  /** Ends the call that runs: its reads and polls stop within 10 ms; a sweep that runs ends by itself. */
  void abort() noexcept { gate.abort(); }

  /**
   * Switches the tracking generator off: it leaves the network analyzer for the spectrum analyzer, with the generator's level set to its
   * lowest first, so that the next entry starts there.
   *
   * @return success, or the failure
   */
  Result outputs_off();

  /**
   * Describes one device setting: the power source and the battery level, both read-only.
   *
   * @param index the setting's number
   * @param descriptor the structure to fill, or nullptr
   *
   * @return the number of settings
   */
  [[nodiscard]] static std::uint32_t describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) noexcept;

  /**
   * Reads one device setting from the FSH.
   *
   * @param name the setting's name
   * @param value its value
   *
   * @return success, UNSUPPORTED for a name the FSH does not have, or the failure
   */
  [[nodiscard]] Result get(std::string_view name, RfbenchValue &value);

  /**
   * Refuses every change: the FSH's device settings are read-only.
   *
   * @param name the setting's name
   * @param requested the value asked for
   * @param applied left as it is
   *
   * @return UNSUPPORTED for a name the FSH does not have, INVALID_ARGUMENT otherwise
   */
  [[nodiscard]] Result set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied);

  /**
   * Fills the spectrum limits.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  Result limits(RfbenchSpectrumLimits &limits) const;

  /**
   * Applies the requested spectrum groups and reads the settings back.
   *
   * @param requested the groups to change
   * @param applied the settings of the instrument now
   *
   * @return success, or why the request was refused
   */
  Result configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied);

  /**
   * Takes one measurement: the sweep count's sweeps of a single sweep, polled until they are finished, and reads the trace. A timeout leaves
   * the measurement running, and the next call waits for it.
   *
   * @param timeout_ns the time allowed
   * @param trace the trace to fill
   * @param applied the settings of the measurement
   *
   * @return success, TIMEOUT, ABORTED, or BUFFER_TOO_SMALL with the points needed
   */
  Result acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied);

  /**
   * Fills the network analyzer's limits.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  Result limits(RfbenchSParametersLimits &limits) const;

  /**
   * Applies the requested network analyzer groups, entering its mode, and reads the settings back.
   *
   * @param requested the groups to change
   * @param applied the settings of the instrument now
   *
   * @return success, WRONG_MODE for a read in the spectrum analyzer mode, or why the request was refused
   */
  Result configure(RfbenchSParametersSettings const &requested, RfbenchSParametersSettings &applied);

  /**
   * Measures the parameters one after the other, one single measurement each, as magnitude and phase, and delivers them together. A
   * timeout leaves the measurement running, and the next call continues it.
   *
   * @param timeout_ns the time allowed
   * @param sweep the sweep to fill
   * @param applied the settings of the sweep
   *
   * @return success, TIMEOUT, ABORTED, WRONG_MODE in the spectrum analyzer mode, or BUFFER_TOO_SMALL with the points needed
   */
  Result acquire(std::int64_t timeout_ns, RfbenchSParametersSweep &sweep, RfbenchSParametersSettings &applied);

private:
  transport::Scpi scpi;
  rfbench::driver::AbortGate gate;
  std::string model;
  std::string serial;
  std::string firmware;
  std::string options;
  double max_frequency_hz = nan;
  RfbenchHost const *host;
  bool has_vna = false;
  Mode mode = Mode::spectrum;
  State state;
  VnaState vna;
  std::uint64_t generation = 1;
  std::optional<std::int64_t> sweep_start_ns; // a measurement was started and its trace is not read yet

  // A trace read that did not fit the engine's buffer, delivered by the next acquire.
  struct Ready {
    std::vector<float> levels;
    std::uint32_t flags;
    std::int64_t start_ns;
    std::int64_t end_ns;
  };
  std::optional<Ready> ready;

  // The parameters of a network analyzer sweep measured so far; complete once done holds every parameter.
  struct VnaSweep {
    std::vector<std::complex<float>> values; // the parameters in ascending bits, 631 points each
    std::uint32_t done;
    std::uint32_t flags;
    bool selected;                // the next parameter is selected
    bool measured;                // its measurement is complete and its status read
    std::vector<float> magnitude; // its magnitude trace, read before the phase trace
    std::int64_t start_ns;
    std::int64_t end_ns;
  };
  std::optional<VnaSweep> vna_sweep;

  // One finished single measurement.
  struct Sweep {
    std::uint32_t flags;
    std::int64_t start_ns;
    std::int64_t end_ns;
  };
  std::optional<std::chrono::steady_clock::time_point> late_until; // a query was abandoned and its reply may still come until then

  using Call = rfbench::driver::AbortGate::Call;

  /**
   * Sends a command and checks it.
   *
   * @param text the command
   *
   * @return success, or the failure
   */
  [[nodiscard]] Result command(std::string_view text);

  /**
   * Turns a failure of the transport into the driver's and remembers that an abandoned command or query may still get its reply.
   *
   * @param error what the transport reported
   *
   * @return the failure
   */
  [[nodiscard]] std::unexpected<rfbench::driver::Failure> lost(transport::Error const &error);

  /**
   * Sends a query.
   *
   * @param text the query
   *
   * @return the reply, or the failure
   */
  [[nodiscard]] Outcome<std::string> query(std::string_view text);

  /**
   * Waits until the reply to an abandoned query has come, so that the next query discards it instead of taking it for its own.
   *
   * @return success, or ABORTED
   */
  [[nodiscard]] Result settle();

  /**
   * Reads the spectrum analyzer's settings.
   *
   * @return success, or the failure
   */
  [[nodiscard]] Result read_state();

  /**
   * Enters an operating mode and waits until the FSH answers again, which takes up to 15 s.
   *
   * @param name the mode's SCPI name, "SAN"
   *
   * @return success, or the failure
   */
  [[nodiscard]] Result enter(std::string_view name);

  /**
   * Waits for the operation that *OPC marks: polls *ESR? until its operation complete bit is set.
   *
   * @param timeout how long to wait
   *
   * @return success, TIMEOUT, ABORTED, or the error the FSH reported meanwhile
   */
  [[nodiscard]] Result wait_complete(std::chrono::milliseconds timeout);

  /**
   * Stops the measurement that runs, so that a setting does not end it half way.
   *
   * @return success, or the failure
   */
  [[nodiscard]] Result stop_sweep();

  /**
   * Starts a single measurement unless one runs, waits for it and reads its status.
   *
   * @param timeout_ns the time allowed
   *
   * @return its times and flags, or TIMEOUT and ABORTED with the measurement left running, or the failure
   */
  [[nodiscard]] Outcome<Sweep> run_sweep(std::int64_t timeout_ns);

  /**
   * Reads a trace of 631 values.
   *
   * @param name TRACE1 or TRACE2
   *
   * @return the values, or the failure
   */
  [[nodiscard]] Outcome<std::vector<float>> read_trace(std::string_view name);

  /**
   * Reads the network analyzer's settings and calibration state.
   *
   * @return success, or the failure
   */
  [[nodiscard]] Result read_vna();

  /**
   * Switches modes and sets the new one up: the generator's level goes to its lowest before the network analyzer is left, and the engine
   * hears of the switch.
   *
   * @param next the mode to enter
   *
   * @return success, or the failure
   */
  [[nodiscard]] Result switch_mode(Mode next);

  /**
   * Copies the network analyzer's settings to a structure.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSParametersSettings &applied) const;

  /**
   * Copies the settings to a structure.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSpectrumSettings &applied) const;
};

Fsh::Fsh(std::unique_ptr<transport::Stream> stream, RfbenchHost const *host)
    : scpi{std::move(stream),
           {.terminator = "\n", .error_query = "SYST:ERR?", .errors = transport::ScpiErrors::queue, .timeout = 5s},
           [this] { return gate.aborted(); }},
      host{host} {}

Fsh::~Fsh() {
  Call const call{gate};
  std::ignore = outputs_off(); // an FSH that is gone has nothing to switch off
}

Outcome<std::unique_ptr<Fsh>> Fsh::make(std::unique_ptr<transport::Stream> stream, RfbenchHost const *host) {
  auto instrument = std::make_unique<Fsh>(std::move(stream), host);
  Fsh &self = *instrument;
  Call const call{self.gate};
  auto const identity = self.query("*IDN?");
  if(!identity.has_value()) {
    return std::unexpected{identity.error()};
  }
  // Rohde&Schwarz,FSH20,120655/030,V3.50
  auto const parts = split(*identity, ',');
  auto const *const known = parts.size() == 4 && parts[0] == "Rohde&Schwarz" ? find_value(models, parts[1]) : nullptr;
  if(known == nullptr) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "this is no R&S FSH4, FSH8, FSH13 or FSH20: it answers '" + *identity + "' to *IDN?");
  }
  self.model = known->first;
  self.max_frequency_hz = known->second;
  self.serial = parts[2];
  self.firmware = parts[3];
  auto const installed = self.query("*OPT?");
  if(!installed.has_value()) {
    return std::unexpected{installed.error()};
  }
  self.options = *installed;
  self.has_vna = std::ranges::contains(split(self.options, ','), std::string_view{"K42"});
  if(auto const cleared = self.scpi.write("*CLS"); !cleared.has_value()) {
    return from_transport(cleared.error());
  }
  auto const mode = self.query("INST?");
  if(!mode.has_value()) {
    return std::unexpected{mode.error()};
  }
  // any other mode may run the tracking generator
  self.mode = *mode == "SAN" ? Mode::spectrum : *mode == "NAN" ? Mode::vna : Mode::unknown;
  if(auto const off = self.outputs_off(); !off.has_value()) {
    return std::unexpected{off.error()};
  }
  for(char const *text : {"INIT:CONT OFF", "FORM ASC", "UNIT:POW DBM", "FREQ:MODE SWE"}) {
    if(auto const sent = self.command(text); !sent.has_value()) {
      return std::unexpected{sent.error()};
    }
  }
  if(auto const read = self.read_state(); !read.has_value()) {
    return std::unexpected{read.error()};
  }
  return instrument;
}

std::unexpected<rfbench::driver::Failure> Fsh::lost(transport::Error const &error) {
  if(error.status == transport::Status::aborted || error.status == transport::Status::timeout) {
    late_until = std::chrono::steady_clock::now() + late_reply_time;
  }
  return from_transport(error);
}

Result Fsh::command(std::string_view text) {
  auto const sent = scpi.command(text);
  if(!sent.has_value()) {
    return lost(sent.error());
  }
  return {};
}

Outcome<std::string> Fsh::query(std::string_view text) {
  auto reply = scpi.query(text);
  if(!reply.has_value()) {
    return lost(reply.error());
  }
  return std::move(*reply);
}

Result Fsh::settle() {
  while(late_until.has_value() && std::chrono::steady_clock::now() < *late_until) {
    if(gate.aborted()) {
      return fail(RFBENCH_ERROR_ABORTED, "aborted");
    }
    std::this_thread::sleep_for(5ms);
  }
  late_until.reset();
  return {};
}

Result Fsh::read_state() {
  auto const reply = query(settings_query);
  if(!reply.has_value()) {
    return std::unexpected{reply.error()};
  }
  auto const read = State::read(*reply);
  if(!read.has_value()) {
    return fail(RFBENCH_ERROR_DEVICE, "the FSH's settings are not what the driver asks for: '" + *reply + "'");
  }
  state = *read;
  return {};
}

Result Fsh::enter(std::string_view name) {
  if(auto const sent = scpi.write("INST " + std::string{name}); !sent.has_value()) {
    return lost(sent.error());
  }
  // The FSH answers nothing while it switches and queues -286 for each query it gets meanwhile: INST? is asked every second, and the
  // answer to an earlier one that comes late is the same answer.
  auto const deadline = std::chrono::steady_clock::now() + mode_switch_time;
  while(true) {
    if(auto const sent = scpi.write("INST?"); !sent.has_value()) {
      return lost(sent.error());
    }
    auto const reply = scpi.read_reply(mode_poll_time);
    if(!reply.has_value() && reply.error().status != transport::Status::timeout) {
      return lost(reply.error());
    }
    late_until = std::chrono::steady_clock::now() + late_reply_time; // another INST? may still be answered
    if(reply.has_value() && *reply == name) {
      if(auto const settled = settle(); !settled.has_value()) {
        return settled;
      }
      return command("*CLS"); // the queries that went unanswered left errors
    }
    if(std::chrono::steady_clock::now() >= deadline) {
      return fail(RFBENCH_ERROR_TIMEOUT, "the FSH did not enter the mode " + std::string{name} + " in time");
    }
    if(reply.has_value()) { // still the old mode
      if(auto const settled = settle(); !settled.has_value()) {
        return settled;
      }
    }
  }
}

Result Fsh::wait_complete(std::chrono::milliseconds timeout) {
  auto const deadline = std::chrono::steady_clock::now() + timeout;
  while(true) {
    auto const reply = query("*ESR?");
    if(!reply.has_value()) {
      return std::unexpected{reply.error()};
    }
    auto const status = parse_number(*reply);
    if(!status.has_value()) {
      return fail(RFBENCH_ERROR_DEVICE, "the FSH answers '" + *reply + "' to *ESR?");
    }
    auto const bits = static_cast<std::uint32_t>(*status);
    if((bits & 0x3CU) != 0) { // query, device, execution or command error
      if(auto const checked = scpi.check_errors(); !checked.has_value()) {
        return lost(checked.error());
      }
      return fail(RFBENCH_ERROR_DEVICE, "the FSH reports an error in its event status (" + *reply + ")");
    }
    if((bits & 1U) != 0) {
      return {};
    }
    auto const pause_end = std::min(deadline, std::chrono::steady_clock::now() + poll_interval);
    while(std::chrono::steady_clock::now() < pause_end) {
      if(gate.aborted()) {
        return fail(RFBENCH_ERROR_ABORTED, "aborted");
      }
      std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(5ms, pause_end - std::chrono::steady_clock::now()));
    }
    if(std::chrono::steady_clock::now() >= deadline) {
      return fail(RFBENCH_ERROR_TIMEOUT, "the measurement did not finish in time");
    }
  }
}

Result Fsh::stop_sweep() {
  ready.reset(); // a sweep read half way or not delivered belongs to the settings that end now
  vna_sweep.reset();
  if(!sweep_start_ns.has_value()) {
    return {};
  }
  sweep_start_ns.reset();
  if(auto const sent = command("ABOR"); !sent.has_value()) {
    return sent;
  }
  return command("*CLS"); // drops the operation complete bit the aborted measurement may still set
}

Result Fsh::identity(RfbenchIdentity &identity) const {
  identity.vendor = "Rohde & Schwarz";
  identity.model = model.c_str();
  identity.serial = serial.c_str();
  identity.firmware = firmware.c_str();
  identity.options = options.c_str();
  identity.capabilities = has_vna ? all_capabilities.data() : spectrum_mode.data();
  identity.active_capabilities = mode == Mode::spectrum ? spectrum_mode.data() : mode == Mode::vna ? vna_mode.data() : no_mode.data();
  return {};
}

Result Fsh::capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) const {
  if(index >= capability_count()) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("the FSH has {} capability instances", capability_count()));
  }
  info.index = 0;
  info.id = std::array{RFBENCH_SPECTRUM_V1, RFBENCH_DEVICE_SETTINGS_V1, RFBENCH_S_PARAMETERS_V1}.at(index);
  info.name = std::array{"analyzer", "settings", "vna"}.at(index);
  info.flags = index == 1 || mode == (index == 0 ? Mode::spectrum : Mode::vna) ? RFBENCH_CAPABILITY_ACTIVE : 0U;
  return {};
}

RfbenchCapability Fsh::capability_ops(std::uint32_t index) noexcept {
  switch(index < capability_count() ? index : 3U) {
  case 0:
    return {.self = this, .ops = &rfbench::driver::spectrum_v1<Fsh>};
  case 1:
    return {.self = this, .ops = &rfbench::driver::device_settings_v1<Fsh>};
  case 2:
    return {.self = this, .ops = &rfbench::driver::s_parameters_v1<Fsh>};
  default:
    return {};
  }
}

std::uint32_t Fsh::describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) noexcept {
  if(descriptor != nullptr && index < 2) {
    bool const source = index == 0;
    descriptor->type = source ? RFBENCH_VALUE_CHOICE : RFBENCH_VALUE_NUMBER;
    descriptor->name = source ? power_source_setting.data() : battery_setting.data();
    descriptor->label = source ? "Power source" : "Battery";
    descriptor->help = source ? "What powers the FSH: its power supply or its battery."
                              : "The battery's remaining charge; NaN when the FSH reports none, as on its power supply.";
    descriptor->unit = source ? "" : "%";
    descriptor->range = source ? RfbenchRange{.min = nan, .max = nan} : RfbenchRange{.min = 0, .max = 100};
    descriptor->choices = source ? power_sources.data() : nullptr;
    descriptor->flags = RFBENCH_SETTING_READ_ONLY;
  }
  return 2;
}

Result Fsh::get(std::string_view name, RfbenchValue &value) {
  Call const call{gate};
  if(name != power_source_setting && name != battery_setting) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the FSH has no setting " + std::string{name});
  }
  if(auto const settled = settle(); !settled.has_value()) {
    return settled;
  }
  if(name == power_source_setting) {
    auto const reply = query("SYST:POW:SOUR?");
    if(!reply.has_value()) {
      return std::unexpected{reply.error()};
    }
    if(*reply != "ADAP" && *reply != "BATT") {
      return fail(RFBENCH_ERROR_DEVICE, "the FSH answers '" + *reply + "' to SYST:POW:SOUR?");
    }
    value = rfbench::driver::text_value(RFBENCH_VALUE_CHOICE, power_sources[*reply == "ADAP" ? 0 : 1]);
    return {};
  }
  auto const reply = query("SYST:POW:STAT?");
  if(!reply.has_value()) {
    return std::unexpected{reply.error()};
  }
  auto const percent = parse_number(*reply);
  bool const none = percent.has_value() && *percent > 9.9e37; // SCPI's not-a-number, 9.91e37
  if(!percent.has_value() || !(none || (*percent >= 0 && *percent <= 100))) {
    return fail(RFBENCH_ERROR_DEVICE, "the FSH answers '" + *reply + "' to SYST:POW:STAT?");
  }
  value = rfbench::driver::number_value(none ? nan : *percent);
  return {};
}

Result Fsh::set(std::string_view name, RfbenchValue const & /*requested*/, RfbenchValue & /*applied*/) {
  if(name != power_source_setting && name != battery_setting) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the FSH has no setting " + std::string{name});
  }
  return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " is read-only");
}

Result Fsh::outputs_off() { return switch_mode(Mode::spectrum); }

Result Fsh::switch_mode(Mode next) {
  if(next == mode) {
    return {};
  }
  if(auto const settled = settle(); !settled.has_value()) {
    return settled;
  }
  Mode const previous = std::exchange(mode, Mode::unknown); // until the FSH answers in the new mode
  sweep_start_ns.reset();
  ready.reset();
  vna_sweep.reset();
  ++generation;
  if(previous != Mode::spectrum) {
    // the generator's lowest level before leaving; a failure here (the FSH outside its network analyzer refuses it) stops no switch
    std::ignore = command(fmt::format("SOUR:TG:POW {:.0f}", lowest_stimulus_dbm));
  }
  if(auto const entered = enter(next == Mode::spectrum ? "SAN" : "NAN"); !entered.has_value()) {
    return entered;
  }
  mode = next;
  if(host != nullptr && host->event != nullptr) {
    host->event(host->context, RFBENCH_EVENT_MODE_CHANGED, next == Mode::spectrum ? RFBENCH_SPECTRUM_V1 : RFBENCH_S_PARAMETERS_V1, 0,
                next == Mode::spectrum ? "spectrum analyzer" : "network analyzer");
  }
  // the known state of the mode: single sweeps, traces in ASCII; the network analyzer measures vectors as magnitude and phase
  // the generator runs at the level the FSH kept from before until the lowest level is set first
  std::vector<std::string> setup;
  if(next == Mode::vna) {
    setup.push_back(fmt::format("SOUR:TG:POW {:.0f}", lowest_stimulus_dbm));
  }
  setup.insert(setup.end(), {"INIT:CONT OFF", "FORM ASC"});
  if(next == Mode::vna) {
    setup.insert(setup.end(), {"MEAS:MODE VECT", "MEAS:FORM MPH"});
  } else {
    setup.insert(setup.end(), {"UNIT:POW DBM", "FREQ:MODE SWE"});
  }
  for(std::string const &text : setup) {
    if(auto const sent = command(text); !sent.has_value()) {
      return sent;
    }
  }
  return next == Mode::spectrum ? read_state() : read_vna();
}

Result Fsh::limits(RfbenchSpectrumLimits &limits) const {
  limits.fields = spectrum_fields;
  limits.frequency_hz = {.min = 9e3, .max = max_frequency_hz};
  limits.span_hz = {.min = 0, .max = max_frequency_hz};
  limits.points = {.min = sweep_points, .max = sweep_points};
  limits.points_values = points_values.data();
  limits.points_value_count = static_cast<std::uint32_t>(points_values.size());
  limits.rbw_hz = {.min = rbw_values.front(), .max = rbw_values.back()};
  limits.rbw_values = rbw_values.data();
  limits.rbw_value_count = static_cast<std::uint32_t>(rbw_values.size());
  limits.rbw_enbw_ratio = nan;
  limits.vbw_hz = {.min = vbw_values.front(), .max = vbw_values.back()};
  limits.reference_level_dbm = {.min = -120, .max = 30};
  limits.attenuation_db = {.min = 0, .max = 40};
  limits.attenuation_step_db = 5;
  for(auto const &[name, value] : detectors) {
    limits.detectors |= 1U << value;
  }
  for(auto const &[name, value] : trace_modes) {
    limits.trace_modes |= 1U << value;
  }
  limits.triggers = 1U << RFBENCH_TRIGGER_SOURCE_CHANNEL | 1U << RFBENCH_TRIGGER_SOURCE_EXTERNAL;
  limits.frequency_references = 1U << RFBENCH_REFERENCE_INTERNAL | 1U << RFBENCH_REFERENCE_EXTERNAL;
  limits.sweep_time_s = {.min = 0.069, .max = 1000};
  limits.average_count = {.min = 1, .max = 999};
  limits.unit = RFBENCH_UNIT_DBM;
  return {};
}

void Fsh::report(RfbenchSpectrumSettings &applied) const {
  applied.fields = spectrum_fields;
  applied.center_hz = state.center_hz;
  applied.span_hz = state.span_hz;
  applied.points = sweep_points;
  applied.rbw_hz = state.rbw_hz;
  applied.rbw_auto = state.rbw_auto;
  applied.vbw_hz = state.vbw_hz;
  applied.vbw_auto = state.vbw_auto;
  applied.detector = state.detector;
  applied.trace_mode = state.trace_mode;
  applied.average_count = state.sweep_count;
  applied.reference_level_dbm = state.reference_level_dbm;
  applied.reference_level_offset_db = state.reference_level_offset_db;
  applied.attenuation_db = state.attenuation_db;
  applied.attenuation_auto = state.attenuation_auto;
  applied.preamp = state.preamp;
  applied.sweep_time_s = state.sweep_time_s;
  applied.sweep_time_auto = state.sweep_time_auto;
  applied.input_impedance_ohm = state.input_impedance_ohm;
  applied.frequency_reference = state.external_reference ? RFBENCH_REFERENCE_EXTERNAL : RFBENCH_REFERENCE_INTERNAL;
  applied.external_reference_hz = state.external_reference ? external_reference_hz : nan;
  applied.trigger = RfbenchTrigger{.struct_size = sizeof(RfbenchTrigger),
                                   .source = state.external_trigger ? RFBENCH_TRIGGER_SOURCE_EXTERNAL : RFBENCH_TRIGGER_SOURCE_CHANNEL,
                                   .type = RFBENCH_TRIGGER_TYPE_EDGE,
                                   .source_index = 0,
                                   .slope = state.falling_slope ? RFBENCH_SLOPE_FALLING : RFBENCH_SLOPE_RISING,
                                   .mode = state.external_trigger ? RFBENCH_TRIGGER_MODE_NORMAL : RFBENCH_TRIGGER_MODE_AUTO,
                                   .time = {},
                                   .level = nan,
                                   .position = 0,
                                   .holdoff_s = nan,
                                   .period_s = nan};
  applied.settings_generation = generation;
}

Result Fsh::configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied) {
  Call const call{gate};
  report(applied);
  if(auto const settled = settle(); !settled.has_value()) {
    return settled;
  }
  if(requested.fields == 0) {
    if(mode != Mode::spectrum) {
      return fail(RFBENCH_ERROR_WRONG_MODE, "the FSH is no spectrum analyzer now");
    }
    return {};
  }
  if(std::uint64_t const unknown = requested.fields & ~spectrum_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the FSH's spectrum analyzer does not have this setting", unknown & -unknown);
  }
  auto const has = [&](RfbenchSpectrumField field) { return (requested.fields & field) != 0; };
  auto const one_of = [](auto const &values, double value) { return std::ranges::find(values, value) != values.end(); };
  // the comparisons are written so that NaN fails them; the FSH would round or clamp a value outside its steps instead of refusing it
  if(has(RFBENCH_SPECTRUM_FREQUENCY) && !(requested.span_hz >= 0 && requested.center_hz - requested.span_hz / 2 >= 0 &&
                                          requested.center_hz + requested.span_hz / 2 <= max_frequency_hz && requested.center_hz >= 9e3 &&
                                          (requested.span_hz == 0 || requested.span_hz >= 10))) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                fmt::format("the frequency range must lie within 0 to {:g} Hz with a center of at least 9 kHz, and the span be 0 or at least 10 Hz",
                            max_frequency_hz),
                RFBENCH_SPECTRUM_FREQUENCY);
  }
  if(has(RFBENCH_SPECTRUM_POINTS) && requested.points != sweep_points) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the FSH sweeps 631 points", RFBENCH_SPECTRUM_POINTS);
  }
  if(has(RFBENCH_SPECTRUM_RBW) && !requested.rbw_auto && !one_of(rbw_values, requested.rbw_hz)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the RBW is 1 Hz to 3 MHz in 1-3 steps, 200 kHz or 5 MHz", RFBENCH_SPECTRUM_RBW);
  }
  if(has(RFBENCH_SPECTRUM_VBW) && !requested.vbw_auto && !one_of(vbw_values, requested.vbw_hz)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the VBW is 1 Hz to 3 MHz in 1-3 steps", RFBENCH_SPECTRUM_VBW);
  }
  auto const *const detector = find_value(detectors, requested.detector);
  if(has(RFBENCH_SPECTRUM_DETECTOR) && detector == nullptr) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the detector is auto peak, peak, negative peak, sample or RMS", RFBENCH_SPECTRUM_DETECTOR);
  }
  auto const *const mode = find_value(trace_modes, requested.trace_mode);
  if(has(RFBENCH_SPECTRUM_TRACE_MODE) && (mode == nullptr || !(requested.average_count >= 1 && requested.average_count <= 999))) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the trace mode is clear write, max hold, min hold or average, over 1 to 999 sweeps",
                RFBENCH_SPECTRUM_TRACE_MODE);
  }
  if(has(RFBENCH_SPECTRUM_REFERENCE_LEVEL) && !(requested.reference_level_dbm >= -120 && requested.reference_level_dbm <= 30)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the reference level is -120 to 30 dBm", RFBENCH_SPECTRUM_REFERENCE_LEVEL);
  }
  if(has(RFBENCH_SPECTRUM_REFERENCE_LEVEL_OFFSET) && !(requested.reference_level_offset_db >= -200 && requested.reference_level_offset_db <= 200)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the reference level offset is -200 to 200 dB", RFBENCH_SPECTRUM_REFERENCE_LEVEL_OFFSET);
  }
  if(has(RFBENCH_SPECTRUM_ATTENUATION) && !requested.attenuation_auto &&
     !(requested.attenuation_db >= 0 && requested.attenuation_db <= 40 && std::fmod(requested.attenuation_db, 5) == 0)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the attenuation is 0 to 40 dB in 5 dB steps", RFBENCH_SPECTRUM_ATTENUATION);
  }
  if(has(RFBENCH_SPECTRUM_SWEEP_TIME) && !requested.sweep_time_auto && !(requested.sweep_time_s >= 0.069 && requested.sweep_time_s <= 1000)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the sweep time is 69 ms to 1000 s", RFBENCH_SPECTRUM_SWEEP_TIME);
  }
  RfbenchTrigger const &trigger = requested.trigger;
  bool const free_run = trigger.source == RFBENCH_TRIGGER_SOURCE_CHANNEL && trigger.mode == RFBENCH_TRIGGER_MODE_AUTO;
  bool const external = trigger.source == RFBENCH_TRIGGER_SOURCE_EXTERNAL && trigger.mode == RFBENCH_TRIGGER_MODE_NORMAL &&
                        trigger.source_index == 0 && (trigger.slope == RFBENCH_SLOPE_RISING || trigger.slope == RFBENCH_SLOPE_FALLING);
  if(has(RFBENCH_SPECTRUM_TRIGGER) && (trigger.type != RFBENCH_TRIGGER_TYPE_EDGE || !(free_run || external) || !std::isnan(trigger.holdoff_s))) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the sweep runs free (channel source, auto mode) or waits for the external input's rising or falling edge",
                RFBENCH_SPECTRUM_TRIGGER);
  }
  if(has(RFBENCH_SPECTRUM_INPUT_IMPEDANCE) && requested.input_impedance_ohm != 50 && requested.input_impedance_ohm != 75) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the input impedance is 50 or 75 ohm (75 with a matching pad)", RFBENCH_SPECTRUM_INPUT_IMPEDANCE);
  }
  bool const external_reference = requested.frequency_reference == RFBENCH_REFERENCE_EXTERNAL;
  if(has(RFBENCH_SPECTRUM_FREQUENCY_REFERENCE) && !(requested.frequency_reference == RFBENCH_REFERENCE_INTERNAL ||
                                                    (external_reference && requested.external_reference_hz == external_reference_hz))) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the frequency reference is internal or an external 10 MHz", RFBENCH_SPECTRUM_FREQUENCY_REFERENCE);
  }
  std::vector<std::string> commands;
  if(has(RFBENCH_SPECTRUM_FREQUENCY)) {
    // the span first, so that the center is not refused for a range the old span would push out of the instrument's
    commands.push_back(fmt::format("FREQ:SPAN {:.3f}", requested.span_hz));
    commands.push_back(fmt::format("FREQ:CENT {:.3f}", requested.center_hz));
  }
  if(has(RFBENCH_SPECTRUM_RBW)) {
    commands.push_back(requested.rbw_auto ? "BAND:AUTO ON" : fmt::format("BAND {:.0f}", requested.rbw_hz));
  }
  if(has(RFBENCH_SPECTRUM_VBW)) {
    commands.push_back(requested.vbw_auto ? "BAND:VID:AUTO ON" : fmt::format("BAND:VID {:.0f}", requested.vbw_hz));
  }
  if(has(RFBENCH_SPECTRUM_TRACE_MODE)) { // before the detector, which the trace mode couples
    commands.push_back("DISP:TRAC:MODE " + std::string{mode->first});
    commands.push_back(fmt::format("SWE:COUN {}", requested.average_count));
  }
  if(has(RFBENCH_SPECTRUM_DETECTOR)) {
    commands.push_back("DET " + std::string{detector->first});
  }
  if(has(RFBENCH_SPECTRUM_ATTENUATION) && requested.attenuation_auto) { // before the reference level, which then sets the attenuation
    commands.emplace_back("INP:ATT:AUTO ON");
  }
  if(has(RFBENCH_SPECTRUM_REFERENCE_LEVEL_OFFSET)) {
    commands.push_back(fmt::format("DISP:TRAC:Y:RLEV:OFFS {:g}", requested.reference_level_offset_db));
  }
  if(has(RFBENCH_SPECTRUM_REFERENCE_LEVEL)) {
    commands.push_back(fmt::format("DISP:TRAC:Y:RLEV {:g}", requested.reference_level_dbm));
  }
  if(has(RFBENCH_SPECTRUM_ATTENUATION) && !requested.attenuation_auto) {
    commands.push_back(fmt::format("INP:ATT {:g}", requested.attenuation_db));
  }
  if(has(RFBENCH_SPECTRUM_PREAMP)) {
    commands.push_back(requested.preamp ? "INP:GAIN:STAT ON" : "INP:GAIN:STAT OFF");
  }
  if(has(RFBENCH_SPECTRUM_SWEEP_TIME)) {
    commands.push_back(requested.sweep_time_auto ? "SWE:TIME:AUTO ON" : fmt::format("SWE:TIME {:g}", requested.sweep_time_s));
  }
  if(has(RFBENCH_SPECTRUM_TRIGGER)) {
    commands.push_back(external ? "TRIG:SOUR EXT" : "TRIG:SOUR IMM");
    if(external) {
      commands.push_back(trigger.slope == RFBENCH_SLOPE_FALLING ? "TRIG:SLOP NEG" : "TRIG:SLOP POS");
    }
  }
  if(has(RFBENCH_SPECTRUM_INPUT_IMPEDANCE)) {
    commands.push_back(fmt::format("INP:IMP {:.0f}", requested.input_impedance_ohm));
  }
  if(has(RFBENCH_SPECTRUM_FREQUENCY_REFERENCE)) {
    commands.push_back(external_reference ? "ROSC:SOUR EXT" : "ROSC:SOUR INT");
  }
  Result result = stop_sweep();
  if(result.has_value()) {
    result = switch_mode(Mode::spectrum);
  }
  for(std::string const &text : commands) {
    if(!result.has_value()) {
      break;
    }
    result = command(text);
  }
  ++generation; // a sent setting ends the measurement's settings
  if(auto const read = read_state(); result.has_value() && !read.has_value()) {
    result = read;
  }
  report(applied);
  return result;
}

Outcome<Fsh::Sweep> Fsh::run_sweep(std::int64_t timeout_ns) {
  if(!sweep_start_ns.has_value()) {
    // *CLS clears the event status and the questionable registers, so that what they hold afterwards belongs to this measurement
    if(auto const sent = scpi.write("*CLS;:INIT;*OPC"); !sent.has_value()) {
      return from_transport(sent.error());
    }
    sweep_start_ns = now_ns();
  }
  if(auto const done = wait_complete(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::nanoseconds{timeout_ns}));
     !done.has_value()) {
    if(done.error().status != RFBENCH_ERROR_TIMEOUT && done.error().status != RFBENCH_ERROR_ABORTED) {
      sweep_start_ns.reset();
    }
    return std::unexpected{done.error()};
  }
  Sweep sweep{.flags = 0, .start_ns = *sweep_start_ns, .end_ns = now_ns()};
  sweep_start_ns.reset();
  auto const status = query("STAT:QUES?;:STAT:QUES:POW?");
  if(!status.has_value()) {
    return std::unexpected{status.error()};
  }
  auto const registers = split(*status, ';');
  auto const questionable = registers.size() == 2 ? parse_number(registers[0]) : std::nullopt;
  auto const power = registers.size() == 2 ? parse_number(registers[1]) : std::nullopt;
  if(!questionable.has_value() || !power.has_value()) {
    return fail(RFBENCH_ERROR_DEVICE, "the FSH answers '" + *status + "' to its status registers");
  }
  sweep.flags = ((static_cast<std::uint32_t>(*questionable) & (uncal_bit | temperature_bit)) != 0 ? RFBENCH_RESULT_UNCALIBRATED : 0U) |
                ((static_cast<std::uint32_t>(*power) & overload_bit) != 0 ? RFBENCH_RESULT_OVERLOAD : 0U);
  return sweep;
}

Outcome<std::vector<float>> Fsh::read_trace(std::string_view name) {
  auto const data = query("TRAC:DATA? " + std::string{name});
  if(!data.has_value()) {
    return std::unexpected{data.error()};
  }
  auto const values = split(*data, ',');
  if(values.size() != sweep_points) {
    return fail(RFBENCH_ERROR_DEVICE, fmt::format("the FSH's {} has {} points instead of {}", name, values.size(), sweep_points));
  }
  std::vector<float> levels;
  levels.reserve(values.size());
  for(std::string_view const text : values) {
    auto const level = parse_number(text);
    if(!level.has_value()) {
      return fail(RFBENCH_ERROR_DEVICE, "the FSH's " + std::string{name} + " has a point that is no number");
    }
    levels.push_back(static_cast<float>(*level));
  }
  return levels;
}

Result Fsh::acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied) {
  Call const call{gate};
  report(applied);
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  if(auto const settled = settle(); !settled.has_value()) {
    return settled;
  }
  if(mode != Mode::spectrum) {
    return fail(RFBENCH_ERROR_WRONG_MODE, "the FSH is no spectrum analyzer now");
  }
  if(!ready.has_value()) {
    auto const sweep = run_sweep(timeout_ns);
    if(!sweep.has_value()) {
      return std::unexpected{sweep.error()};
    }
    auto levels = read_trace("TRACE1");
    if(!levels.has_value()) {
      return std::unexpected{levels.error()};
    }
    ready = Ready{.levels = *std::move(levels), .flags = sweep->flags, .start_ns = sweep->start_ns, .end_ns = sweep->end_ns};
  }
  trace.points = sweep_points;
  if(rfbench::driver::buffer_capacity(trace.levels, sizeof(float)) < trace.points) {
    return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, "the trace has 631 points");
  }
  std::ranges::copy(ready->levels, rfbench::driver::buffer_channel<float>(trace.levels, 0));
  trace.start = {.ns = ready->start_ns, .fs = 0, .source = RFBENCH_TIME_HOST};
  trace.end = {.ns = ready->end_ns, .fs = 0, .source = RFBENCH_TIME_HOST};
  trace.flags = ready->flags;
  ready.reset();
  trace.levels.channels = 1; // the auto peak detector's trace holds its positive peaks only
  trace.start_hz = state.center_hz - state.span_hz / 2;
  trace.stop_hz = state.center_hz + state.span_hz / 2;
  trace.level_accuracy_db = nan;
  trace.unit = RFBENCH_UNIT_DBM;
  trace.calibration = RFBENCH_CALIBRATION_INSTRUMENT;
  trace.settings_generation = generation;
  return {};
}

Result Fsh::read_vna() {
  // CAL:STAT? answers only after a sweep in the current settings: the acquire reads it
  auto const reply = query("FREQ:STAR?;:FREQ:STOP?;:BAND?;:SOUR:TG:POW?;:SWE:COUN?;:DISP:TRAC:MODE?;:CAL:MODE?");
  if(!reply.has_value()) {
    return std::unexpected{reply.error()};
  }
  auto const parts = split(*reply, ';');
  std::array<double, 5> numbers{};
  for(std::size_t index = 0; index < numbers.size() && parts.size() == 7; ++index) {
    auto const value = parse_number(parts[index]);
    numbers[index] = value.value_or(nan);
  }
  if(parts.size() != 7 || std::ranges::any_of(numbers, [](double value) { return std::isnan(value); }) || (parts[6] != "0" && parts[6] != "1")) {
    return fail(RFBENCH_ERROR_DEVICE, "the FSH's network analyzer settings are not what the driver asks for: '" + *reply + "'");
  }
  vna.start_hz = numbers[0];
  vna.stop_hz = numbers[1];
  vna.if_bandwidth_hz = numbers[2];
  vna.stimulus_dbm = numbers[3];
  vna.average_count = parts[5] == "AVER" ? static_cast<std::uint32_t>(std::max(1.0, numbers[4])) : 1U;
  vna.user_calibrated = parts[6] == "1";
  return {};
}

Result Fsh::limits(RfbenchSParametersLimits &limits) const {
  limits.ports = 2;
  limits.fields = vna_fields;
  limits.parameters = s12 | s22;
  limits.frequency_hz = {.min = vna_min_hz, .max = std::min(vna_max_hz, max_frequency_hz)};
  limits.points = {.min = sweep_points, .max = sweep_points};
  limits.if_bandwidth_hz = {.min = if_bandwidth_values.front(), .max = if_bandwidth_values.back()};
  limits.stimulus_level_dbm = {.min = lowest_stimulus_dbm, .max = 0};
  limits.average_count = {.min = 1, .max = 999};
  limits.reference_impedance_ohm = 50;
  return {};
}

void Fsh::report(RfbenchSParametersSettings &applied) const {
  applied.fields = vna_fields;
  applied.start_hz = vna.start_hz;
  applied.stop_hz = vna.stop_hz;
  applied.points = sweep_points;
  applied.if_bandwidth_hz = vna.if_bandwidth_hz;
  applied.stimulus_level_dbm = vna.stimulus_dbm;
  applied.parameters = vna.parameters;
  applied.average_count = vna.average_count;
  applied.settings_generation = generation;
}

Result Fsh::configure(RfbenchSParametersSettings const &requested, RfbenchSParametersSettings &applied) {
  Call const call{gate};
  report(applied);
  if(auto const settled = settle(); !settled.has_value()) {
    return settled;
  }
  if(requested.fields == 0) {
    if(mode != Mode::vna) {
      return fail(RFBENCH_ERROR_WRONG_MODE, "the FSH is no network analyzer now");
    }
    return {};
  }
  if(std::uint64_t const unknown = requested.fields & ~vna_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the FSH's network analyzer does not have this setting", unknown & -unknown);
  }
  auto const has = [&](RfbenchSParametersField field) { return (requested.fields & field) != 0; };
  double const top_hz = std::min(vna_max_hz, max_frequency_hz);
  // the comparisons are written so that NaN fails them; the FSH would round a value between its steps instead of refusing it
  if(has(RFBENCH_S_PARAMETERS_FREQUENCY) &&
     !(requested.start_hz >= vna_min_hz && requested.start_hz < requested.stop_hz && requested.stop_hz <= top_hz)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("the sweep must rise within {:g} to {:g} Hz", vna_min_hz, top_hz),
                RFBENCH_S_PARAMETERS_FREQUENCY);
  }
  if(has(RFBENCH_S_PARAMETERS_POINTS) && requested.points != sweep_points) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the FSH sweeps 631 points", RFBENCH_S_PARAMETERS_POINTS);
  }
  if(has(RFBENCH_S_PARAMETERS_IF_BANDWIDTH) && std::ranges::find(if_bandwidth_values, requested.if_bandwidth_hz) == if_bandwidth_values.end()) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the IF bandwidth is 10 Hz to 3 MHz in 1-3 steps, or 200 kHz", RFBENCH_S_PARAMETERS_IF_BANDWIDTH);
  }
  if(has(RFBENCH_S_PARAMETERS_STIMULUS_LEVEL) && !(requested.stimulus_level_dbm >= lowest_stimulus_dbm && requested.stimulus_level_dbm <= 0 &&
                                                   std::round(requested.stimulus_level_dbm) == requested.stimulus_level_dbm)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the stimulus level is -40 to 0 dBm in 1 dB steps", RFBENCH_S_PARAMETERS_STIMULUS_LEVEL);
  }
  if(has(RFBENCH_S_PARAMETERS_PARAMETERS) && (requested.parameters == 0 || (requested.parameters & ~(s12 | s22)) != 0)) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the FSH measures S12 (port 2 into port 1) and S22", RFBENCH_S_PARAMETERS_PARAMETERS);
  }
  if(has(RFBENCH_S_PARAMETERS_AVERAGING) && !(requested.average_count >= 1 && requested.average_count <= 999)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the average is over 1 to 999 sweeps", RFBENCH_S_PARAMETERS_AVERAGING);
  }
  Result result = stop_sweep();
  if(result.has_value()) {
    result = switch_mode(Mode::vna);
  }
  std::vector<std::string> commands;             // built in the network analyzer, whose stop frequency orders the frequency commands
  if(has(RFBENCH_S_PARAMETERS_STIMULUS_LEVEL)) { // first, so that a lower level holds before anything else is swept
    commands.push_back(fmt::format("SOUR:TG:POW {:.0f}", requested.stimulus_level_dbm));
  }
  if(has(RFBENCH_S_PARAMETERS_FREQUENCY)) {
    // the start first when the sweep moves up, the stop first when it moves down, so that start stays below stop
    bool const up = requested.start_hz >= vna.stop_hz;
    std::string const start = fmt::format("FREQ:STAR {:.0f}", requested.start_hz);
    std::string const stop = fmt::format("FREQ:STOP {:.0f}", requested.stop_hz);
    commands.push_back(up ? stop : start);
    commands.push_back(up ? start : stop);
  }
  if(has(RFBENCH_S_PARAMETERS_IF_BANDWIDTH)) {
    commands.push_back(fmt::format("BAND {:.0f}", requested.if_bandwidth_hz));
  }
  if(has(RFBENCH_S_PARAMETERS_AVERAGING)) {
    commands.emplace_back(requested.average_count > 1 ? "DISP:TRAC:MODE AVER" : "DISP:TRAC:MODE WRIT");
    commands.push_back(fmt::format("SWE:COUN {}", requested.average_count));
  }
  for(std::string const &text : commands) {
    if(!result.has_value()) {
      break;
    }
    result = command(text);
  }
  if(result.has_value() && has(RFBENCH_S_PARAMETERS_PARAMETERS)) {
    vna.parameters = requested.parameters;
  }
  ++generation;
  if(mode == Mode::vna) {
    if(auto const read = read_vna(); result.has_value() && !read.has_value()) {
      result = read;
    }
  }
  report(applied);
  return result;
}

Result Fsh::acquire(std::int64_t timeout_ns, RfbenchSParametersSweep &sweep, RfbenchSParametersSettings &applied) {
  Call const call{gate};
  report(applied);
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  if(auto const settled = settle(); !settled.has_value()) {
    return settled;
  }
  if(mode != Mode::vna) {
    return fail(RFBENCH_ERROR_WRONG_MODE, "the FSH is no network analyzer now");
  }
  auto const deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds{timeout_ns};
  if(!vna_sweep.has_value()) {
    vna_sweep =
        VnaSweep{.values = {}, .done = 0, .flags = 0, .selected = false, .measured = false, .magnitude = {}, .start_ns = now_ns(), .end_ns = 0};
  }
  // Each step is resumable and the deadline is checked between them, so that a call returns soon after its timeout: a sweep of two
  // parameters takes several engine slices, and selecting a parameter or reading a trace alone takes a quarter to half a second.
  bool first_step = true;
  auto const late = [&] {
    bool const stop = !first_step && std::chrono::steady_clock::now() >= deadline;
    first_step = false;
    return stop;
  };
  for(auto const &[bit, name] : vna_parameters) {
    if((vna.parameters & bit) == 0 || (vna_sweep->done & bit) != 0) {
      continue;
    }
    if(!vna_sweep->selected) {
      if(late()) {
        return fail(RFBENCH_ERROR_TIMEOUT, "the sweep is not complete yet");
      }
      if(auto const selected = command("MEAS:FUNC:SEL " + std::string{name}); !selected.has_value()) {
        return selected;
      }
      vna_sweep->selected = true;
    }
    if(!vna_sweep->measured) {
      if(late()) {
        return fail(RFBENCH_ERROR_TIMEOUT, "the sweep is not complete yet");
      }
      auto const left =
          std::max<std::int64_t>(0, std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - std::chrono::steady_clock::now()).count());
      auto const measured = run_sweep(left);
      if(!measured.has_value()) {
        return std::unexpected{measured.error()};
      }
      auto const calibration = query("CAL:STAT?"); // APPR: the calibration is interpolated for these settings
      if(!calibration.has_value()) {
        return std::unexpected{calibration.error()};
      }
      vna_sweep->flags |= measured->flags | (*calibration == "NORM" ? 0U : RFBENCH_RESULT_UNCALIBRATED);
      vna_sweep->end_ns = measured->end_ns;
      vna_sweep->measured = true;
    }
    if(vna_sweep->magnitude.empty()) {
      if(late()) {
        return fail(RFBENCH_ERROR_TIMEOUT, "the sweep is not complete yet");
      }
      auto magnitude = read_trace("TRACE1");
      if(!magnitude.has_value()) {
        return std::unexpected{magnitude.error()};
      }
      vna_sweep->magnitude = std::move(*magnitude);
    }
    if(late()) {
      return fail(RFBENCH_ERROR_TIMEOUT, "the sweep is not complete yet");
    }
    auto const phase = read_trace("TRACE2");
    if(!phase.has_value()) {
      return std::unexpected{phase.error()};
    }
    for(std::size_t point = 0; point < sweep_points; ++point) { // dB and degrees into a linear complex value
      double const radians = static_cast<double>((*phase)[point]) * std::numbers::pi / 180.0;
      vna_sweep->values.push_back(std::polar(static_cast<float>(std::pow(10.0, vna_sweep->magnitude[point] / 20.0)), static_cast<float>(radians)));
    }
    vna_sweep->done |= bit;
    vna_sweep->selected = false;
    vna_sweep->measured = false;
    vna_sweep->magnitude.clear();
  }
  auto const count = static_cast<std::uint32_t>(std::popcount(vna.parameters));
  sweep.points = sweep_points;
  sweep.parameters = vna.parameters;
  std::uint64_t const stride = sweep.data.channel_stride_bytes != 0 ? sweep.data.channel_stride_bytes : sizeof(std::complex<float>) * sweep_points;
  if(sweep.data.format != RFBENCH_SAMPLES_CF32 || stride < sizeof(std::complex<float>) * sweep_points ||
     sweep.data.capacity_bytes < stride * (count - 1) + sizeof(std::complex<float>) * sweep_points) {
    return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, fmt::format("the sweep has {} parameters of 631 points", count));
  }
  auto *const bytes = static_cast<std::byte *>(sweep.data.data);
  for(std::uint32_t channel = 0; channel < count; ++channel) {
    std::ranges::copy(std::span{vna_sweep->values}.subspan(std::size_t{channel} * sweep_points, sweep_points),
                      reinterpret_cast<std::complex<float> *>(
                          bytes + stride * channel)); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): CF32 is std::complex<float>
  }
  sweep.data.channels = count;
  sweep.flags = vna_sweep->flags;
  sweep.start_hz = vna.start_hz;
  sweep.stop_hz = vna.stop_hz;
  sweep.reference_impedance_ohm = 50;
  sweep.start = {.ns = vna_sweep->start_ns, .fs = 0, .source = RFBENCH_TIME_HOST};
  sweep.end = {.ns = vna_sweep->end_ns, .fs = 0, .source = RFBENCH_TIME_HOST};
  sweep.calibration = vna.user_calibrated ? RFBENCH_CALIBRATION_USER : RFBENCH_CALIBRATION_INSTRUMENT;
  sweep.settings_generation = generation;
  vna_sweep.reset();
  return {};
}

/**
 * Opens the instrument at an address.
 *
 * @param host the engine's services
 * @param address "fsh:<host>[:<port>][?record=<file>]" or "fsh:replay=<file>"
 *
 * @return the instrument, or why it cannot be opened
 */
[[nodiscard]] Outcome<std::unique_ptr<Fsh>> open_address(RfbenchHost const *host, std::string_view address) {
  address.remove_prefix(std::min(address.find(':') + 1, address.size()));
  if(address.starts_with("replay=")) {
    auto stream = transport::replay(std::string{address.substr(7)});
    if(!stream.has_value()) {
      return from_transport(stream.error());
    }
    return Fsh::make(std::move(*stream), host);
  }
  auto const question = address.find('?');
  std::string_view const location = address.substr(0, question);
  std::optional<std::string_view> option;
  if(question != std::string_view::npos) {
    option = address.substr(question + 1);
    if(!option->starts_with("record=")) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the only option of the address is ?record=<file>");
    }
  }
  auto const colon = location.find(':');
  std::string const name{location.substr(0, colon)};
  std::uint16_t port = scpi_port;
  if(colon != std::string_view::npos) {
    std::string_view const digits = location.substr(colon + 1);
    auto const [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), port);
    if(error != std::errc{} || end != digits.data() + digits.size() || digits.empty()) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the port in '" + std::string{location} + "' is no number from 0 to 65535");
    }
  }
  if(name.empty()) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the address names no host: fsh:<host>[:<port>]");
  }
  auto connected = transport::TcpSocket::connect(name, port, connect_time);
  if(!connected.has_value()) {
    return from_transport(connected.error());
  }
  std::unique_ptr<transport::Stream> stream = std::make_unique<transport::TcpSocket>(*std::move(connected));
  if(option.has_value()) {
    auto recorder = transport::record(std::move(stream), std::string{option->substr(7)});
    if(!recorder.has_value()) {
      return from_transport(recorder.error());
    }
    stream = std::move(*recorder);
  }
  return Fsh::make(std::move(stream), host);
}

RfbenchStatus discover(RfbenchHost const *, RfbenchDeviceFound found, void *context, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    // an FSH on USB is a network device at its fixed address; one on the LAN has an address only the user knows
    for(transport::UsbDevice const &device : transport::list_usb_devices()) {
      if(device.vendor_id != usb_vendor_id || find_value(models, device.product) == nullptr) {
        continue;
      }
      std::string const address = "fsh:" + std::string{usb_address};
      std::string const label = "R&S " + device.product + " on USB";
      RfbenchDeviceInfo const info{.struct_size = sizeof(RfbenchDeviceInfo),
                                   .reserved0 = 0,
                                   .address = address.c_str(),
                                   .vendor = "Rohde & Schwarz",
                                   .model = device.product.c_str(),
                                   .serial = "",
                                   .label = label.c_str()};
      found(context, &info);
    }
    return {};
  });
}

RfbenchStatus open(RfbenchHost const *host, char const *address, RfbenchInstrument *instrument, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    auto opened = open_address(host, address);
    if(!opened.has_value()) {
      return std::unexpected{opened.error()};
    }
    instrument->self = opened->release();
    instrument->ops = &rfbench::driver::instrument_ops<Fsh>;
    return {};
  });
}

constexpr RfbenchDriver driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "fsh", .discover = discover, .open = open};
constexpr std::array<RfbenchDriver const *, 1> drivers{&driver};
constexpr RfbenchPlugin plugin{.struct_size = sizeof(RfbenchPlugin),
                               .revision = RFBENCH_PLUGIN_ABI_REVISION,
                               .name = "fsh",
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
