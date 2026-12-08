// The driver of the tinySA family (Basic and Ultra) over the USB serial shell: spectrum.v1 with one `scan` command per trace, and the
// generator's low output mode as signal_source.v1; the two modes exclude each other. An address is tinysa:<device file>[?record=<file>] for a
// device, or tinysa:replay=<file> for a recorded session. device_settings.v1 has the Ultra's LNA, the spur removal and the battery voltage.
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "rfbench/driver.hpp"
#include "rfbench/plugin.h"
#include "rfbench/transport/serial_port.hpp"
#include "rfbench/transport/stream.hpp"
#include "rfbench/transport/usb_serial.hpp"

namespace {

using namespace std::chrono_literals;
using rfbench::driver::fail;
using rfbench::driver::Failure;
using rfbench::driver::Outcome;
using rfbench::driver::Result;
namespace transport = rfbench::transport;

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr std::uint16_t usb_vendor_id = 0x0483;
constexpr std::uint16_t usb_product_id = 0x5740;
constexpr std::string_view usb_product_prefix = "tinySA"; // the USB product string: "tinySA" (Basic) or "tinySA4" (Ultra)
constexpr unsigned baud = 115200;
constexpr std::string_view prompt = "ch> ";
constexpr std::string_view line_end = "\r\n";
constexpr std::string_view clean_reply = "\r\n?\r\nch> "; // the answer to an empty line
constexpr std::chrono::milliseconds command_timeout = 2s;
constexpr std::chrono::milliseconds abort_slice = 10ms; // how long a read waits before the abort flag is looked at again
constexpr std::chrono::milliseconds quiet_time = 50ms;
constexpr std::chrono::milliseconds open_sync_time = 5s;
constexpr std::chrono::milliseconds open_attempt_time = 500ms;
constexpr std::chrono::milliseconds scan_end_attempt_time =
    30s; // a scan that was given up on ends by itself, and the device answers nothing until then
constexpr std::chrono::milliseconds scan_end_time = 10min;
constexpr double attenuation_step_db = 1.0; // the device takes whole decibels
constexpr RfbenchRange attenuation_range_db{.min = 0.0, .max = 31.0};
constexpr std::array<char const *, 4> capabilities{RFBENCH_SPECTRUM_V1, RFBENCH_SIGNAL_SOURCE_V1, RFBENCH_DEVICE_SETTINGS_V1, nullptr};
constexpr std::array<char const *, 3> spectrum_mode{RFBENCH_SPECTRUM_V1, RFBENCH_DEVICE_SETTINGS_V1, nullptr};
constexpr std::array<char const *, 3> generator_mode{RFBENCH_SIGNAL_SOURCE_V1, RFBENCH_DEVICE_SETTINGS_V1, nullptr};
constexpr std::uint64_t source_fields = RFBENCH_SOURCE_FREQUENCY | RFBENCH_SOURCE_LEVEL | RFBENCH_SOURCE_OUTPUT;
constexpr std::array<char const *, 4> spur_choices{"off", "on", "auto", nullptr};
constexpr std::uint64_t supported_fields = RFBENCH_SPECTRUM_FREQUENCY | RFBENCH_SPECTRUM_POINTS | RFBENCH_SPECTRUM_RBW | RFBENCH_SPECTRUM_ATTENUATION;

// ponytail: the ratio of a Gaussian filter; the firmware does not tell the shape of its RBW filters, a swept CW tone would measure it
constexpr double rbw_enbw_ratio = 1.065;

// What differs between the models: the firmware's version string says the family, and the first line of `info` the variant.
struct Model {
  std::string_view version_prefix;
  std::string_view info_contains;
  RfbenchRange frequency_hz;
  double min_span_hz;
  std::uint32_t max_points;
  std::span<double const> rbw_hz; // ascending
  RfbenchRange generator_hz;      // the low output mode's sine, where its level is specified
  RfbenchRange generator_level_dbm;
};

constexpr std::array<double, 6> basic_rbw_hz{3e3, 10e3, 30e3, 100e3, 300e3, 600e3};
constexpr std::array<double, 9> ultra_rbw_hz{200.0, 1e3, 3e3, 10e3, 30e3, 100e3, 300e3, 600e3, 850e3};
constexpr std::array<Model, 3> models{{
    {.version_prefix = "tinySA4",
     .info_contains = "ZS407",
     .frequency_hz = {.min = 0.0, .max = 7.3e9},
     .min_span_hz = 1.0,
     .max_points = 450,
     .rbw_hz = ultra_rbw_hz,
     .generator_hz = {.min = 100e3, .max = 900e6},
     .generator_level_dbm = {.min = -115.0, .max = -19.0}},
    {.version_prefix = "tinySA4",
     .info_contains = "",
     .frequency_hz = {.min = 0.0, .max = 6e9},
     .min_span_hz = 1.0,
     .max_points = 450,
     .rbw_hz = ultra_rbw_hz,
     .generator_hz = {.min = 100e3, .max = 800e6},
     .generator_level_dbm = {.min = -115.0, .max = -19.0}},
    {.version_prefix = "tinySA_",
     .info_contains = "",
     .frequency_hz = {.min = 0.0, .max = 350e6},
     .min_span_hz = 1.0,
     .max_points = 290,
     .rbw_hz = basic_rbw_hz,
     .generator_hz = {.min = 100e3, .max = 350e6},
     .generator_level_dbm = {.min = -76.0, .max = -7.0}},
}};

/**
 * Tells the current time as UTC nanoseconds.
 *
 * @return nanoseconds since the Unix epoch
 */
[[nodiscard]] std::int64_t now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

/**
 * Tells the time that lies a timeout from now; a timeout that would pass the end of time gives the end of time.
 *
 * @param timeout how long from now
 *
 * @return the time point
 */
[[nodiscard]] std::chrono::steady_clock::time_point deadline_after(std::chrono::milliseconds timeout) {
  auto const now = std::chrono::steady_clock::now();
  auto const room = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::time_point::max() - now);
  return timeout >= room ? std::chrono::steady_clock::time_point::max() : now + timeout;
}

/**
 * Tells how long a deadline is away.
 *
 * @param deadline the time point
 *
 * @return the time left, 0 when it has passed
 */
[[nodiscard]] std::chrono::milliseconds time_left(std::chrono::steady_clock::time_point deadline) {
  return std::max(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()), std::chrono::milliseconds{0});
}

/**
 * Turns what a stream reports into a driver failure.
 *
 * @param error the stream's error
 *
 * @return the failure
 */
[[nodiscard]] std::unexpected<Failure> from_stream(transport::Error const &error) {
  switch(error.status) {
  case transport::Status::timeout:
    return fail(RFBENCH_ERROR_TIMEOUT, error.message);
  case transport::Status::disconnected:
    return fail(RFBENCH_ERROR_DISCONNECTED, error.message);
  case transport::Status::in_use:
    return fail(RFBENCH_ERROR_IN_USE, error.message);
  case transport::Status::aborted:
    return fail(RFBENCH_ERROR_ABORTED, error.message);
  case transport::Status::failed:
  case transport::Status::device:
    break;
  }
  return fail(RFBENCH_ERROR_DEVICE, error.message);
}

/**
 * Cuts a reply into lines.
 *
 * @param text the reply without the echo and the prompt
 *
 * @return the lines without their ends
 */
[[nodiscard]] std::vector<std::string_view> split_lines(std::string_view text) {
  std::vector<std::string_view> lines;
  while(!text.empty()) {
    auto const end = text.find(line_end);
    lines.push_back(text.substr(0, end));
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + line_end.size());
  }
  return lines;
}

/**
 * Reads the number at the start of a text.
 *
 * @param text the text, with leading blanks allowed
 * @param rest the text after the number, when not nullptr
 *
 * @return the number, or nothing when the text does not start with one
 */
[[nodiscard]] std::optional<double> parse_number(std::string_view text, std::string_view *rest = nullptr) {
  text.remove_prefix(std::min(text.find_first_not_of(' '), text.size()));
  double value = 0.0;
  auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if(error != std::errc{}) {
    return std::nullopt;
  }
  if(rest != nullptr) {
    *rest = text.substr(static_cast<std::size_t>(end - text.data()));
  }
  return value;
}

/**
 * Reads a level line of `scan`: a number, where the firmware prints a mantissa that rounds up to 10 as ':' (-100 dBm comes as
 * "-:.000000e+01").
 *
 * @param line e.g. "-8.100000e+01 0.000000000"
 *
 * @return the level, or nothing when the line does not start with a number
 */
[[nodiscard]] std::optional<double> parse_level(std::string line) {
  if(auto const colon = line.find_first_not_of(" -"); colon != std::string::npos && line[colon] == ':') {
    line.replace(colon, 1, "10");
  }
  return parse_number(line);
}

/**
 * Reads what `rbw` prints for the current bandwidth: a number and Hz, kHz or MHz.
 *
 * @param text e.g. "100kHz"
 *
 * @return the bandwidth in Hz, or nothing when the text is something else
 */
[[nodiscard]] std::optional<double> parse_rbw_hz(std::string_view text) {
  std::string_view unit;
  auto const value = parse_number(text, &unit);
  if(!value.has_value()) {
    return std::nullopt;
  }
  if(unit == "Hz") {
    return *value;
  }
  if(unit == "kHz") {
    return *value * 1e3;
  }
  return unit == "MHz" ? std::optional{*value * 1e6} : std::nullopt;
}

/**
 * Finds the model of a device.
 *
 * @param version the firmware's version string, e.g. "tinySA4_v1.4-200-g26fc821"
 * @param info the first line of the `info` reply, e.g. "tinySA ULTRA+ ZS407"
 *
 * @return the first model that fits, or nullptr when it is no tinySA
 */
[[nodiscard]] Model const *find_model(std::string_view version, std::string_view info) {
  auto const found = std::ranges::find_if(
      models, [&](Model const &model) { return version.starts_with(model.version_prefix) && info.contains(model.info_contains); });
  return found == models.end() ? nullptr : &*found;
}

// The settings of the device that the driver keeps; the frequency range and the points live here, since `scan` takes them with each trace.
struct State {
  double start_hz = 0.0;
  double stop_hz = 0.0;
  std::uint32_t points = 0;
  double rbw_hz = nan;
  bool rbw_auto = false;
  double attenuation_db = nan;
  bool attenuation_auto = false;

  friend bool operator==(State const &, State const &) = default;
};

/**
 * Makes the scan command of a state: the levels only (option 2) of the points from start to stop.
 *
 * @param state the settings
 *
 * @return the command without its line end
 */
[[nodiscard]] std::string scan_command(State const &state) {
  return fmt::format("scan {:.0f} {:.0f} {} 2", state.start_hz, state.stop_hz, state.points);
}

// A device setting of the tinySA: the shell's command, and whether it can read the value back.
struct SettingEntry {
  char const *name;
  char const *label;
  char const *help;
  char const *unit;
  RfbenchValueType type;
  char const *command;
  std::uint32_t flags;
};

constexpr std::array<SettingEntry, 3> setting_entries{{
    {.name = "tinysa.lna",
     .label = "LNA",
     .help = "The Ultra's low noise amplifier. The shell does not report it: the driver switches it off when it is first read.",
     .unit = "",
     .type = RFBENCH_VALUE_BOOL,
     .command = "lna",
     .flags = 0},
    {.name = "tinysa.spur_removal",
     .label = "Spur removal",
     .help = "Removes the spurs of the first mixer, at the cost of a slower sweep. The shell does not report it: the driver sets auto when it is "
             "first read.",
     .unit = "",
     .type = RFBENCH_VALUE_CHOICE,
     .command = "spur",
     .flags = 0},
    {.name = "tinysa.battery_mv",
     .label = "Battery",
     .help = "The battery voltage.",
     .unit = "mV",
     .type = RFBENCH_VALUE_INTEGER,
     .command = "vbat",
     .flags = RFBENCH_SETTING_READ_ONLY},
}};

// A scan that was sent and whose reply is not complete.
struct PendingScan {
  State state;
  std::int64_t start_ns;
  std::uint64_t generation;
};

// The device's modes, which exclude each other: the analyzer's low input and the generator's low output.
enum class Mode : std::uint8_t { spectrum, generator };

// An open tinySA.
class TinySa {
public:
  /**
   * Makes an instrument over a stream: it gets in sync with the shell and reads the identity and the settings.
   *
   * @param stream the device's stream
   * @param host the engine's services
   * @param serial the USB serial number, empty when unknown
   *
   * @return the instrument, or why the device is no tinySA
   */
  [[nodiscard]] static Outcome<std::unique_ptr<TinySa>> make(std::unique_ptr<transport::Stream> stream, RfbenchHost const *host, std::string serial);

  TinySa(std::unique_ptr<transport::Stream> stream, RfbenchHost const *host, std::string serial);
  TinySa(TinySa const &) = delete;
  TinySa &operator=(TinySa const &) = delete;
  TinySa(TinySa &&) = delete;
  TinySa &operator=(TinySa &&) = delete;

  /** Switches the generator's output off, as a close does. */
  ~TinySa();

  /**
   * Fills the identity.
   *
   * @param identity the structure to fill
   *
   * @return success
   */
  Result identity(RfbenchIdentity &identity) const;

  /**
   * The capability instances of this instrument.
   *
   * @return 3
   */
  [[nodiscard]] static std::uint32_t capability_count() noexcept { return 3; }

  /**
   * Fills the info of one instance; the analyzer and the generator instances are active only in their mode, the settings always.
   *
   * @param index the instance's number
   * @param info the structure to fill
   *
   * @return success, or INVALID_ARGUMENT for an index the instrument does not have
   */
  [[nodiscard]] Result capability_info(std::uint32_t index, RfbenchCapabilityInfo &info);

  /**
   * Returns one instance: the instrument as its own instance self, with its table.
   *
   * @param index the instance's number
   *
   * @return the instance, with both members null for an index the instrument does not have
   */
  [[nodiscard]] RfbenchCapability capability_ops(std::uint32_t index) noexcept;

  /** Ends the call that runs: its reads stop within a few milliseconds. */
  void abort() noexcept;

  /**
   * Switches the generator's output off; in the analyzer mode it is off already, and nothing is sent.
   *
   * @return success, or why the shell failed
   */
  Result outputs_off();

  /**
   * Fills the limits.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  Result limits(RfbenchSpectrumLimits &limits) const;

  /**
   * Applies the requested groups after checking all of them, switching to the analyzer mode, and reports the settings as the device has them.
   *
   * @param requested the groups to change
   * @param applied the settings of the instrument now
   *
   * @return success, WRONG_MODE for a read in the generator mode, or why the request was refused
   */
  Result configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied);

  /**
   * Fills the generator's limits.
   *
   * @param limits the structure to fill
   *
   * @return success
   */
  Result limits(RfbenchSignalSourceLimits &limits) const;

  /**
   * Applies the requested generator groups after checking them, switching to the generator mode; the output goes on after the frequency and
   * the level are set.
   *
   * @param requested the groups to change
   * @param applied the generator's settings now
   *
   * @return success, WRONG_MODE for a read in the analyzer mode, or why the request was refused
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
  [[nodiscard]] static std::uint32_t describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) noexcept;

  /**
   * Reads a device setting; the LNA and the spur removal cannot be read, so the first read sends their defaults.
   *
   * @param name the setting's name
   * @param value the structure to fill
   *
   * @return success, UNSUPPORTED for an unknown name, or why the shell failed
   */
  Result get(std::string_view name, RfbenchValue &value);

  /**
   * Sets a device setting; a change starts a new settings generation, and a scan that runs is given up.
   *
   * @param name the setting's name
   * @param requested the new value
   * @param applied the structure to fill with the value now
   *
   * @return success, or why the value was refused or the shell failed
   */
  Result set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied);

  /**
   * Takes one sweep with `scan`; a timeout leaves the scan running, and the next call waits for it.
   *
   * @param timeout_ns the time allowed
   * @param trace the trace to fill
   * @param applied the settings of the sweep
   *
   * @return success, TIMEOUT, ABORTED, WRONG_MODE in the generator mode, or BUFFER_TOO_SMALL with the points needed
   */
  Result acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied);

private:
  std::unique_ptr<transport::Stream> stream;
  RfbenchHost const *host;
  Model const *model = nullptr;
  std::string serial;
  std::string model_name;
  std::string firmware;
  std::string hardware;
  State state;
  std::optional<bool> lna;      // what the driver sent last: nothing until the first read or write
  std::optional<unsigned> spur; // the index in spur_choices
  std::uint64_t generation = 1;
  std::optional<PendingScan> pending;
  Mode mode = Mode::spectrum;
  double source_frequency_hz = nan; // the generator's settings as sent; the shell reports the frequency only
  double source_level_dbm = nan;
  bool output_on = false;
  bool in_sync = false;
  std::optional<std::chrono::steady_clock::time_point> sync_sent; // when the empty line was sent whose answer synchronize still waits for
  rfbench::driver::AbortGate gate;

  using Call = rfbench::driver::AbortGate::Call;

  /**
   * Reads a reply up to the prompt in short slices, so that an abort is seen at once.
   *
   * @param timeout how long to wait
   *
   * @return the reply with the prompt, TIMEOUT when it did not end in time, ABORTED when abort was called, or the stream's failure
   */
  [[nodiscard]] Outcome<std::string> read_reply(std::chrono::milliseconds timeout);

  /**
   * Gets the shell to a clean prompt: sends an empty line and repeats it until the answer is just the prompt, and then drains answers
   * to lines sent before. The first command after opening, or after an abandoned one, answers with leftovers. A TIMEOUT keeps the line
   * that was sent, and the next call goes on waiting for its answer.
   *
   * @param attempt_time how long one empty line may wait for the prompt before another is sent
   * @param total_time how long to try, at least one attempt
   *
   * @return success, TIMEOUT when the shell does not answer in time, or the stream's failure
   */
  [[nodiscard]] Result synchronize(std::chrono::milliseconds attempt_time, std::chrono::milliseconds total_time);

  /**
   * Sends a command and reads its reply.
   *
   * @param text the command without its line end
   * @param timeout how long the reply may take
   *
   * @return the reply's lines without the echo and the prompt
   */
  [[nodiscard]] Outcome<std::vector<std::string>> command(std::string_view text, std::chrono::milliseconds timeout = command_timeout);

  /**
   * Checks and strips the echo and the prompt of a reply.
   *
   * @param text the command that was sent
   * @param reply what was read
   *
   * @return the lines between them, or the failure for a reply of another command
   */
  [[nodiscard]] Outcome<std::vector<std::string>> body_of(std::string_view text, std::string const &reply);

  /**
   * Reads the settings that the device reports: `rbw` and `attenuate`, each into the state as soon as it is read.
   *
   * @return success, or why they cannot be read
   */
  [[nodiscard]] Result read_settings();

  /**
   * Checks a request, sends it and reads the settings back; the state holds what was applied also when this fails, and the generation
   * grows when anything was sent or changed.
   *
   * @param requested the groups to change; none only reads
   *
   * @return success, or why the request was refused or failed
   */
  [[nodiscard]] Result apply(RfbenchSpectrumSettings const &requested);

  /**
   * Copies the settings to a structure.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSpectrumSettings &applied) const;

  /**
   * Sends a command that answers nothing and checks that the shell accepts it: it answers an argument it does not know with its usage. A
   * scan that runs is given up.
   *
   * @param text the command with its arguments
   *
   * @return success, or why the shell refused
   */
  [[nodiscard]] Result send_command(std::string_view text);

  /**
   * Gives up the scan that runs, if any, and tells that the shell must be synchronized again.
   */
  void abandon();

  /**
   * Reads the start, the stop and the points of the device's sweep; the generator's frequency is its start.
   *
   * @return start, stop and points, or why the reply is something else
   */
  [[nodiscard]] Outcome<std::array<double, 3>> read_sweep();

  /**
   * Switches modes and tells the engine. The generator mode starts with its output off at its lowest level, and the sweep running, which
   * applies its settings; the analyzer mode starts with the firmware's automatic RBW and attenuation.
   *
   * @param next the mode to enter
   *
   * @return success, or why the shell failed
   */
  [[nodiscard]] Result enter(Mode next);

  /**
   * Copies the generator's settings to a structure.
   *
   * @param applied the structure to fill
   */
  void report(RfbenchSignalSourceSettings &applied) const;
};

TinySa::TinySa(std::unique_ptr<transport::Stream> stream, RfbenchHost const *host, std::string serial)
    : stream{std::move(stream)}, host{host}, serial{std::move(serial)} {}

TinySa::~TinySa() {
  std::ignore = outputs_off(); // a device that is gone cannot be told anything more
}

Outcome<std::unique_ptr<TinySa>> TinySa::make(std::unique_ptr<transport::Stream> stream, RfbenchHost const *host, std::string serial) {
  auto instrument = std::make_unique<TinySa>(std::move(stream), host, std::move(serial));
  Call const call{instrument->gate};
  if(auto const synced = instrument->synchronize(open_attempt_time, open_sync_time); !synced.has_value()) {
    return std::unexpected{synced.error()};
  }
  auto const version = instrument->command("version");
  if(!version.has_value()) {
    return std::unexpected{version.error()};
  }
  auto const info = instrument->command("info");
  if(!info.has_value()) {
    return std::unexpected{info.error()};
  }
  std::string const version_text = version->empty() ? "" : version->front();
  std::string const info_text = info->empty() ? "" : info->front();
  instrument->model = find_model(version_text, info_text);
  if(instrument->model == nullptr) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "this is no tinySA: its version command answers '" + version_text + "'");
  }
  instrument->firmware = version_text;
  instrument->hardware = version->size() > 1 ? (*version)[1] : "";
  instrument->model_name = info_text.empty() ? "tinySA" : info_text;
  // a known state whatever was left before: the output off, the analyzer mode and the automatic RBW (a narrow one left by an earlier
  // session makes the next sweep of a wide range take minutes), and the sweep running, which applies them
  for(std::string_view const text : {"output off", "mode low input", "rbw auto", "resume"}) {
    if(auto const sent = instrument->send_command(text); !sent.has_value()) {
      return std::unexpected{sent.error()};
    }
  }
  auto const sweep = instrument->read_sweep(); // the range and points of the device's own sweep
  if(!sweep.has_value()) {
    return std::unexpected{sweep.error()};
  }
  auto const [start, stop, points] = *sweep;
  instrument->state.start_hz = start;
  instrument->state.stop_hz = stop;
  instrument->state.points = static_cast<std::uint32_t>(std::min(points, static_cast<double>(instrument->model->max_points)));
  instrument->state.rbw_auto = true;
  if(auto const read = instrument->read_settings(); !read.has_value()) {
    return std::unexpected{read.error()};
  }
  return instrument;
}

Outcome<std::string> TinySa::read_reply(std::chrono::milliseconds timeout) {
  auto const deadline = deadline_after(timeout);
  while(true) {
    if(gate.aborted()) {
      return fail(RFBENCH_ERROR_ABORTED, "aborted");
    }
    auto const left = time_left(deadline);
    auto reply = stream->read_until(prompt, std::min(left, abort_slice));
    if(reply.has_value()) {
      return std::move(*reply);
    }
    if(reply.error().status != transport::Status::timeout) {
      return from_stream(reply.error());
    }
    if(left <= std::chrono::milliseconds{0}) {
      return fail(RFBENCH_ERROR_TIMEOUT, "the tinySA does not answer");
    }
  }
}

Result TinySa::synchronize(std::chrono::milliseconds attempt_time, std::chrono::milliseconds total_time) {
  in_sync = false;
  auto const deadline = deadline_after(total_time);
  while(true) {
    if(sync_sent.has_value() && std::chrono::steady_clock::now() - *sync_sent >= attempt_time) {
      sync_sent.reset(); // no answer in time: another line
    }
    if(!sync_sent.has_value()) {
      stream->discard_input();
      if(auto const written = stream->write("\r"); !written.has_value()) {
        return from_stream(written.error());
      }
      sync_sent = std::chrono::steady_clock::now();
    }
    auto const waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - *sync_sent);
    auto const reply = read_reply(std::min(time_left(deadline), std::max(attempt_time - waited, std::chrono::milliseconds{0})));
    if(reply.has_value()) {
      sync_sent.reset();
      if(*reply == clean_reply) {
        while(stream->read_until(prompt, quiet_time).has_value()) { // answers to lines sent while the device was busy
        }
        in_sync = true;
        return {};
      }
    } else if(reply.error().status != RFBENCH_ERROR_TIMEOUT) {
      return std::unexpected{reply.error()};
    }
    if(time_left(deadline) == std::chrono::milliseconds{0}) {
      return fail(RFBENCH_ERROR_TIMEOUT, "the tinySA shell does not answer with its prompt");
    }
  }
}

Outcome<std::vector<std::string>> TinySa::body_of(std::string_view text, std::string const &reply) {
  std::string const echo = std::string{text} + "\r\n";
  if(!reply.starts_with(echo) || !reply.ends_with(prompt) || reply.size() < echo.size() + prompt.size()) {
    in_sync = false;
    return fail(RFBENCH_ERROR_DEVICE, "the reply to '" + std::string{text} + "' is the reply to something else");
  }
  auto const body = std::string_view{reply}.substr(echo.size(), reply.size() - echo.size() - prompt.size());
  std::vector<std::string> lines;
  for(std::string_view const line : split_lines(body)) {
    lines.emplace_back(line);
  }
  return lines;
}

Outcome<std::vector<std::string>> TinySa::command(std::string_view text, std::chrono::milliseconds timeout) {
  if(!in_sync) {
    if(auto const synced = synchronize(scan_end_attempt_time, scan_end_time); !synced.has_value()) {
      return std::unexpected{synced.error()};
    }
  }
  stream->discard_input();
  if(auto const written = stream->write(std::string{text} + "\r"); !written.has_value()) {
    return from_stream(written.error());
  }
  auto const reply = read_reply(timeout);
  if(!reply.has_value()) {
    in_sync = false;
    return std::unexpected{reply.error()};
  }
  return body_of(text, *reply);
}

Result TinySa::read_settings() {
  auto const rbw = command("rbw");
  if(!rbw.has_value()) {
    return std::unexpected{rbw.error()};
  }
  auto const bandwidth = rbw->empty() ? std::nullopt : parse_rbw_hz(rbw->back());
  if(!bandwidth.has_value()) {
    return fail(RFBENCH_ERROR_DEVICE, "the rbw command answers something else than a bandwidth");
  }
  state.rbw_hz = *bandwidth;
  auto const attenuation = command("attenuate");
  if(!attenuation.has_value()) {
    return std::unexpected{attenuation.error()};
  }
  auto const loss = attenuation->empty() ? std::nullopt : parse_number(attenuation->back());
  if(!loss.has_value()) {
    return fail(RFBENCH_ERROR_DEVICE, "the attenuate command answers something else than a number");
  }
  state.attenuation_db = *loss;
  return {};
}

void TinySa::abandon() {
  pending.reset();
  in_sync = false;
}

Outcome<std::array<double, 3>> TinySa::read_sweep() {
  auto const sweep = command("sweep");
  if(!sweep.has_value()) {
    return std::unexpected{sweep.error()};
  }
  std::string_view rest = sweep->empty() ? std::string_view{} : std::string_view{sweep->front()};
  auto const start = parse_number(rest, &rest);
  auto const stop = start.has_value() ? parse_number(rest, &rest) : std::nullopt;
  auto const points = stop.has_value() ? parse_number(rest) : std::nullopt;
  if(!points.has_value() || !std::isfinite(*start) || !std::isfinite(*stop) || !(*points >= 2.0)) { // NaN fails the comparison
    return fail(RFBENCH_ERROR_DEVICE, "the sweep command answers something else than a start, a stop and at least 2 points");
  }
  return std::array{*start, *stop, *points};
}

Result TinySa::enter(Mode next) {
  if(next == mode) {
    return {};
  }
  ++generation; // a device that may have taken a command counts as changed
  if(next == Mode::generator) {
    // the firmware mutes the output on every mode change and starts the generator at its highest level, so the lowest is set first
    for(std::string const &text :
        {std::string{"mode low output"}, fmt::format("level {:g}", model->generator_level_dbm.min), std::string{"resume"}}) {
      if(Result const sent = send_command(text); !sent.has_value()) {
        return sent;
      }
    }
    auto const sweep = read_sweep();
    if(!sweep.has_value()) {
      return std::unexpected{sweep.error()};
    }
    source_frequency_hz = (*sweep)[0];
    source_level_dbm = model->generator_level_dbm.min;
  } else {
    for(std::string_view const text : {"output off", "mode low input"}) {
      if(Result const sent = send_command(text); !sent.has_value()) {
        return sent;
      }
    }
    output_on = false;
    // the firmware resets the analyzer: automatic RBW and attenuation, the LNA off, and its own spur removal
    state.rbw_auto = true;
    state.attenuation_auto = true;
    lna.reset();
    spur.reset();
    if(Result const read = read_settings(); !read.has_value()) {
      return read;
    }
  }
  mode = next;
  if(host != nullptr && host->event != nullptr) {
    host->event(host->context, RFBENCH_EVENT_MODE_CHANGED, next == Mode::spectrum ? RFBENCH_SPECTRUM_V1 : RFBENCH_SIGNAL_SOURCE_V1, 0,
                next == Mode::spectrum ? "spectrum analyzer" : "generator");
  }
  return {};
}

void TinySa::report(RfbenchSpectrumSettings &applied) const {
  applied.fields = supported_fields;
  applied.points = state.points;
  applied.center_hz = (state.start_hz + state.stop_hz) / 2;
  applied.span_hz = state.stop_hz - state.start_hz;
  applied.rbw_hz = state.rbw_hz;
  applied.rbw_auto = state.rbw_auto;
  applied.attenuation_db = state.attenuation_db;
  applied.attenuation_auto = state.attenuation_auto;
  applied.settings_generation = generation;
}

Result TinySa::identity(RfbenchIdentity &identity) const {
  identity.vendor = "tinySA";
  identity.model = model_name.c_str();
  identity.serial = serial.c_str();
  identity.firmware = firmware.c_str();
  identity.options = hardware.c_str();
  identity.capabilities = capabilities.data();
  identity.active_capabilities = mode == Mode::spectrum ? spectrum_mode.data() : generator_mode.data();
  return {};
}

Result TinySa::capability_info(std::uint32_t index, RfbenchCapabilityInfo &info) {
  struct Instance {
    char const *id;
    char const *name;
    Mode mode; // the mode this instance works in, spectrum for a capability without modes
  };
  constexpr std::array<Instance, 3> instances{{
      {RFBENCH_SPECTRUM_V1, "analyzer", Mode::spectrum},
      {RFBENCH_SIGNAL_SOURCE_V1, "generator", Mode::generator},
      {RFBENCH_DEVICE_SETTINGS_V1, "settings", Mode::spectrum},
  }};
  if(index >= instances.size()) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the tinySA has " + std::to_string(instances.size()) + " capability instances");
  }
  Instance const &instance = instances[index];
  info.index = 0;
  info.id = instance.id;
  info.name = instance.name;
  info.flags = std::string_view{instance.id} == RFBENCH_DEVICE_SETTINGS_V1 || mode == instance.mode ? RFBENCH_CAPABILITY_ACTIVE : 0U;
  return {};
}

RfbenchCapability TinySa::capability_ops(std::uint32_t index) noexcept {
  switch(index) {
  case 0:
    return {.self = this, .ops = &rfbench::driver::spectrum_v1<TinySa>};
  case 1:
    return {.self = this, .ops = &rfbench::driver::signal_source_v1<TinySa>};
  case 2:
    return {.self = this, .ops = &rfbench::driver::device_settings_v1<TinySa>};
  default:
    return {};
  }
}

void TinySa::abort() noexcept { gate.abort(); }

Result TinySa::outputs_off() {
  Call const call{gate};
  if(mode != Mode::generator) {
    return {};
  }
  Result const sent = send_command("output off");
  output_on = output_on && !sent.has_value(); // a refusal leaves it as it was; a command lost on the way may have been taken
  return sent;
}

Result TinySa::limits(RfbenchSpectrumLimits &limits) const {
  limits.fields = supported_fields;
  limits.frequency_hz = model->frequency_hz;
  limits.span_hz = {.min = model->min_span_hz, .max = model->frequency_hz.max - model->frequency_hz.min};
  limits.points = {.min = 2.0, .max = static_cast<double>(model->max_points)};
  limits.rbw_hz = {.min = model->rbw_hz.front(), .max = model->rbw_hz.back()};
  limits.rbw_value_count = static_cast<std::uint32_t>(model->rbw_hz.size());
  limits.rbw_values = model->rbw_hz.data();
  limits.rbw_enbw_ratio = rbw_enbw_ratio;
  limits.attenuation_db = attenuation_range_db;
  limits.attenuation_step_db = attenuation_step_db;
  limits.trace_modes = 1U << RFBENCH_TRACE_CLEAR_WRITE;
  limits.triggers = 1U << RFBENCH_TRIGGER_SOURCE_CHANNEL; // free-running sweep; its only source is its own input
  limits.frequency_references = 1U << RFBENCH_REFERENCE_INTERNAL;
  return {};
}

Result TinySa::configure(RfbenchSpectrumSettings const &requested, RfbenchSpectrumSettings &applied) {
  Call const call{gate};
  if(requested.fields == 0 && mode != Mode::spectrum) {
    report(applied);
    return fail(RFBENCH_ERROR_WRONG_MODE, "the tinySA is a generator now");
  }
  Result const result = apply(requested);
  report(applied);
  return result;
}

Result TinySa::apply(RfbenchSpectrumSettings const &requested) {
  if(requested.fields == 0) {
    return {}; // only reads: the state is what the driver knows, and a scan that runs stays
  }
  if(std::uint64_t const unknown = requested.fields & ~supported_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the tinySA does not have this setting", unknown & -unknown);
  }
  auto has = [&](RfbenchSpectrumField field) { return (requested.fields & field) != 0; };
  State next = state;
  if(has(RFBENCH_SPECTRUM_FREQUENCY)) {
    if(requested.span_hz == 0.0) {
      return fail(RFBENCH_ERROR_UNSUPPORTED, "the tinySA has no zero span", RFBENCH_SPECTRUM_FREQUENCY);
    }
    next.start_hz = std::round(requested.center_hz - requested.span_hz / 2); // the device takes whole hertz
    next.stop_hz = std::round(requested.center_hz + requested.span_hz / 2);
    // the comparisons are written so that NaN fails them
    if(!(model->frequency_hz.min <= next.start_hz && next.stop_hz <= model->frequency_hz.max && next.stop_hz - next.start_hz >= model->min_span_hz)) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                  fmt::format("the frequency range must lie within {:g} to {:g} Hz, with a span of at least {:g} Hz", model->frequency_hz.min,
                              model->frequency_hz.max, model->min_span_hz),
                  RFBENCH_SPECTRUM_FREQUENCY);
    }
  }
  if(has(RFBENCH_SPECTRUM_POINTS)) {
    next.points = requested.points;
    if(next.points < 2 || next.points > model->max_points) {
      return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("the points must be 2 to {}", model->max_points), RFBENCH_SPECTRUM_POINTS);
    }
  }
  std::string rbw_command;
  if(has(RFBENCH_SPECTRUM_RBW)) {
    next.rbw_auto = requested.rbw_auto;
    if(next.rbw_auto) {
      rbw_command = "rbw auto";
    } else {
      if(!(requested.rbw_hz > 0.0 && std::isfinite(requested.rbw_hz))) {
        return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the RBW must be a positive number", RFBENCH_SPECTRUM_RBW);
      }
      double const nearest = *std::ranges::min_element(model->rbw_hz, {}, [&](double value) { return std::abs(std::log(value / requested.rbw_hz)); });
      rbw_command = fmt::format("rbw {}", nearest / 1e3); // in kHz
    }
  }
  std::string attenuation_command;
  if(has(RFBENCH_SPECTRUM_ATTENUATION)) {
    next.attenuation_auto = requested.attenuation_auto;
    if(next.attenuation_auto) {
      attenuation_command = "attenuate auto";
    } else {
      if(!(attenuation_range_db.min <= requested.attenuation_db && requested.attenuation_db <= attenuation_range_db.max)) {
        return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the attenuation must be 0 to 31 dB", RFBENCH_SPECTRUM_ATTENUATION);
      }
      attenuation_command = fmt::format("attenuate {}", std::lround(requested.attenuation_db));
    }
  }
  if(Result const entered = enter(Mode::spectrum); !entered.has_value()) {
    return entered;
  }
  if(pending.has_value()) {
    abandon(); // a scan of the old settings is not delivered, and the device may still be busy with it
  }
  State const before = state;
  bool sent = false;
  state.start_hz = next.start_hz;
  state.stop_hz = next.stop_hz;
  state.points = next.points;
  Result const result = [&]() -> Result {
    if(!rbw_command.empty()) {
      sent = true;
      if(auto const done = command(rbw_command); !done.has_value()) {
        return std::unexpected{done.error()};
      }
      state.rbw_auto = next.rbw_auto;
    }
    if(!attenuation_command.empty()) {
      sent = true;
      if(auto const done = command(attenuation_command); !done.has_value()) {
        return std::unexpected{done.error()};
      }
      state.attenuation_auto = next.attenuation_auto;
    }
    return read_settings();
  }();
  if(!(state == before) || (sent && !result.has_value())) {
    ++generation; // a device that may have taken a command counts as changed
  }
  return result;
}

std::uint32_t TinySa::describe(std::uint32_t index, RfbenchSettingDescriptor *descriptor) noexcept {
  if(descriptor != nullptr && index < setting_entries.size()) {
    SettingEntry const &entry = setting_entries[index];
    descriptor->type = entry.type;
    descriptor->name = entry.name;
    descriptor->label = entry.label;
    descriptor->help = entry.help;
    descriptor->unit = entry.unit;
    descriptor->range = {.min = nan, .max = nan};
    descriptor->choices = entry.type == RFBENCH_VALUE_CHOICE ? spur_choices.data() : nullptr;
    descriptor->flags = entry.flags;
  }
  return static_cast<std::uint32_t>(setting_entries.size());
}

Result TinySa::send_command(std::string_view text) {
  if(pending.has_value()) {
    abandon(); // the scan of the old settings is not delivered
  }
  auto const reply = command(text);
  if(!reply.has_value()) {
    return std::unexpected{reply.error()};
  }
  if(!reply->empty()) {
    return fail(RFBENCH_ERROR_DEVICE, "the tinySA answers '" + std::string{text} + "' with " + reply->front());
  }
  return {};
}

Result TinySa::get(std::string_view name, RfbenchValue &value) {
  Call const call{gate};
  auto const entry = std::ranges::find(setting_entries, name, &SettingEntry::name);
  if(entry == setting_entries.end()) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the tinySA has no setting " + std::string{name});
  }
  if(entry->type == RFBENCH_VALUE_INTEGER) {
    if(pending.has_value()) {
      abandon(); // the scan that runs is not delivered
    }
    auto const reply = command("vbat");
    auto const millivolts = !reply.has_value() || reply->empty() ? std::nullopt : parse_number(reply->back());
    if(!reply.has_value()) {
      return std::unexpected{reply.error()};
    }
    if(!millivolts.has_value()) {
      return fail(RFBENCH_ERROR_DEVICE, "the vbat command answers something else than a number of millivolts");
    }
    value = rfbench::driver::integer_value(static_cast<std::int64_t>(*millivolts));
    return {};
  }
  if(entry->type == RFBENCH_VALUE_BOOL) {
    if(!lna.has_value()) {
      if(Result const sent = send_command("lna off"); !sent.has_value()) {
        return sent;
      }
      lna = false;
      ++generation;
    }
    value = rfbench::driver::bool_value(*lna);
    return {};
  }
  if(!spur.has_value()) {
    if(Result const sent = send_command("spur auto"); !sent.has_value()) {
      return sent;
    }
    spur = 2;
    ++generation;
  }
  value = rfbench::driver::text_value(RFBENCH_VALUE_CHOICE, spur_choices[*spur]);
  return {};
}

Result TinySa::set(std::string_view name, RfbenchValue const &requested, RfbenchValue &applied) {
  Call const call{gate};
  auto const entry = std::ranges::find(setting_entries, name, &SettingEntry::name);
  if(entry == setting_entries.end()) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the tinySA has no setting " + std::string{name});
  }
  if((entry->flags & RFBENCH_SETTING_READ_ONLY) != 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " is read-only");
  }
  if(requested.type != entry->type) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " has another type");
  }
  applied = requested;
  if(entry->type == RFBENCH_VALUE_BOOL) {
    applied.text = nullptr;
    if(Result const sent = send_command(requested.boolean ? "lna on" : "lna off"); !sent.has_value()) {
      lna.reset(); // the shell may have taken the command
      ++generation;
      return sent;
    }
    generation += lna != requested.boolean ? 1U : 0U;
    lna = requested.boolean;
    return {};
  }
  auto const choice = std::ranges::find_if(spur_choices, [&](char const *candidate) {
    return candidate != nullptr && requested.text != nullptr && std::string_view{candidate} == requested.text;
  });
  if(choice == spur_choices.end() || *choice == nullptr) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, std::string{name} + " is off, on or auto");
  }
  applied.text = *choice; // the driver's string, not the caller's, which may go before the engine reads it
  auto const index = static_cast<unsigned>(choice - spur_choices.begin());
  if(Result const sent = send_command(std::string{"spur "} + *choice); !sent.has_value()) {
    spur.reset();
    ++generation;
    return sent;
  }
  generation += spur != index ? 1U : 0U;
  spur = index;
  return {};
}

Result TinySa::acquire(std::int64_t timeout_ns, RfbenchTrace &trace, RfbenchSpectrumSettings &applied) {
  Call const call{gate};
  report(applied);
  if(timeout_ns < 0) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the timeout is negative");
  }
  if(mode != Mode::spectrum) {
    return fail(RFBENCH_ERROR_WRONG_MODE, "the tinySA is a generator now");
  }
  trace.points = state.points;
  if(rfbench::driver::buffer_capacity(trace.levels, sizeof(float)) < state.points) {
    return fail(RFBENCH_ERROR_BUFFER_TOO_SMALL, "the trace has " + std::to_string(state.points) + " points");
  }
  auto const timeout = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::nanoseconds{timeout_ns});
  auto const deadline = deadline_after(timeout);
  if(!pending.has_value()) {
    if(!in_sync) {
      if(auto const synced = synchronize(scan_end_attempt_time, timeout); !synced.has_value()) {
        return std::unexpected{synced.error()};
      }
    }
    stream->discard_input();
    pending = PendingScan{.state = state, .start_ns = now_ns(), .generation = generation};
    if(auto const written = stream->write(scan_command(state) + "\r"); !written.has_value()) {
      pending.reset();
      return from_stream(written.error());
    }
  }
  auto const reply = read_reply(time_left(deadline));
  if(!reply.has_value()) {
    if(reply.error().status != RFBENCH_ERROR_TIMEOUT) {
      abandon(); // the device goes on scanning; the next command waits for its end
    }
    return std::unexpected{reply.error()};
  }
  PendingScan const scan = *pending;
  pending.reset();
  std::int64_t const end_ns = now_ns();
  auto const lines = body_of(scan_command(scan.state), *reply);
  if(!lines.has_value()) {
    return std::unexpected{lines.error()};
  }
  if(lines->size() != scan.state.points) {
    return fail(RFBENCH_ERROR_DEVICE, "the tinySA answers scan with " + std::to_string(lines->size()) + " lines instead of " +
                                          std::to_string(scan.state.points) + (lines->empty() ? "" : ": " + lines->front()));
  }
  auto *const levels = rfbench::driver::buffer_channel<float>(trace.levels, 0);
  for(std::size_t point = 0; point < lines->size(); ++point) {
    auto const level = parse_level((*lines)[point]);
    if(!level.has_value()) {
      return fail(RFBENCH_ERROR_DEVICE, "a level of the scan is no number: " + (*lines)[point]);
    }
    levels[point] = static_cast<float>(*level);
  }
  trace.levels.channels = 1; // the tinySA has no negative peaks
  if(state.rbw_auto || state.attenuation_auto) {
    auto const read = read_settings(); // what the automatic settings came to for this scan
    report(applied);
    if(!read.has_value()) {
      return std::unexpected{read.error()};
    }
  }
  trace.start = {.ns = scan.start_ns, .fs = 0, .source = RFBENCH_TIME_HOST};
  trace.end = {.ns = end_ns, .fs = 0, .source = RFBENCH_TIME_HOST};
  trace.start_hz = scan.state.start_hz;
  trace.stop_hz = scan.state.stop_hz;
  trace.flags = 0;
  trace.level_accuracy_db = nan;
  trace.unit = RFBENCH_UNIT_DBM;
  trace.calibration = RFBENCH_CALIBRATION_INSTRUMENT;
  trace.settings_generation = scan.generation;
  return {};
}

Result TinySa::limits(RfbenchSignalSourceLimits &limits) const {
  limits.fields = source_fields;
  limits.frequency_hz = model->generator_hz;
  limits.level_dbm = model->generator_level_dbm;
  return {};
}

void TinySa::report(RfbenchSignalSourceSettings &applied) const {
  applied.fields = source_fields;
  applied.frequency_hz = source_frequency_hz;
  applied.level_dbm = source_level_dbm;
  applied.output_on = output_on;
  applied.settings_generation = generation;
}

Result TinySa::configure(RfbenchSignalSourceSettings const &requested, RfbenchSignalSourceSettings &applied) {
  Call const call{gate};
  report(applied);
  if(requested.fields == 0) {
    return mode == Mode::generator ? Result{} : fail(RFBENCH_ERROR_WRONG_MODE, "the tinySA is a spectrum analyzer now");
  }
  if(std::uint64_t const unknown = requested.fields & ~source_fields; unknown != 0) {
    return fail(RFBENCH_ERROR_UNSUPPORTED, "the tinySA's generator does not have this setting", unknown & -unknown);
  }
  auto const has = [&](RfbenchSignalSourceField field) { return (requested.fields & field) != 0; };
  // the comparisons are written so that NaN fails them; the firmware would clamp a value outside the limits instead of refusing it
  RfbenchRange const &frequency = model->generator_hz;
  RfbenchRange const &level = model->generator_level_dbm;
  if(has(RFBENCH_SOURCE_FREQUENCY) && !(frequency.min <= requested.frequency_hz && requested.frequency_hz <= frequency.max)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("the frequency must be {:g} to {:g} Hz", frequency.min, frequency.max),
                RFBENCH_SOURCE_FREQUENCY);
  }
  if(has(RFBENCH_SOURCE_LEVEL) && !(level.min <= requested.level_dbm && requested.level_dbm <= level.max)) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, fmt::format("the level must be {:g} to {:g} dBm", level.min, level.max), RFBENCH_SOURCE_LEVEL);
  }
  Result result = enter(Mode::generator);
  if(result.has_value() && has(RFBENCH_SOURCE_OUTPUT) && !requested.output_on) {
    result = send_command("output off");
    output_on = output_on && !result.has_value();
    ++generation; // the output state is part of the applied settings
  }
  // `sweep cw` sets the generator's frequency; `freq` would tune the synthesizer only and pause the sweep
  if(result.has_value() && has(RFBENCH_SOURCE_FREQUENCY)) {
    double const hz = std::round(requested.frequency_hz);
    result = send_command(fmt::format("sweep cw {:.0f}", hz));
    source_frequency_hz = result.has_value() ? hz : nan;
    ++generation;
  }
  if(result.has_value() && has(RFBENCH_SOURCE_LEVEL)) {
    double const dbm = std::round(requested.level_dbm * 10.0) / 10.0;
    result = send_command(fmt::format("level {:g}", dbm));
    source_level_dbm = result.has_value() ? dbm : nan;
    ++generation;
  }
  if(result.has_value() && has(RFBENCH_SOURCE_OUTPUT) && requested.output_on) {
    output_on = true; // a command lost on the way may have been taken
    result = send_command("output on");
    ++generation;
  }
  if(!result.has_value() && output_on) {
    std::ignore = send_command("output off"); // the request failed, so its output stays off
    output_on = false;
  }
  report(applied);
  return result;
}

/**
 * Cuts a text at the first occurrence of a character.
 *
 * @param text the text
 * @param separator the character
 *
 * @return the text before it, and the text after it when it is there
 */
[[nodiscard]] std::pair<std::string_view, std::optional<std::string_view>> split_at(std::string_view text, char separator) {
  auto const at = text.find(separator);
  if(at == std::string_view::npos) {
    return {text, std::nullopt};
  }
  return {text.substr(0, at), text.substr(at + 1)};
}

/**
 * Opens the instrument at an address.
 *
 * @param host the engine's services
 * @param address "tinysa:<device file>[?record=<file>]" or "tinysa:replay=<file>"
 *
 * @return the instrument, or why it cannot be opened
 */
[[nodiscard]] Outcome<std::unique_ptr<TinySa>> open_address(RfbenchHost const *host, std::string_view address) {
  address.remove_prefix(std::min(address.find(':') + 1, address.size()));
  if(address.starts_with("replay=")) {
    auto stream = transport::replay(std::string{address.substr(7)});
    if(!stream.has_value()) {
      return from_stream(stream.error());
    }
    return TinySa::make(std::move(*stream), host, "");
  }
  auto const [path, query] = split_at(address, '?');
  if(query.has_value() && !query->starts_with("record=")) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT, "the only option of the address is ?record=<file>");
  }
  // only a port that the system lists with a tinySA's USB IDs and product name is opened; the IDs are ST's generic ones, so make still
  // checks the shell's answers
  std::error_code ignored;
  std::string const device = std::filesystem::canonical(path, ignored).string();
  auto const ports = transport::list_usb_serial_ports();
  auto const port = std::ranges::find_if(ports, [&](transport::UsbSerialPort const &candidate) {
    return candidate.path == device && candidate.matches(usb_vendor_id, usb_product_id, usb_product_prefix);
  });
  if(port == ports.end()) {
    return fail(RFBENCH_ERROR_INVALID_ARGUMENT,
                "'" + std::string{path} +
                    "' is no tinySA: no USB serial port with the IDs 0483:5740 and a product name starting with tinySA has this name");
  }
  auto opened = transport::SerialPort::open(device, baud);
  if(!opened.has_value()) {
    return from_stream(opened.error());
  }
  std::unique_ptr<transport::Stream> stream = std::make_unique<transport::SerialPort>(std::move(*opened));
  if(query.has_value()) {
    auto recorder = transport::record(std::move(stream), std::string{query->substr(7)});
    if(!recorder.has_value()) {
      return from_stream(recorder.error());
    }
    stream = std::move(*recorder);
  }
  return TinySa::make(std::move(stream), host, port->serial);
}

RfbenchStatus discover(RfbenchHost const *, RfbenchDeviceFound found, void *context, RfbenchError *error) noexcept {
  return rfbench::driver::guard(error, [&]() -> Result {
    // the ports are only listed: discovery opens none, so that no device is disturbed and an open one is reported like any other
    for(transport::UsbSerialPort const &port : transport::list_usb_serial_ports()) {
      if(!port.matches(usb_vendor_id, usb_product_id, usb_product_prefix)) {
        continue;
      }
      std::string const address = "tinysa:" + port.path;
      std::string const model = port.product.empty() ? "tinySA" : port.product;
      std::string const label = "tinySA on " + port.path;
      RfbenchDeviceInfo const device{.struct_size = sizeof(RfbenchDeviceInfo),
                                     .reserved0 = 0,
                                     .address = address.c_str(),
                                     .vendor = "tinySA",
                                     .model = model.c_str(),
                                     .serial = port.serial.c_str(),
                                     .label = label.c_str()};
      found(context, &device);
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
    instrument->ops = &rfbench::driver::instrument_ops<TinySa>;
    return {};
  });
}

constexpr RfbenchDriver driver{.struct_size = sizeof(RfbenchDriver), .flags = 0, .name = "tinysa", .discover = discover, .open = open};
constexpr std::array<RfbenchDriver const *, 1> drivers{&driver};
constexpr RfbenchPlugin plugin{.struct_size = sizeof(RfbenchPlugin),
                               .revision = RFBENCH_PLUGIN_ABI_REVISION,
                               .name = "tinysa",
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
