#ifndef RFBENCH_DEVICE_DEVICE_HPP
#define RFBENCH_DEVICE_DEVICE_HPP

#include <chrono>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "rfbench/transport/stream.hpp"
#include "rfbench/transport/usb_serial.hpp"

// The contract between a device plugin and the rest of RFBench. The core knows no parameter meanings; semantic tags let
// layer 2 find what it needs.

namespace rfbench::device {

// A parameter, action or stream name: lowercase ASCII, '_' and '.' between levels, "[n]" for an instance (n ≥ 1).
using Id = std::string;

// Why a call failed. timeout: the device did not answer within the plugin's own I/O timeout; disconnected: the device is gone.
enum class Code { invalid_argument, unsupported, busy, timeout, cancelled, device_error, disconnected, io_error };

// Why a call failed; id: the parameter or action concerned, "" when none.
struct Error {
  Code code;
  std::string message;
  Id id;
};

template <class T> using Result = std::expected<T, Error>;

// Severity of a Host::log message; trace is the traffic to and from the device.
enum class Level { trace, debug, info, warning, error };

// What the device did with one requested change. coerced: the device took a nearby value (RBW 4 kHz → 3 kHz).
enum class Outcome { applied, coerced, rejected };

// Why a Device call should return: pause: a command is queued; idle: nobody watches; cancel: the running action was
// cancelled; close: the device is closing.
enum class StopReason { none, pause, idle, cancel, close };

// A device address <plugin>:<locator>[?<key>=<value>[&...]], split; the option keys and values are decoded.
struct Address {
  std::string plugin;
  std::string locator;
  std::map<std::string, std::string> options;
};

/**
 * Splits an address into plugin, locator and options. The characters '?', '&', '=' and '%' inside a locator or a value are
 * percent-encoded (%3F, %26, %3D, %25) so that an address can carry another address; this function decodes them.
 *
 * @param address the address, e.g. "tinysa:/dev/ttyACM1?record=/tmp/s.jsonl"
 *
 * @return the parts, or Code::invalid_argument when there is no plugin or an escape or option is malformed
 */
[[nodiscard]] Result<Address> parse_address(std::string_view address);

/** Encodes '?', '&', '=' and '%', for a locator or an option value of an address. */
[[nodiscard]] std::string percent_encode(std::string_view text);

/**
 * Maps a transport failure to a device error: timeout → timeout, disconnected → disconnected, in_use → busy,
 * aborted → cancelled, device → device_error, failed → io_error.
 *
 * @param error the transport error
 *
 * @return the device error with the same message and an empty id
 */
[[nodiscard]] Error to_device_error(transport::Error const &error);

using Bytes = std::vector<std::byte>;

// A value that is not an array, a table or "no value".
using Scalar = std::variant<std::monostate, bool, std::int64_t, double, std::string>;

// A rectangular value: rows of cells, one cell per column.
struct Table {
  std::vector<std::string> columns;      // column ids, e.g. {"frequency", "level"}
  std::vector<std::vector<Scalar>> rows; // each row has one cell per column

  bool operator==(Table const &) const = default;
};

// What a parameter holds. std::monostate means "no value" (a read-only value the device does not report now). Numbers are
// in the parameter's unit; frequencies are double Hz.
using Value = std::variant<std::monostate, bool, std::int64_t, double, std::string, std::vector<double>, std::vector<std::int64_t>, Bytes, Table>;

// Ordered values, at most one entry per id.
using Values = std::vector<std::pair<Id, Value>>;

// The value form of a parameter. choice carries its option id as std::string; table holds a Table.
enum class Type { boolean, integer, real, text, choice, real_array, integer_array, bytes, table };

enum class Access { read, read_write, write };

// A span of values the parameter takes; step 0 means continuous.
struct Range {
  double min = 0;
  double max = 0;
  double step = 0;

  bool operator==(Range const &) const = default;
};

// One option of a choice parameter; tag_value is the option's meaning under the parameter's tag, "" when none.
struct Choice {
  std::string id;
  std::string label;
  std::string tag_value;

  bool operator==(Choice const &) const = default;
};

// When a parameter is in force: only while the parameter `id` holds one of `values`, a choice id or "true" or "false".
struct AppliesWhen {
  Id id;
  std::vector<std::string> values;

  bool operator==(AppliesWhen const &) const = default;
};

// One setting or value of the device, as the panel shows it.
struct Parameter {
  Id id;
  std::string label;       // short UI label, e.g. "RBW"
  std::string description; // one sentence: what the device does with it
  Type type = Type::real;
  Access access = Access::read_write;
  std::string unit;                                     // SI symbol: "Hz", "s", "dB", "dBm", "V", "%", "" for none
  std::vector<Range> ranges;                            // integer and real: the values lie in one of these; empty = unbounded
  std::vector<double> allowed;                          // integer and real: the only values the device takes; empty = range
  std::vector<Choice> choices;                          // choice
  std::vector<std::string> columns;                     // table: column ids
  std::vector<std::string> column_labels = {};          // table: the UI label of each column; empty: by its id
  std::vector<std::string> column_units = {};           // table: the unit of each column, "" for none; empty: none has one
  std::vector<std::vector<Choice>> column_choices = {}; // table: the options of each column, none for a number; empty: no column has any
  bool may_be_empty = false;                            // table: the device takes one without rows
  bool shapes_data = false;                             // a change alters measured data: frames carry it as provenance
  std::string tag;                                      // semantic tag, "" when none
  std::string group;                                    // id of the Group it is shown in, "" = top level
  std::string auto_of;                                  // for a boolean "auto" switch: the id of the value it automates (rbw.auto -> rbw)
  bool log_scale = false;                               // UI hint for sliders and axes
  std::optional<AppliesWhen> applies_when = {};         // unset: always in force; else the UI shows it only while this holds
  bool advanced = false;                                // an expert setting: the UI shows it under "More"
  std::optional<Value> default_value = {};              // what a preset sets; unset: a preset leaves it

  bool operator==(Parameter const &) const = default;
};

// An operation the device runs; argument and result ids are local to the action.
struct Action {
  Id id;
  std::string label;
  std::string description;
  std::vector<Parameter> arguments;
  std::vector<Parameter> results; // what run() returns, typed like arguments
  std::string prompt;             // instruction shown before running, e.g. "Connect OPEN to port 1"; "" when none
  bool long_running = false;      // progress is reported while it runs
  bool cancellable = false;
  std::string tag;
  std::string group;

  bool operator==(Action const &) const = default;
};

// trace: one frame per sweep; iq: consecutive blocks of samples; reading: one value per channel and frame, x its time.
enum class StreamKind { trace, iq, reading };

// A series of frames the device measures.
struct Stream {
  Id id; // e.g. "spectrum", "s_parameters", "rx"
  std::string label;
  StreamKind kind = StreamKind::trace;
  std::vector<Id> channels; // the channels every frame of the stream carries, in this order
  std::string group;
  Id source;               // a trace stream the server computes from the `iq` stream of this id; "" for the device's own
  std::string y_unit = {}; // the unit of the y axis of two-dimensional frames, "s" when the rows are time; "" for one-dimensional frames
  std::vector<std::string> channel_labels = {}; // what a client calls each channel, in channel order; empty: by its id

  bool operator==(Stream const &) const = default;
};

// A box of the panel; parent "" = top level; display order = schema order.
struct Group {
  Id id;
  std::string label;
  std::string parent;

  bool operator==(Group const &) const = default;
};

// The device in its current state: a parameter the current mode does not have is absent, ranges and choices are the current
// ones. A device with modes has a choice parameter tagged "device.mode".
struct Schema {
  std::string device_label; // e.g. "tinySA ULTRA+ ZS407 (tinySA4_v1.4-200-g26fc821)"
  std::vector<Group> groups;
  std::vector<Parameter> parameters;
  std::vector<Action> actions;
  std::vector<Stream> streams;

  bool operator==(Schema const &) const = default;
};

// A uniform axis: count values from start to stop. The time axis of an IQ block stops at the end of the block.
struct Grid {
  double start = 0;
  double stop = 0;
  std::uint32_t count = 0;

  bool operator==(Grid const &) const = default;
};

// The axis of a frame: a uniform grid or explicit points; unit is an SI symbol ("Hz", "s", "m", "dBm").
struct Axis {
  std::variant<Grid, std::vector<double>> points;
  std::string unit;

  bool operator==(Axis const &) const = default;
};

// One curve or one set of rows of a frame: x.count values (× y->count for 2-D). unit "" for complex S-parameters.
struct Channel {
  Id id; // "trace[1]", "s21", "rx[2]", "neg_peak"
  std::string unit;
  std::variant<std::vector<float>, std::vector<std::complex<float>>> data;
};

// Everything one sweep or one block measured, with the settings it was taken under.
struct Frame {
  Id stream;
  std::uint64_t sequence = 0;                       // set by the DeviceRunner: 1, 2, ... per stream since open
  std::uint64_t settings_sequence = 0;              // the settings sequence current when the sweep started; 0: not known
  std::chrono::system_clock::time_point time_start; // start of the sweep or block, host clock
  std::chrono::system_clock::time_point time;       // end of the sweep or block, host clock
  std::optional<std::uint64_t> device_sweep_count;  // the device's own sweep counter when it has one
  Axis x;
  std::optional<Axis> y;              // 2-D data (DPX, spectrogram): channels hold y.count rows of x.count
  std::vector<Channel> channels;      // one per Stream::channels entry, same order
  Values provenance;                  // the value of every shapes_data parameter for this sweep
  Values info;                        // per-frame device readings that are not settings; ids documented by the plugin
  bool complete = true;               // false: a partial sweep
  std::optional<std::uint32_t> swept; // set while the sweep runs: the points measured so far, from the first; NaN after them
  bool gap = false;                   // data was lost in the device or driver before this frame (overflow)
  bool uncalibrated = false;
  bool overload = false;
};

// What the plugin reports while a Device call runs. It is called only from inside that call, on the runner thread.
class Progress {
public:
  virtual ~Progress() = default;

  /**
   * Reports how far the call has come; ignored in read and write.
   *
   * @param fraction 0..1, NaN when unknown
   * @param note a short text for the user
   */
  virtual void report(double fraction, std::string_view note) = 0;

  /**
   * Says the device accepts no commands until then; may be called again to extend it.
   *
   * @param expected_end when it ends; time_point::max(): until an external event (a trigger)
   * @param note a short text for the user
   */
  virtual void busy_until(std::chrono::steady_clock::time_point expected_end, std::string_view note) = 0;

  /** Clears the busy state: the device accepts commands again. */
  virtual void not_busy() = 0;

  /**
   * Asks whether the call should return; checked at least every 50 ms inside a Device call.
   *
   * @return the first stop that holds: close, cancel (the running action), idle or pause (in acquire), else none
   */
  [[nodiscard]] virtual StopReason stop_requested() const = 0;
};

// The Progress of acquire, with what the device measured. It is called only from acquire, on the runner thread.
class Sink : public Progress {
public:
  /**
   * Delivers one frame of measured data; the runner fills in Frame::sequence. A frame that does not fit the schema or its
   * own axes is logged once and dropped.
   *
   * @param frame the frame, with its channels, axes, provenance and settings sequence
   */
  virtual void frame(Frame frame) = 0;

  /**
   * Reports values the device changed by itself (front panel, per-sweep readings, polled status).
   *
   * @param values the new values
   * @param settings_sequence the plugin's counter after the change; a shapes_data change increments it; 0: not known
   */
  virtual void changed(Values values, std::uint64_t settings_sequence) = 0;

  /** Says the schema no longer describes the device (a mode switched on the front panel); the runner re-reads schema and values. */
  virtual void schema_changed() = 0;
};

// What the device did with one requested change; value: as read back.
struct WriteResult {
  Id id;
  Outcome outcome;
  Value value;
  std::string message;
};

// What a write did: results in request order, every value that changed (side effects included), the plugin's settings
// sequence after the write, and whether the schema still describes the device.
struct WriteReport {
  std::vector<WriteResult> results;    // one per requested change, in request order
  Values changed;                      // every value that changed, side effects included (span -> sweep time)
  std::uint64_t settings_sequence = 0; // the plugin's counter after the write; 0: not known
  bool schema_changed = false;         // the write changed any field of the schema
};

// One open device. The DeviceRunner calls every method from one thread; no method throws out.
class Device {
public:
  virtual ~Device() = default; // closes the connection; must not wait for a deaf device

  /**
   * Returns the schema built from what open, read and write learned; it does no device I/O.
   *
   * @return the schema describing the device in its current state
   */
  [[nodiscard]] virtual Schema schema() = 0;

  /**
   * Reads current values, from the device what it reports and from the plugin's copy what it cannot report.
   *
   * @param ids the values to read; an empty span asks for every readable parameter
   * @param progress the caller's Progress; report is ignored here, busy_until covers waiting for a pending sweep
   *
   * @return the values, or why the read failed
   */
  [[nodiscard]] virtual Result<Values> read(std::span<Id const> ids, Progress &progress) = 0;

  // read with the ids written in braces, which a std::span takes only with a C++26 library; a derived class names it with
  // `using Device::read;`.
  Result<Values> read(std::initializer_list<Id> ids, Progress &progress) { return read(std::span<Id const>{ids.begin(), ids.size()}, progress); }

  /**
   * Applies the changes in order and reads back what they can affect; a rejected entry does not undo the applied ones.
   *
   * @param changes the values to set, in request order
   * @param progress the caller's Progress; report is ignored here, busy_until covers waiting for a pending sweep
   *
   * @return what each change did and every value that changed, or why the write failed as a whole
   */
  [[nodiscard]] virtual Result<WriteReport> write(Values const &changes, Progress &progress) = 0;

  /**
   * Runs an action; a long_running one reports progress, a cancellable one returns Error{cancelled} on cancel.
   *
   * @param action the id of the action
   * @param arguments its argument values
   * @param progress the caller's Progress
   *
   * @return the action's results, or why it failed
   */
  [[nodiscard]] virtual Result<Values> run(Id const &action, Values const &arguments, Progress &progress) = 0;

  /**
   * Delivers frames and changed values until stop_requested() is not none; it never returns after one frame.
   *
   * @param sink where to deliver frames, changed values and a schema change
   *
   * @return nothing, or why the device failed (Code::disconnected closes it)
   */
  [[nodiscard]] virtual Result<void> acquire(Sink &sink) = 0;
};

// Given to Driver::open; owned by the DeviceRunner; outlives the Device.
class Host {
public:
  virtual ~Host() = default;

  /**
   * Passes a plugin log line to the host; may be called from any thread of the plugin.
   *
   * @param level the severity
   * @param message the text
   */
  virtual void log(Level level, std::string message) = 0;

  /**
   * The lowest level the host keeps; a plugin may skip building messages below it.
   *
   * @return the level the host wants
   */
  [[nodiscard]] virtual Level log_level() const { return Level::debug; }

  /**
   * Returns the plugin's writable directory, $XDG_DATA_HOME/rfbench/<plugin>, created on first use.
   *
   * @return the directory; recordings without a path go here
   */
  [[nodiscard]] virtual std::filesystem::path data_directory() const = 0;
};

// What discovery may look at, taken once per discovery round; it opens no port or address, and never one in open.
struct DiscoveryContext {
  std::vector<transport::UsbSerialPort> serial_ports; // list_usb_serial_ports()
  std::vector<transport::UsbDevice> usb;              // list_usb_devices()
  std::vector<std::string> configured;                // addresses given to the server (rfb serve --address)
  std::vector<std::string> open;                      // addresses already open: do not touch them, report them in_use
  std::chrono::steady_clock::time_point deadline;     // discover returns by then with what it has
};

// One device discovery found, by its address.
struct Found {
  std::string address;
  std::string label;
  std::string serial;
  bool in_use = false;
  std::string role = {}; // "calibration_module" (a VNA is calibrated with it), "recording" (a file replayed) or ""
};

// One device family. Its methods run on the server's worker threads; opens of one driver run one at a time, discovers may
// overlap them.
class Driver {
public:
  virtual ~Driver() = default;

  /**
   * Returns the plugin's name; the addresses of its devices start with "<name>:".
   *
   * @return the name, e.g. "tinysa"
   */
  [[nodiscard]] virtual std::string_view name() const = 0;

  /**
   * Lists the devices of this family the context shows; it opens nothing that does not match, and never an address in
   * context.open.
   *
   * @param context what discovery may look at, and until when
   *
   * @return the devices found by the deadline
   */
  [[nodiscard]] virtual std::vector<Found> discover(DiscoveryContext const &context) = 0;

  /**
   * Opens the device the address names and reads all values; it changes nothing on the device.
   *
   * @param address the whole address, plugin prefix included
   * @param host where to log and to keep recordings
   * @param progress reports to the client that asked to open; busy_until there means "opening takes until then"
   *
   * @return the open device, or why it could not be opened
   */
  [[nodiscard]] virtual Result<std::unique_ptr<Device>> open(std::string_view address, Host &host, Progress &progress) = 0;

  /**
   * Waits until the sessions the driver closed have ended, where a device is destroyed, or an open fails, before that
   * is so. A process that ends with the device waits here first.
   *
   * @param timeout real time to wait at most
   *
   * @return true when no session is still ending
   */
  [[nodiscard]] virtual bool wait_until_released([[maybe_unused]] std::chrono::milliseconds timeout) { return true; }
};

} // namespace rfbench::device

#endif
