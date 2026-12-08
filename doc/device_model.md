# Device model and plugin interface

This is the contract between a device plugin and the rest of RFBench. A plugin describes its device as a **schema** of
parameters, actions and streams, answers **read** and **write** of parameter values, runs **actions**, and delivers
**frames** of measured data. The core knows nothing about what a parameter means; semantic **tags** let layer 2 find the
parameters it needs ([architecture](architecture.md)).

All types live in namespace `rfbench::device`, in the library `rfbench_device` (`sdk/device/include/rfbench/device/`).

## 1. Identifiers

An `Id` is a `std::string`: lowercase ASCII letters, digits, `_`, `.` as the separator of levels and `[n]` for an instance
index. Examples: `sweep.start`, `rbw.auto`, `trace[2].mode`, `marker[1].frequency`, `generator.level`.

- An id names the same function for the life of a plugin version; renaming one is a breaking change of the plugin.
- Instances are spelled out: a device with 4 traces has `trace[1].mode` … `trace[4].mode`. A count that changes at run time
  (SoapySDR channels) changes the schema (§6).

## 2. Values

```cpp
using Bytes = std::vector<std::byte>;
using Scalar = std::variant<std::monostate, bool, std::int64_t, double, std::string>;

struct Table {
  std::vector<std::string> columns;           // column ids, e.g. {"frequency", "level"}
  std::vector<std::vector<Scalar>> rows;      // each row has one cell per column
};

using Value = std::variant<std::monostate, bool, std::int64_t, double, std::string,
                           std::vector<double>, std::vector<std::int64_t>, Bytes, Table>;
using Values = std::vector<std::pair<Id, Value>>;   // ordered; one entry per id
```

- `std::monostate` means "no value" (a read-only value the device does not report now, e.g. a battery level on mains).
- A `choice` parameter carries its option id as `std::string`.
- Numbers are in the parameter's unit (§3). Frequencies are `double` Hz, never integers.

## 3. Schema

```cpp
enum class Type { boolean, integer, real, text, choice, real_array, integer_array, bytes, table };
enum class Access { read, read_write, write };

struct Range { double min; double max; double step = 0; };   // step 0: continuous
struct Choice { std::string id; std::string label; std::string tag_value; };  // tag_value: §5, "" when none

struct Parameter {
  Id id;
  std::string label;                 // short UI label, e.g. "RBW"
  std::string description;           // one sentence: what the device does with it
  Type type = Type::real;
  Access access = Access::read_write;
  std::string unit;                  // SI symbol: "Hz", "s", "dB", "dBm", "V", "%", "" for none
  std::optional<Range> range;        // integer and real
  std::vector<double> allowed;       // integer and real: the only values the device takes (RBW 1-3-10 steps); empty = range
  std::vector<Choice> choices;       // choice
  std::vector<std::string> columns;  // table: column ids
  bool shapes_data = false;          // a change alters measured data: acquisition restarts and frames carry it as provenance
  std::string tag;                   // semantic tag (§5), "" when none
  std::string group;                 // id of the Group it is shown in
  std::string auto_of;               // for a boolean "auto" switch: the id of the value it automates (rbw.auto -> rbw)
  bool log_scale = false;            // UI hint for sliders and axes
};

struct Action {
  Id id;
  std::string label;
  std::string description;
  std::vector<Parameter> arguments;  // ids are local to the action, e.g. "frequency"
  std::string prompt;                // instruction shown before running, e.g. "Connect OPEN to port 1"; "" when none
  bool long_running = false;         // runs as an operation with progress (§4)
  bool cancellable = false;
  std::string tag;
  std::string group;
};

enum class StreamKind { trace, complex_trace, iq, scalar };

struct Stream {
  Id id;                             // e.g. "trace[1]"
  std::string label;
  StreamKind kind;
  std::string group;
};

struct Group { Id id; std::string label; std::string parent; };   // parent "" = top level; order = order in the schema

struct Schema {
  std::string device_label;          // e.g. "tinySA ULTRA+ ZS407 (fw v1.4-200)"
  std::string mode;                  // id of the current mode, "" when the device has one
  std::vector<Group> groups;
  std::vector<Parameter> parameters;
  std::vector<Action> actions;
  std::vector<Stream> streams;
};
```

Rules:
- The schema describes the device **in its current mode**. A parameter the mode does not have is absent, not disabled.
- The plugin puts every function of the device it can reach into the schema: settings, actions, the device's own markers
  and measurements, status values. Coverage is tracked per plugin in its document (`doc/plugins/<plugin>.md`).
- Ranges and allowed values are the device's, read from the device where it reports them.

## 4. Device and driver interfaces

```cpp
enum class Code { invalid_argument, unsupported, busy, timeout, cancelled, device_error, disconnected, io_error };
struct Error { Code code; std::string message; Id id; };    // id: the parameter or action concerned, "" when none
template <class T> using Result = std::expected<T, Error>;

enum class Outcome { applied, coerced, rejected };
struct WriteResult { Id id; Outcome outcome; Value value; std::string message; };   // value: as applied (read back)
struct WriteReport {
  std::vector<WriteResult> results;  // one per requested change, in request order
  Values changed;                    // every value that changed, side effects included (span change -> sweep time)
};

enum class Level { debug, info, warning, error };

class Progress {                     // given to long actions and to acquire
public:
  virtual ~Progress() = default;
  virtual void report(double fraction, std::string_view note) = 0;   // fraction 0..1, NaN when unknown
  virtual void busy_until(std::chrono::steady_clock::time_point expected_end) = 0;  // device deaf until then
  virtual bool stop_requested() const = 0;
};

class Sink : public Progress {       // given to acquire
public:
  virtual void frame(Frame frame) = 0;
  virtual void changed(Values values) = 0;      // values the device changed by itself or that the plugin re-read
  virtual void schema_changed() = 0;            // the host calls schema() again
  virtual void log(Level level, std::string message) = 0;
};

class Device {
public:
  virtual ~Device() = default;
  virtual Schema schema() = 0;
  virtual Result<Values> read(std::span<const Id> ids) = 0;            // empty span: every readable parameter
  virtual Result<WriteReport> write(Values const &changes) = 0;
  virtual Result<Values> run(Id const &action, Values const &arguments, Progress &progress) = 0;
  virtual Result<void> acquire(Sink &sink) = 0;
};

struct Found { std::string address; std::string label; std::string serial; bool in_use = false; };

class Driver {
public:
  virtual ~Driver() = default;
  virtual std::string_view name() const = 0;                            // "tinysa"; addresses start with "tinysa:"
  virtual std::vector<Found> discover(DiscoveryContext const &context) = 0;
  virtual Result<std::unique_ptr<Device>> open(std::string_view address, Host &host) = 0;
};
```

### Threading

- The host (`DeviceRunner`, §7) calls every `Device` method from **one thread per open device**. A plugin needs no locks
  unless it starts threads of its own (an SDR's transmit thread), and then it synchronizes them itself.
- `Progress`, `Sink` and `Host` methods may be called from that thread only.

### write

- `changes` is applied **in order**. The plugin may reorder entries when the order given cannot be applied (moving the window
  1–2 GHz to 3–4 GHz by start first); it reports results in request order anyway.
- The write is not atomic: a rejected entry does not undo the applied ones.
- After applying, the plugin reads back what the changes can affect and reports it in `changed`, with the device's actual
  values (`coerced` when the device rounded: RBW 4 kHz → 3 kHz).
- Whatever can be set is attempted: the core applies no limits of its own. Range checks happen only where the device would
  otherwise misbehave silently; the plugin then rejects with `invalid_argument`.

### run

- A short action returns when done. A `long_running` action reports progress through `progress.report` and returns its result
  values; a `cancellable` one checks `progress.stop_requested()` and returns `cancelled`.

### acquire

- Called by the host while a client watches any stream. It takes measurements and delivers frames until
  `stop_requested()` is true, then returns. It does **not** return after every frame.
- The plugin lets the device sweep at its own pace: a sweep of minutes is normal. While the device cannot accept commands
  (tinySA during `scan`), the plugin calls `busy_until` with the expected end; the host then queues commands and tells
  clients when the device will answer.
- When `stop_requested()` becomes true the plugin returns as soon as the device protocol allows, **without aborting a sweep
  that a later acquire can still collect**. The plugin aborts the sweep in progress only when a write changed a
  `shapes_data` parameter.

### Errors and lost devices

- `disconnected`: the device is gone (USB unplugged, TCP closed). The host closes the device and reports it.
- `timeout`: the device did not answer within the plugin's own I/O timeout.
- Exceptions must not leave a plugin method: the plugin entry wrapper (§7) converts them into `device_error`.

## 5. Semantic tags

A tag says what a parameter **is**, in its unit, so that layer 2 can find it on any device. A tag is an annotation only: it
carries no validation and no coupling. Untagged parameters are fully usable in the device panel.

| Tag | Type | Meaning |
| --- | --- | --- |
| `spectrum.start`, `spectrum.stop`, `spectrum.center`, `spectrum.span` | real, Hz | sweep window |
| `spectrum.points` | integer | points per trace |
| `spectrum.rbw`, `spectrum.vbw` | real, Hz | resolution and video bandwidth (the resolved number, never "auto") |
| `spectrum.enbw_ratio` | real | equivalent noise bandwidth ÷ RBW of the RBW filter |
| `spectrum.detector` | choice | detector; options carry `tag_value` (below) |
| `spectrum.trace_mode` | choice | device trace mode: `tag_value` `clear_write`, `max_hold`, `min_hold`, `average`, `view` |
| `spectrum.average_domain` | choice | `tag_value` `log`, `power`, `voltage` |
| `spectrum.average_count` | integer | sweeps averaged by the device |
| `spectrum.sweep_time` | real, s | sweep time |
| `spectrum.ref_level` | real, dBm | reference level |
| `spectrum.attenuation` | real, dB | input attenuation |
| `spectrum.preamp` | boolean | preamplifier |
| `spectrum.single_sweep` | action | take one sweep |
| `vna.points`, `vna.ifbw`, `vna.port_power`, `vna.cal_state`, `vna.s_parameter` | | VNA equivalents |
| `iq.center`, `iq.sample_rate`, `iq.gain`, `iq.bandwidth` | | SDR receive |
| `generator.frequency`, `generator.level`, `generator.output` | | signal generator |

Detector `tag_value`s describe **what the trace data contains**, not the vendor's name: `peak`, `neg_peak`, `sample`, `rms`,
`average_voltage`, `normal` (alternating max/min, Rosenfell), `auto_peak` (both peaks delivered). The R&S FSH "Auto Peak"
trace holds positive peaks only, so it maps to `peak`. An option without an equivalent has `tag_value` `vendor:<name>`.

New tags are added to this table when a layer 2 function needs one.

## 6. Frames

```cpp
struct Grid { double start; double stop; std::uint32_t count; };          // uniform x axis
struct Axis { std::variant<Grid, std::vector<double>> points; std::string unit; };   // unit "Hz", or "s" in zero span

struct Frame {
  Id stream;
  std::uint64_t settings_sequence;   // §6.1
  std::chrono::system_clock::time_point time;           // end of the sweep, host clock
  std::optional<std::uint64_t> device_sweep_count;      // the device's own sweep counter when it has one
  Axis x;
  std::string y_unit;                // "dBm", "dB", "V", "" for complex S-parameters
  std::variant<std::vector<float>, std::vector<std::complex<float>>> data;
  Values provenance;                 // values of every shapes_data parameter when the sweep started (read back, not requested)
  bool complete = true;              // false: a partial sweep (stopped early)
  bool uncalibrated = false;
  bool overload = false;
};
```

### 6.1 Settings sequence

The plugin keeps a counter that it increments whenever a `shapes_data` parameter changes, by a write, a mode change or a
change it detected on the device. A frame carries the counter value that was current when its sweep started. A client that
changed a setting ignores frames with a lower value; the first complete frame with the new value is the first valid one.

### 6.2 Schema changes

A mode change or a change of instance counts makes the plugin call `sink.schema_changed()` (or return from `write`, after
which the host asks anyway). The host then calls `schema()` and `read({})` and sends both to clients whole.

## 7. SDK services

| Item | Purpose |
| --- | --- |
| `RFBENCH_PLUGIN(DriverClass)` | defines `extern "C" rfbench_plugin_entry()`: ABI record (§8) and a factory of the driver |
| `DeviceRunner` | owns one open `Device` and its thread: command queue, acquire loop, busy state, exception wrapper |
| `PluginLibrary` | loads a plugin module (`dlopen`), checks the ABI record, creates the driver |
| `Host` | given to `open`: logging and the plugin's data directory |
| `DiscoveryContext` | USB devices (VID, PID, serial, manufacturer, product, tty path), configured addresses, addresses already open |

`DeviceRunner` rules:
- Commands (`read`, `write`, `run`, `schema`) wait in a queue. If acquire runs, the runner requests a stop, waits for acquire
  to return, runs the queued commands, then resumes acquire.
- While the plugin is busy (`busy_until`), new commands stay queued; the runner reports the expected end to its owner.
- A device that has not returned from a call for longer than its expected end plus 10 s is reported as unresponsive; the
  runner does not kill threads. The owner may close it once the call returns.

## 8. ABI of plugin modules

Plugins are shared libraries loaded in the server process. They are built with the same toolchain family as the server.
`rfbench_plugin_entry()` returns a record that the loader checks before it uses anything else:

| Field | Check |
| --- | --- |
| `abi_version` | equals the server's `rfbench::device::abi_version` (incremented on any change to this document's types) |
| `glibcxx_release` (`_GLIBCXX_RELEASE`) | plugin ≤ server |
| `glibcxx_cxx11_abi` (`_GLIBCXX_USE_CXX11_ABI`) | equal |
| `cplusplus` (`__cplusplus`) | equal |

A module failing a check is refused with a message naming the field. Exceptions do not cross the boundary (§4).
