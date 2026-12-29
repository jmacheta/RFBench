# Device model and plugin interface

The contract between a device plugin and the rest of RFBench. A plugin describes its device as a **schema** of
parameters, actions and streams, answers **read** and **write**, runs **actions** and delivers **frames**. The core
knows nothing about what a parameter means; semantic **tags** let layer 2 find what it needs
([architecture](architecture.md)).

Namespace `rfbench::device`, static library `rfbench_device` (`sdk/device/`), position independent with hidden
visibility, linked into the server and every plugin module; depends on `rfbench_transport` (USB enumeration). Headers in
`sdk/device/src/include/rfbench/device/`: `device.hpp` (§1–§7, §10), `plugin.hpp` (§9), `clock.hpp` and `runner.hpp`
(§8), `json.hpp` (§11), `helpers.hpp` ([plugin guide](plugin_guide.md#shared-helpers)).

## 1. Identifiers and addresses

An `Id` is a `std::string`: lowercase ASCII letters, digits, `_`, `.` between levels and `[n]` for an instance index
(n ≥ 1): `sweep.start`, `rbw.auto`, `trace[2].mode`.

- An id names the same function for the life of a plugin version.
- Instances are spelled out (`trace[1].mode` … `trace[4].mode`); a count that changes at run time changes the schema
  (§7).

An address is `<plugin>:<locator>[?<key>=<value>[&...]]`, e.g. `tinysa:/dev/ttyACM1?record=/tmp/s.jsonl`,
`sim:analyzer?speed=1000&seed=1`. `Driver::open` receives the whole address. `parse_address(std::string_view)` returns
`Result<Address>` with `plugin`, `locator` and `options` (`std::map<std::string, std::string>`). The characters `?`,
`&`, `=` and `%` inside a locator or a value are percent-encoded (`%3F`, `%26`, `%3D`, `%25`), so that an address can
carry another (the relay); `parse_address` decodes them.

## 2. Values

```cpp
using Id = std::string;
using Bytes = std::vector<std::byte>;
using Scalar = std::variant<std::monostate, bool, std::int64_t, double, std::string>;

struct Table {
  std::vector<std::string> columns;           // column ids, e.g. {"frequency", "level"}
  std::vector<std::vector<Scalar>> rows;      // each row has one cell per column
};

using Value = std::variant<std::monostate, bool, std::int64_t, double, std::string,
                           std::vector<double>, std::vector<std::int64_t>, Bytes, Table>;
using Values = std::vector<std::pair<Id, Value>>;   // ordered; at most one entry per id
```

- `std::monostate` is "no value": the device does not report it now (battery level on mains, a setting with no value
  until written).
- A `choice` parameter carries its option id as `std::string`.
- Numbers are in the parameter's unit (§3). Frequencies are `double` Hz.
- Construct values explicitly (`Value{std::string{"auto"}}`, `Value{2.0}`), never from `const char*`.

## 3. Schema

```cpp
enum class Type { boolean, integer, real, text, choice, real_array, integer_array, bytes, table };
enum class Access { read, read_write, write };

struct Range { double min = 0; double max = 0; double step = 0; };   // step 0: continuous
struct Choice { std::string id; std::string label; std::string tag_value; };  // tag_value: §5, "" when none

struct Parameter {
  Id id;
  std::string label;                 // short UI label, e.g. "RBW"
  std::string description;           // one sentence: what the device does with it
  Type type = Type::real;
  Access access = Access::read_write;
  std::string unit;                  // SI symbol: "Hz", "s", "dB", "dBm", "V", "%", "" for none
  std::vector<Range> ranges;         // integer and real: the values lie in one of these; empty = unbounded
  std::vector<double> allowed;       // integer and real: the only values the device takes; empty = range
  std::vector<Choice> choices;       // choice
  std::vector<std::string> columns;  // table: column ids
  std::vector<std::string> column_labels;  // table: the UI label of each column; empty: by its id
  std::vector<std::string> column_units;   // table: the unit of each column, "" for none; empty: none has one
  std::vector<std::vector<Choice>> column_choices;  // table: the options of each column, none for numbers and text; empty: none has any
  bool may_be_empty = false;         // table: the device takes one without rows
  bool shapes_data = false;          // a change alters measured data: frames carry it as provenance (§6)
  std::string tag;                   // semantic tag (§5), "" when none
  std::string group;                 // id of the Group it is shown in, "" = top level
  std::string auto_of;               // for a boolean "auto" switch: the id of the value it automates (rbw.auto -> rbw)
  bool log_scale = false;            // UI hint for sliders and axes
  std::optional<AppliesWhen> applies_when; // in force only while another parameter holds one of these values
  bool advanced = false;             // an expert setting: a UI shows it apart, under "More"
  std::optional<Value> default_value;  // what a preset sets; unset: a preset leaves it
};

struct AppliesWhen {
  Id id;                             // a choice or boolean parameter of the same schema
  std::vector<std::string> values;   // its choice ids, or "true" / "false"
};

struct Action {
  Id id;
  std::string label;
  std::string description;
  std::vector<Parameter> arguments;  // argument ids are local to the action, e.g. "frequency"
  std::vector<Parameter> results;    // what run() returns, typed like arguments; ids local to the action
  std::string prompt;                // instruction shown before running, e.g. "Connect OPEN to port 1"; "" when none
  bool long_running = false;         // progress is reported while it runs
  bool cancellable = false;
  std::string tag;
  std::string group;
};

enum class StreamKind { trace, iq, reading };   // trace: one frame per sweep; iq: blocks of samples (§6.3); reading: §6.4

struct Stream {
  Id id;                             // e.g. "spectrum", "s_parameters", "rx"
  std::string label;
  StreamKind kind = StreamKind::trace;
  std::vector<Id> channels;          // the channels every frame of the stream carries, in this order (§6)
  std::string group;
  Id source;                         // set by the server only: the `iq` stream a computed spectrum comes from
  std::string y_unit;                // two-dimensional frames (§6): the unit of their y axis, "s" when the rows are time
  std::vector<std::string> channel_labels;  // what a client calls each channel ("RX2 · LNAL"), in order; empty: by its id
};

struct Group { Id id; std::string label; std::string parent; };   // parent "" = top level; display order = schema order

struct Schema {
  std::string device_label;          // e.g. "tinySA ULTRA+ ZS407 (tinySA4_v1.4-200-g26fc821)"
  std::vector<Group> groups;
  std::vector<Parameter> parameters;
  std::vector<Action> actions;
  std::vector<Stream> streams;
};
```

Rules:

- The schema describes the device **in its current state**: a parameter the current mode lacks is absent; ranges and
  choices that depend on other settings are the current ones. A device with modes has a `choice` tagged `device.mode`.
- Every function of the device belongs in the schema eventually: settings, actions, the device's own markers and
  measurements, status values. Coverage is tracked in `doc/plugins/<plugin>.md`.
- Ranges and allowed values are the device's, read from it where it reports them. A range with gaps is several `Range`s.
  They say what a write takes; a window edge that center and span set may read outside its own.
- A complex setting (an SDR's DC offset) is two `real` parameters `<id>.re` and `<id>.im`.
- A parameter that has an effect only with some value of another (FM deviation with the FM waveform) stays in the schema
  and names that value in `applies_when`. A UI hides it otherwise, and when the named parameter is itself out of force.
  It can still be read and written.
- Mark what a user rarely needs as `advanced` (DC offset, IQ balance, FFT window, corrections, offsets, per-element gain
  where an overall gain exists). No section of a device is made of advanced settings only.
- `default_value` is the start setting: the server's [preset](protocol.md#preset) writes it and a UI shows which expert
  settings differ from it. Leave it unset for what belongs to the setup (reference clock, antenna, port, corrections). A
  device with a preset of its own offers it as an action tagged `device.preset` and names only what that one leaves.

## 4. Device and driver interfaces

```cpp
enum class Code { invalid_argument, unsupported, busy, timeout, cancelled, device_error, disconnected, io_error };
struct Error { Code code; std::string message; Id id; };    // id: the parameter or action concerned, "" when none
template <class T> using Result = std::expected<T, Error>;

enum class Level { trace, debug, info, warning, error };
enum class Outcome { applied, coerced, rejected };

struct WriteResult { Id id; Outcome outcome; Value value; std::string message; };   // value: as read back
struct WriteReport {
  std::vector<WriteResult> results;        // one per requested change, in request order
  Values changed;                          // every value that changed, side effects included (span -> sweep time)
  std::uint64_t settings_sequence = 0;     // the plugin's counter after the write (§6.1)
  bool schema_changed = false;             // the write changed any field of the schema (§7)
};

enum class StopReason { none, pause, idle, cancel, close };   // §4.4, §4.5

class Progress {                           // given to every Device call except schema()
public:
  virtual ~Progress() = default;
  virtual void report(double fraction, std::string_view note) = 0;   // 0..1, NaN when unknown; run: action progress,
                                                                     // acquire: sweep progress; ignored in read and write
  virtual void busy_until(std::chrono::steady_clock::time_point expected_end, std::string_view note) = 0;  // deaf until then;
                                                                     // time_point::max(): until an external event (trigger)
  virtual void not_busy() = 0;
  virtual StopReason stop_requested() const = 0;
};

class Sink : public Progress {             // given to acquire
public:
  virtual void frame(Frame frame) = 0;
  virtual void changed(Values values, std::uint64_t settings_sequence) = 0;  // values the device changed by itself
  virtual void schema_changed() = 0;
};

class Device {
public:
  virtual ~Device() = default;             // closes the connection; must not wait for a deaf device
  virtual Schema schema() = 0;
  virtual Result<Values> read(std::span<const Id> ids, Progress &progress) = 0;   // empty span: every readable parameter
  virtual Result<WriteReport> write(Values const &changes, Progress &progress) = 0;
  virtual Result<Values> run(Id const &action, Values const &arguments, Progress &progress) = 0;
  virtual Result<void> acquire(Sink &sink) = 0;
};

class Driver {
public:
  virtual ~Driver() = default;
  virtual std::string_view name() const = 0;                            // "tinysa"; addresses start with "tinysa:"
  virtual std::vector<Found> discover(DiscoveryContext const &context) = 0;
  virtual Result<std::unique_ptr<Device>> open(std::string_view address, Host &host, Progress &progress) = 0;
  virtual bool wait_until_released(std::chrono::milliseconds timeout) { return true; }
};
```

`wait_until_released` returns once the sessions the driver closed have ended, or false after `timeout`. Override it when
a session still ends after the `Device` is destroyed or after `open` failed (a disconnect on its own thread): a [plugin
host](server.md#process-host) calls it before it answers or ends.

**Open reads, close ends the session.** Opening reads the current configuration and changes nothing, so that someone
using the device is not disturbed. Closing ends the session (connection, stream, library handle) and changes nothing
either; each plugin's document says what close leaves behind. An operation sends what it needs when it runs (a sweep
mode, a data format), not at open. Where it changed a state the device cannot report back (an FSH `INIT:CONT`), the end
of a continuous watch puts the device back to its normal state ([fsh](plugins/fsh.md) §2d).

### 4.1 Threading and exceptions

- `DeviceRunner` (§8) calls every `Device` method from **one thread per open device**. A plugin needs no locks unless it
  starts threads of its own (an SDR's transmit thread).
- `Progress` and `Sink` are called only from inside a `Device` method, on that thread. `Host::log` may be called from
  any thread of the plugin.
- Plugins return errors, they do not throw; the runner turns a stray exception into `Error{Code::device_error}`.
- Every `Device` call checks `stop_requested()` at least every 50 ms, also while waiting for a deaf device: read in
  slices of at most 50 ms (`Stream::read_until` keeps partial input). A `Scpi` session's `is_aborted` reads a
  `Progress *current` that the plugin sets at the start of each call and clears at its end, and aborts on `close` or
  `cancel` only: `pause` and `idle` wait for the reply in flight, because an aborted query's late reply would answer the
  next one. On `close` the call returns at once, with `Error{Code::cancelled}` when it had not finished.
- `Driver` methods are called from the server's worker threads. `open` calls of one driver run one at a time; `discover`
  may run while an `open` of the same driver runs.
- The same rules hold when the plugin runs in a [process of its own](server.md#process-host): `stop_requested()` reads
  what the server pushed, `Host::log` lines written while no call runs arrive with the next call, and the process lives
  until `Driver::wait_until_released` returns, 30 s at most.

### 4.2 read and write

- `read` returns current values from the device; the plugin answers from its own copy only for values the device cannot
  report.
- `write` applies `changes` **in order** and reports results in request order. It may reorder them when the given order
  cannot be applied (moving a window from 1–2 GHz to 3–4 GHz, start first).
- A write is not atomic: a rejected entry does not undo the applied ones.
- A refused entry is `rejected` with a message and carries the value the device holds (`std::monostate` when none). The
  call returns `Error` only when it could not be carried out at all (device gone, timeout, I/O error).
- A write names each id at most once.
- `check_change` (`helpers.hpp`) rejects against the current schema: `unknown parameter`, `read-only`, a wrong type
  (`a boolean is required`, `an integer is required`, …), `a finite number is required`, `not one of the choices`. An
  `integer` takes an int64 only; a `real` an int64 or a finite double.
- There are no limits beyond the device's own: whatever can be set is attempted. The plugin rejects only values the
  device would silently misinterpret, with the reason.
- A number outside the range is `coerced` to the nearest limit, as front panels do, with the value applied. `rejected`
  is for a wrong type, unknown choice, non-finite number, a parameter not writable in this mode, and rules that reject
  by design (a negative span, `set generator.level first`). A device that answers an out-of-range number with its own
  error keeps that answer, stated in its plugin document ([fsh](plugins/fsh.md) §2c).
- After applying, the plugin reads back what the changes can affect: an entry the device rounded is `coerced` (RBW 4 kHz
  → 3 kHz), and `changed` holds every value that changed, including recomputed ones (a window write in auto RBW changes
  RBW and sweep time).
- A write that would leave `sweep.start` above `sweep.stop` is `coerced`, not `rejected`: the written edge wins and the
  other moves toward it as far as the smallest span of the current sweep mode allows; the window entries are `coerced`
  with the window the device holds. The plugin computes the window by applying the entries in request order (it may send
  the commands in another order), collapsing at the entry that inverts it, so a write of both edges ends on the edge
  written last; a later edge entry that lands as written ends the collapse and is `applied`. A write that inverts the
  window without an edge entry (a negative `sweep.span`) is `rejected`. A written center inside the range is kept and
  the span narrows around it when it must; one outside keeps the span and moves to the nearest place. A device with its own rule follows that rule,
  stated in its plugin document.
- If a sweep of an earlier `acquire` is still pending and the write changes a `shapes_data` parameter, `write` aborts it
  (or, on a device that cannot abort, waits for its end with `busy_until`) before applying.

### 4.3 Changes made outside RFBench

The front panel or another program can change settings. The runner calls `read({})` when the first client starts
watching, and every `write` reads back what it can affect. While watched, `acquire` reports what the device changes by
itself with `Sink::changed`: values that come with every sweep (device markers, native results, a sweep header that
differs from the plugin's copy) and status values it polls at a rate it chooses (battery, power meter, GNSS fix). A
`shapes_data` change increments the settings sequence; a schema change (mode switched on the panel) calls
`schema_changed()`. What the device does not report stays unseen until the next read ("Refresh" in the web UI).

### 4.4 run

A short action returns when done. A `long_running` action calls `progress.report`; a `cancellable` one checks
`stop_requested()` and returns `Error{Code::cancelled}` when it is `cancel` or `close`. Queued commands do not interrupt
a running action; only `acquire` is paused for them.

### 4.5 acquire

The runner calls it while at least one client watches. It delivers frames and changed values until `stop_requested()` is
not `none`; it does not return after every frame.

- It collects what the device measures **in its current run state** and never changes it, and it never aborts a sweep
  (`write` does, §4.2). Run, stop, single sweep and triggers are ordinary parameters and actions: `single_sweep` arms
  the device and returns, `acquire` delivers the frame.
- A device that is stopped, or waits for a trigger while responsive, delivers no frames: `acquire` polls the status
  values that are due (`changed`) and returns; the runner calls it again after 1 s.
- The device measures at its own pace (a sweep of minutes is normal). While it cannot accept commands (tinySA during
  `scan`), call `busy_until` with the expected end, again to extend it, and `not_busy` as soon as it accepts commands
  (unless the next deaf period follows at once). A call may return with busy set only while the device is still deaf. A
  deaf trigger wait is `busy_until(time_point::max(), "waiting for trigger")`. A device that stays responsive during a
  long sweep does not call `busy_until`; it reports progress with `report`.
- `StopReason::pause` (a command is queued): return as soon as the protocol allows **without aborting** the sweep or
  stream. Remember a pending sweep for the next `acquire`; a hardware stream (SDR) keeps running, and lost samples set
  `gap` on the next frame. On a deaf device return at once; it stays busy and the next call waits for the end.
- `StopReason::idle` (nobody watches): stop what was started for acquisition (hardware streams), let a deaf sweep finish
  as on `pause`, return.
- `StopReason::close`: return at once, abandoning any read in progress.
- Data a vendor library delivers on its own threads is queued by the plugin and delivered from `acquire`.
- `schema_changed()` inside `acquire` makes the runner pause it, then call `schema()` and `read({})`.

### 4.6 Errors and lost devices

- `disconnected`: the device is gone (USB unplugged, TCP closed); the runner closes the device.
- `timeout`: the device did not answer within the plugin's own I/O timeout.
- `Error to_device_error(transport::Error const &)` maps transport errors: `timeout` → `timeout`, `disconnected` →
  `disconnected`, `in_use` → `busy`, `aborted` → `cancelled`, `device` → `device_error`, `failed` → `io_error`.

## 5. Semantic tags

A tag says what a parameter **is**, so that layer 2 finds it on any device. It is an annotation only (no validation, no
coupling); untagged parameters are fully usable. The conformance suite (`sdk/conformance/src/schema_check.cpp`) checks
tagged ids, units and `shapes_data` against this table.

| Tag | id (label) | Type, unit | `shapes_data` | Meaning |
| --- | --- | --- | --- | --- |
| `spectrum.start` | `sweep.start` (Start) | real, Hz | yes | sweep window of any frequency sweep, spectrum or network analyzer |
| `spectrum.stop` | `sweep.stop` (Stop) | real, Hz | yes | |
| `spectrum.center` | `sweep.center` (Center) | real, Hz | yes | |
| `spectrum.span` | `sweep.span` (Span) | real, Hz | yes | 0 is zero span (§6) |
| `spectrum.points` | `sweep.points` (Points) | integer | yes | points per trace |
| `spectrum.rbw` | `rbw` (RBW) | real, Hz | yes | resolution bandwidth, the resolved number, never "auto" |
| `spectrum.vbw` | `vbw` (VBW) | real, Hz | yes | video bandwidth, resolved |
| `spectrum.enbw_ratio` | `enbw_ratio` (ENBW ratio) | real | yes | equivalent noise bandwidth ÷ RBW of the RBW filter |
| `spectrum.image_rejection` | `signal_id` (Signal ID) | boolean | yes | the device removes its receiver's images, for a longer sweep |
| `spectrum.detector` | `detector` (Detector) for channel `trace[1]`, `trace[n].detector` (Trace n detector), n ≥ 2 | choice | yes | detector of a channel's trace; options carry `tag_value` (below) |
| `spectrum.trace_mode` | `trace[1].mode` (Trace mode), `trace[n].mode` (Trace n mode) | choice | yes | device trace mode: `tag_value` `clear_write`, `max_hold`, `min_hold`, `average`, `view` |
| `spectrum.average_count` | `trace[1].average_count`, `trace[n].average_count` (Sweep count) | integer | yes | sweeps averaged by the device |
| `spectrum.trace_enabled` | `trace[n].enabled` (Trace n), n ≥ 2 | boolean | yes | whether channel `trace[n]` is delivered |
| `spectrum.sweep_time` | `sweep_time` (Sweep time) | real, s | yes | |
| `spectrum.level_unit` | `unit.power` (Unit) | choice | yes | unit of the level axis; `tag_value`s are the symbols the device shows (`dBm`, `dBµV`, …) |
| `spectrum.ref_level` | `ref_level` (Reference level) | real, level unit | device | unit of `spectrum.level_unit`, without one as the plugin document states; `shapes_data` yes where it sets the input range (FSH, RSA), no where display only (tinySA, sim, SDRs) |
| `spectrum.display_range` | `display.range` (Display range) | real, dB | no | level span of the display, from the reference level down |
| `spectrum.attenuation` | `attenuation` (Attenuation) | real, dB | yes | input attenuation |
| `spectrum.preamp` | `preamp` (Preamp) | boolean | yes | preamplifier or LNA |
| `spectrum.continuous` | `continuous` (Continuous) | boolean | no | sweeps continuously; false: only when armed |
| `spectrum.single_sweep` | `single_sweep` (Single sweep) | action | — | arm one sweep; its frame comes from `acquire` |
| `device.preset` | `preset` (Preset) | action | — | the device's own preset; it may change any setting, the runner reads schema and values again |
| `spectrum.trigger` | `trigger.mode`, `.source`, `.level`, `.slope`, `.position` (Trigger mode, …) | choice, real; level unit or % (`.level`), % (`.position`) | yes | Trigger below |
| `correction.transducer` | `correction.transducer[c].state`, `.select`, `.unit` (the transducer's name with on, factor, unit) | boolean, choice, text | yes | Transducers below |
| `device.position` | `position.latitude`, `.longitude`, `.altitude`, `.fix`, `.satellites` (Latitude, Longitude, Altitude, Fix, Satellites) | °, °, m, choice, integer | no | GPS position, read-only (Position below) |
| `device.fault` | `status.` + `pll_unlocked`, `level_error`, `adc_overload`, `adc_overrange`, `receiver_fault`, `over_temperature`, `battery_over_temperature`, `battery_error`, `ref_osc_unlock`, `low_supply`, `data_lost` | boolean or text, read-only | no | a fault: the flag is set, or the text says why. The web UI shows it on the device card; a status section without one sums up as `ok` |
| `device.max_input_level` | `max_input_level` (Max input level) | real, dBm, read-only | no | maximum safe input, the data sheet's damage level ([input warning](measurement.md#input-warning)) |
| `device.mode` | `mode` (Mode) | choice | yes | a change changes the schema; option ids `analyzer`, `receiver`, `network_analyzer`, `generator`, `iq`, `other` |
| `generator.frequency` | `generator.frequency` (Frequency) | real, Hz | yes | |
| `generator.level` | `generator.level` (Level) | real, dBm | yes | in a network analyzer mode the stimulus level of the sweep |
| `generator.output` | `generator.output` (Output) | boolean | yes | none in network analyzer mode: the stimulus is on while it sweeps |
| `iq.center` | `iq.center` (Center), `rf.frequency` (LO frequency; SDRs: the derived LO) | real, Hz | yes | center of the `iq` streams; a device with an `iq` stream carries it and `iq.sample_rate` ([spectrum](measurement.md#spectrum-from-iq)) |
| `iq.sample_rate` | `iq.sample_rate`, `rf.sample_rate` (Sample rate; SDRs) | real, Hz | yes | |
| `vna.if_bandwidth` | `if_bandwidth` (IF bandwidth) | real, Hz | yes | |
| `vna.segments` | `sweep.segments` (Segments) | table | yes | the parts of a segmented sweep: `start`, `stop` (Hz), `points`, `if_bandwidth` (Hz), `level` (dBm); in force while `sweep.type` is `segments` ([segments](#segmented-sweep)) |
| `vna.parameters` | `s_parameters.select` (S-parameters) | choice | yes | what a sweep measures, so also which ports transmit; `tag_value` the channel ids joined by `,` (`s11,s21`) |
| `vna.calibration` | `calibration.active` (Calibration) | text | yes | the active error correction as the device names it, `None` without |
| `receiver.frequency` | `receiver.frequency` (Frequency) | real, Hz | no | where a receiver measures while it does not scan |
| `receiver.detector` | `level[n].detector` (Detector n), n ≥ 1 | choice | no | what channel `level[n]` of the readings holds; options carry a detector's `tag_value`, `off` leaves the channel out |
| `receiver.scan` | `scan.ranges` (Ranges) | table | yes | the parts of a scan: `start`, `stop`, `step`, `rbw` (Hz), `time` (s) and, as the device has them, `attenuation`, `preamp`, `input` ([scan ranges](#scan-ranges)); `log_scale`: its plot starts with a log axis |
| `receiver.peaks` | `scan.peaks` (Peak list), `scan.final` (Final results, read-only) | table | no | points on the plot of the scan: `frequency` (Hz), `trace` (n of `trace[n]`), `level`; the final results also `detector` |
| `ecal.port_standard` | `port[n].standard` (Port n) | choice | no | standard the calibration module switches to port n: `none`, `open`, `short`, `load`, `through<m>` (port m switches too) |
| `ecal.stable` | `temperature.stable` (Temperature stable) | boolean | no | the stored coefficients are valid |
| `ecal.coefficient_set` | `coefficients.set` (Coefficient set) | choice | no | set of stored coefficients the tables are read from |
| `ecal.coefficients` | `coefficients.p<n>_open`, `_short`, `_load`; `coefficients.p<n><m>_through`, n < m (Port n open, …; Through n-m) | table | no | S-parameters of one standard: columns `frequency` (Hz), `s11_re`, `s11_im`, a through also `s21_…`, `s12_…`, `s22_…` |

Detector `tag_value`s say **what the trace data contains**, not the vendor's name: `peak`, `neg_peak`, `sample`, `rms`,
`average_voltage`, `quasi_peak`, `cispr_average`, `cispr_rms` (weighted as CISPR 16-1-1 says), `normal` (alternating max/min, Rosenfell), `auto_peak` (positive and negative peak as two channels of
one frame). The FSH "Auto Peak" trace holds positive peaks only, so it is `peak`. A detector or trace mode option
outside the list has `tag_value` `vendor:<name>`. An SDR's gain, antenna and bandwidth carry no tag: no layer-2 function
reads them. New tags are added as needed.

**Device traces.** A device with several detector traces carries per channel `trace[n]` (n ≥ 2) the switch
`trace[n].enabled` (a change changes the channel set, so it is a schema change) and, with a detector per trace,
`trace[n].detector`. Channel `trace[1]` is always delivered, has no switch, and its detector is `detector`. A setting
the device holds once for several traces shows on the others as a read-only `trace[n].mode`, `.detector` or
`.average_count` ([soapy](plugins/soapy.md)). A write of one is an ordinary `device.write`; layer 2's measurement never
changes device settings.

**The input group.** A parameter of the group `input` says where the signal comes in (receiver, antenna port); the web
UI gives the group its own chip. It carries no tag.

**One spelling per function.** The same function has the same tag, id, label, unit and behaviour on every plugin; the
table fixes them per tag. A plugin without the function has no parameter.

**Maximum input level.** A plugin carries `device.max_input_level` only when the damage level is documented, with the
source cited in the plugin document; without it the server warns on no frame. The sim's is a constant
([sim](plugins/sim.md)).

**S-parameter frames.** A network analyzer sweep is a frame of the stream `s_parameters`: one channel per measured
S-parameter (`s11`, `s21`, `s12`, `s22`, in this order), `unit` `""`, complex linear values; `x` is the sweep axis
(`Hz`, `dBm` for a power sweep, `s` for zero span). `Frame::uncalibrated` is true when no error correction is active. A
device with one average count for every trace uses `trace[1].average_count`.

**Units.** A device with a choice of level units carries `unit.power` (`spectrum.level_unit`): the units it accepts now,
`tag_value` and `label` the symbol the instrument shows. The selected unit is the unit of every level the device
reports: the `unit` of `ref_level`, of a trace frame's channels and y axis; `provenance` carries `unit.power`. Writing
it is a schema change (§7), so clients re-read the unit strings. Differences stay in dB (`display.range`,
`ref_level.offset`, attenuation, ENBW ratio, a dB limit threshold). A device without a unit command has no parameter and
stays in the unit its plugin document states (dBm analyzers, dBFS SDRs); layer 2 reads the unit from the frame, never
assuming dBm.

**Transducers.** A device that holds transducer factors carries per transducer `c`: `correction.transducer[c].state`
(boolean, the factor is applied), `.select` (choice: the factor names the device reports, read at open and refresh,
labels without extension) and `.unit` (read-only text). The factor moves every level, and a field-strength factor
changes the axis and frame unit: a change of the level unit or unit choices is a schema change
(`WriteReport::schema_changed`; `Sink::schema_changed()` in `acquire`). A device without transducers has none of these.

**Position.** A GPS receiver gives five read-only parameters tagged `device.position` (ids below; `position.fix` is a
`choice`, `position.satellites` an `integer`), plus the untagged switch `gps.receiver` (boolean, read_write) and
frequency correction (FSH: read-only `gps.correction`; RSA: its own `gnss.*`, among them the writable
`gnss.freq_correction`). A position change raises no settings sequence; the five travel in every frame's provenance
(§6.2). A fix is valid when the device's validity answer says so, whatever its quality answer names. Without one,
coordinates and satellite count are `std::monostate` and `position.fix` says so; its `tag_value`s are `none` and
`vendor:<id>`.

**Trigger.** A device that can hold its sweep against a trigger condition carries those of these it has; ids, labels,
units and `tag_value`s are fixed here and each device maps its names onto them.

| id | Values |
| --- | --- |
| `trigger.mode` | `auto` (sweeps freely), `normal` (every sweep waits), `single` (one trigger, then stops until armed again); `tag_value` = id (RSA `freeRun` is `auto`, `triggered` is `normal`) |
| `trigger.source` | `free_run`, `video` (level on the detected signal, video or IF power), `external` (input); else `vendor:<name>` (FSH `internal`, RSA `time`) |
| `trigger.level` | the `video` threshold: the level unit like `ref_level` (dBm without a choice; tinySA, RSA), or % of the reference level, 0–100, where the device states it so (FSH `TRIG:LEV:VID`, zero span, [fsh](plugins/fsh.md) §3) |
| `trigger.slope` | `rising`, `falling`; else `vendor:<name>` (RSA `either`) |
| `trigger.position` | the trigger point in the record, % |

A device with a delay instead of a position would carry `trigger.delay` (real, s, label Trigger delay); none does. All
are `shapes_data`. While waiting the device delivers no frames: deaf, it sets `busy_until` (§4.5); responsive, it polls
and returns, or keeps the call alive with progress reports ([fsh](plugins/fsh.md) §2d). The trigger is per acquisition:
all layer-2 traces of a stream come from the same triggered acquisition.

**Device marker results.** A marker result the device computes itself is an **action**, not a layer-2 marker or a polled
value. It places the marker, switches the function on, runs one sweep synchronised to its end, reads the result and puts
marker and function back. The action is `long_running` and `cancellable`; a result without a value is `std::monostate`.
No tags:

| Action | Arguments | Results |
| --- | --- | --- |
| `frequency_counter` | `frequency` (real, Hz): the marker position | `frequency` (real, Hz): the counted frequency |
| `noise_marker` | `frequency` (real, Hz) | `noise` (real, unit `""`): the noise power density in the device's level unit per Hz |
| `ndb_down` | `frequency` (real, Hz); `db` (real, dB): the distance below the marker, negative for an N dB up measurement | `left_frequency`, `right_frequency`, `bandwidth` (real, Hz) |

The FSH carries all three ([fsh](plugins/fsh.md) §4). The web UI runs them from the Markers chip with the active
marker's position as `frequency` and, for `ndb_down`, its `db`.

**Receiver controls of the SDRs.** The soapy plugin's two SDR drivers share these; only `rf.sample_rate` is tagged
(`iq.sample_rate`; `rf.frequency` is `iq.center`). A driver without the function has no parameter. Device calls and
ranges: [soapy](plugins/soapy.md).

| id | Type, unit | Label | shapes_data | Carried by |
| --- | --- | --- | --- | --- |
| `rf.sample_rate` | real, Hz | Sample rate | yes | both: capture rate, derived from the window while `.auto` is on |
| `rf.sample_rate.auto` | boolean | Sample rate auto | no | both: `auto_of` `rf.sample_rate`, default on (soapy.md §3b) |
| `rf.bandwidth` | real, Hz | Bandwidth | yes | both: analogue RX bandwidth, follows the rate while `.auto` is on |
| `rf.bandwidth.auto` | boolean | Bandwidth auto | no | both: `auto_of` `rf.bandwidth` |
| `rf.dc_offset_mode` | boolean | DC offset mode | yes | both (Lime `setDCOffsetMode`); absent on a LibreSDR whose firmware lacks the attributes (soapy.md §7) |
| `status.temperature` | real, °C | Temperature | no | both: the RF chip's, polled |

Writing `rf.sample_rate` or `rf.bandwidth` while its auto is on turns auto off and applies the value. With the rate
fixed, the window must fit the usable band (else coerced) and the stepped sweep does not run (soapy.md §3b step 4). The
LibreSDR also has `status.board_temperature` and supply sensors (soapy.md §4).

**Reference of the instruments.** Shared ids, untagged; choices and calls in the plugin documents. A device without a
choice (or whose reference output is only off) carries none.

| id | Type, unit | Label | shapes_data | Carried by |
| --- | --- | --- | --- | --- |
| `clock.source` | choice | Clock source | FSH, LibreVNA yes; RSA, SDR no | FSH (`internal`, `external`), RSA (`internal`, `external`, `gnss`, `user`), LimeSDR (`listClockSources`), LibreVNA (`internal`, `external`, `auto`) |
| `reference.output` | choice, MHz | Reference output | yes | LibreVNA (`0`, `10`, `100`) |

### Segmented sweep

`rfbench/device/segments.hpp` holds the list both network analyzers share. A write is sorted by start and clamped to the
device's limits; a segment that overlaps the one before it starts where that ends, and one that lies inside it moves above
it with its width, so a copied row becomes the next segment. A list with a stop below its start, more than 32 segments or
10001 points is rejected. The frame's axis lists every point; where two segments meet, the upper one starts 1 Hz higher.

### Scan ranges

`rfbench/device/scan_ranges.hpp` holds the table a measuring receiver scans. A write is sorted by start, clamped to the
device's limits and its RBW rounded to the nearest the receiver has; a range that overlaps the one before it starts where
that ends, and one that lies inside it moves above it with its width. A table with a stop below its start, more ranges than
the device takes or more than 200000 points is rejected. The frame's axis lists every point.

### SCPI instruments

`rfbench/device/scpi_instrument.hpp` holds what plugins of SCPI instruments on the network share: a table of settings that are one
command each (`Setting`), their replies, arguments and parameters, the address `<plugin>:<host>[:<port>][?record=<file>]` and the
discovery of configured addresses. `esr` and `siglent` use it.

## 6. Frames

```cpp
struct Grid { double start = 0; double stop = 0; std::uint32_t count = 0; };   // uniform axis
struct Axis { std::variant<Grid, std::vector<double>> points; std::string unit; };   // unit: SI symbol ("Hz", "s", "m", "dBm")

struct Channel {
  Id id;                                             // "trace[1]", "s21", "rx[2]", "neg_peak"
  std::string unit;                                  // "dBm", "dB", "dBFS", "V", "" for complex S-parameters
  std::variant<std::vector<float>, std::vector<std::complex<float>>> data;   // x.count values (× y->count for 2-D)
};

struct Frame {
  Id stream;
  std::uint64_t sequence = 0;                        // set by the DeviceRunner: 1, 2, ... per stream since open
  std::uint64_t settings_sequence = 0;               // §6.1
  std::chrono::system_clock::time_point time_start;  // start of the sweep or block, host clock
  std::chrono::system_clock::time_point time;        // end of the sweep or block, host clock
  std::optional<std::uint64_t> device_sweep_count;   // the device's own sweep counter when it has one
  Axis x;
  std::optional<Axis> y;                             // 2-D data (DPX, spectrogram): channels hold y.count rows of x.count
  std::vector<Channel> channels;                     // one per Stream::channels entry, same order
  Values provenance;                                 // §6.2
  Values info;                                       // per-frame device readings that are not settings: device time,
                                                     // trigger positions; ids documented by the plugin
  bool complete = true;                              // false: a partial sweep
  std::optional<std::uint32_t> swept;                // a sweep still running: its first points, NaN after them
  bool gap = false;                                  // data was lost in the device or driver before this frame (overflow)
  bool uncalibrated = false;
  bool overload = false;
};
```

- A frame carries everything one sweep or block measured (S11 and S21 of one sweep, coherent SDR channels, several
  traces). A change of the channel set is a schema change. A layer-2 processed frame is the exception: its channels are
  one per non-blank layer-2 trace plus the raw channels no trace sources ([traces](measurement.md#traces)).
- A stream whose frames carry `y` states `y_unit` (conformance checks both), so a client picks the view before the first
  frame: rows in `s` are a history over time, newest first; rows in a level unit are an image over level, row 0 the top.
- **Running sweeps**: a sweep that takes long may be delivered as it grows, about every 100 ms: `swept` points measured,
  NaN after them, `complete` false. The runner gives such a frame the `sequence` its whole sweep will have. It is for the
  screen: holds, averages, calibrations, triggers and recordings take the whole sweep.
- A jump of `sequence` shows frames dropped on the way; `gap` reports data lost before the frame was made.

**Zero span.** `spectrum.span` 0 is the level at the center frequency against time: `x` is `Grid{0, sweep_time, count}`
in `s`, one channel per trace in the level unit, provenance as always (`sweep.span` 0, `sweep_time`). A device without
native zero span offers it from IQ: the level at the center (its LO may sit outside the window, to keep the DC spike
out), filtered to the RBW, the power envelope decimated to the points by the detector. Clients tell it only by the `x`
unit.

### 6.1 Settings sequence

A plugin counter, 1 after `open`, incremented whenever a `shapes_data` parameter changes (write, mode change, change
detected on the device). `WriteReport::settings_sequence` and `Sink::changed` carry the value after the change; a frame
carries the value current when its sweep started. A client that wrote a setting ignores lower values; the first complete
frame with the new value is the first valid one.

### 6.2 Provenance

`Frame::provenance` holds every `shapes_data` parameter as the device applied it (from the read-back after the last
write is fine, no query per sweep). When the device has `device.position` parameters, their values at sweep start travel
too, `std::monostate` where unknown.

### 6.3 IQ streams

A stream of kind `iq` delivers consecutive blocks of `std::complex<float>`. Channel unit `""` is full scale 1.0, `V` is
volts at 50 Ω (RSA). `x` is a `Grid` in `s` from the start of the stream. Center and sample rate are `shapes_data`
parameters tagged `iq.center` and `iq.sample_rate`, present in the provenance. A settings sequence change restarts the
stream (`x` from 0). Clients receive IQ only when they ask (`device.watch`).

For every `iq` stream `S` with both tags the server adds the trace stream `S.spectrum` (`source` `S`, same channels) to
the schema it gives clients ([spectrum from IQ](measurement.md#spectrum-from-iq)). A plugin declares no such stream; the
relay drops the other server's.

### 6.4 Readings

A stream of kind `reading` is a level meter: every frame holds one value per channel, and `x` is a `Grid` of one point,
the time in `s` since `open`. A receiver delivers it at `receiver.frequency` while it does not scan, at most every 100 ms;
that frequency and the bandwidth travel in the provenance. Layer 2 leaves it alone.

## 7. Schema changes

`schema()` does no device I/O: it is built from what `open`, `read` and `write` learned. A write that changes the schema
queries what the new one needs before it returns.

Any change of the schema (mode, instance count, channel set, a range or choice list) sets `WriteReport::schema_changed`,
or makes `acquire` call `sink.schema_changed()`. The runner then calls `schema()` and `read({})` and reports both whole.

## 8. DeviceRunner

`DeviceRunner` owns one open `Device` and its thread. It is the only way the server calls a device.

```cpp
using OperationId = std::uint64_t;

class RunnerEvents {      // called on the runner thread, except unresponsive (watchdog thread); must not block.
                          // Log messages go through Host::log, which the server implements.
public:
  virtual ~RunnerEvents() = default;
  virtual void schema(Schema schema, Values values, std::uint64_t settings_sequence) = 0;   // after open and every schema change
  virtual void values(Values values, std::uint64_t settings_sequence) = 0;   // from Sink::changed and write side effects
  virtual void frame(std::shared_ptr<Frame const> frame) = 0;
  virtual void acquire_started() {}      // an acquire call has begun; the owner times its frames against it
  virtual void busy(std::optional<std::chrono::steady_clock::time_point> until, std::string note) = 0;  // nullopt: not busy
  virtual void unresponsive(std::optional<std::chrono::steady_clock::time_point> since) = 0;  // nullopt: the call returned
  virtual void progress(OperationId operation, double fraction, std::string note) = 0;   // operation 0: sweep progress
  virtual void closed(std::optional<Error> reason) = 0;                // last event; nullopt: closed on request
};

// clock.hpp, injectable for tests: Clock { now() }, SteadyClock, and the thread-safe ManualClock
// (starts at time_point{}, advance(std::chrono::nanoseconds)).

struct WatchdogTiming {              // tests lower both
  std::chrono::milliseconds heartbeat_span{30'000};
  std::chrono::milliseconds unresponsive_after{10'000};
};

class DeviceRunner {
public:
  DeviceRunner(std::shared_ptr<PluginLibrary> library,   // may be null: devices compiled into the caller (tests)
               std::unique_ptr<Device> device, std::unique_ptr<Host> host, RunnerEvents &events, Clock const &clock,
               WatchdogTiming const &watchdog = {});
  ~DeviceRunner();        // close()

  void read(std::vector<Id> ids, std::move_only_function<void(Result<Values>)> done);
  void write(Values changes, std::move_only_function<void(Result<WriteReport>)> done);
  OperationId run(Id action, Values arguments, std::move_only_function<void(Result<Values>)> done);
  void cancel(OperationId operation);
  void watch();           // watch count +1; acquire runs while the count is > 0 (§4.5)
  void unwatch();
  void close();           // blocks until the runner thread has ended; may be called again after it returned, not concurrently
};
```

Rules:

- Calls return at once. `done` callbacks and `RunnerEvents` run on the runner thread without any runner lock; they must
  not block, and may call `DeviceRunner` methods, which only enqueue. No method calls them on the caller's thread.
  `close()` and the destructor must not be called on the runner thread.
- On start the runner calls `schema()` and `read({})` and emits `schema(...)`; a failure emits `closed(error)`.
- `watch()` from 0 to 1 queues a `read({})` (emitted with `values(...)`), then starts `acquire`. `unwatch()` to 0
  requests `StopReason::idle`; when the count reaches 0 after `acquire` returned on `pause`, `acquire` is called once
  more with `idle` before the runner goes idle.
- `stop_requested()` returns the first that holds: `close`, `cancel` (the running action), `idle` (count 0, in
  `acquire`), `pause` (command queued or `schema_changed()` called, in `acquire`), else `none`.
- Commands run in arrival order. A command arriving during `acquire` pauses it; after all queued commands it is called
  again if the watch count is positive.
- `cancel(op)` makes the running action's `stop_requested()` return `cancel`; a queued one gets `done` with
  `Error{Code::cancelled}` from the runner thread; otherwise nothing happens.
- After a successful `write`: `schema(...)` if `report.schema_changed`, then
  `values(report.changed, report.settings_sequence)`, then `done`. Changed values the schema has no
  parameter for (those of the mode the write left) are dropped. After a `write` error other than `disconnected` the
  device may have taken part of it (a mode switch included): unless closing, `schema()` and `read({})`, emit
  `schema(...)`, then `done`.
- `read` results go to `done` only; `values` events come from writes, `Sink::changed` and the reads above.
- The runner keeps the last settings sequence seen (starting at 1) and emits it with values that have none. It sets
  `Frame::sequence` before `frame(...)` and emits `acquire_started()` before each `acquire`.
- `busy` is exactly what the plugin reported, on every `busy_until` and `not_busy`; the runner infers nothing.
- **Unresponsive.** A watchdog thread checks the running call. Call start and each `report`, `busy_until`, `not_busy`,
  `frame`, `changed` or `schema_changed` (not `stop_requested()`) is a heartbeat that moves the expected end to the
  later of now + 30 s and the last `busy_until` since the last `not_busy` (across calls). Only the watchdog emits
  `unresponsive`: `since` (the expected end) once when the call passes it by 10 s, and `nullopt` at its first pass after
  the call returned or sent a heartbeat. A `busy_until(time_point::max())` call is never reported. Threads are never
  killed. Both spans are `WatchdogTiming`.
- `acquire` returning without a stop is called again after 1 s, or at once after a write or action (which may have
  started the device). `disconnected` closes the device and emits `closed(error)`; another error is logged with
  `Host::log` (not after `close()`) and retried after 1 s, doubling to 10 s while errors repeat.
- After `closed(error)`, commands stay queued until `close()` cancels them.
- `close()` requests `StopReason::close`, cancels queued commands with `Error{Code::cancelled}`, waits for the running
  call, destroys the `Device`, emits `closed(nullopt)` unless `closed(error)` was emitted, and ends the thread.
- **Timed waits** wait at most 10 ms of real time per pass, then compare `clock.now()` with their deadline; tests
  advance a `ManualClock` and wait for the expected event with a real limit of 5 s.

## 9. Plugin modules

Plugins are shared libraries (`rfbench_plugin_<name>.so`) loaded into the server process. They are built in this tree,
or with the same toolchain family as the server.

```cpp
inline constexpr std::uint32_t abi_version = 4;

struct PluginRecord {                 // returned by rfbench_plugin_entry(); fields only appended, abi_version first
  std::uint32_t abi_version;          // rfbench::device::abi_version
  std::uint32_t glibcxx_release;      // _GLIBCXX_RELEASE
  std::uint32_t glibcxx_cxx11_abi;    // _GLIBCXX_USE_CXX11_ABI
  std::uint32_t glibcxx_debug;        // 1 when _GLIBCXX_DEBUG is defined
  std::uint64_t cplusplus;            // __cplusplus
  Driver *(*create)();                // new driver; the server owns it
  void (*destroy)(Driver *);          // deletes a driver made by create
};

// in one source file of the plugin:
RFBENCH_PLUGIN(TinySaDriver)  // defines extern "C" __attribute__((visibility("default"))) PluginRecord const *rfbench_plugin_entry()
```

| Check by `PluginLibrary::load(path)` | Rule |
| --- | --- |
| `abi_version` | equal to the server's; incremented on any change to the types of this document |
| `glibcxx_release` | plugin ≤ server |
| `glibcxx_cxx11_abi`, `glibcxx_debug`, `cplusplus` | equal |

- With MSVC, `glibcxx_release` holds `_MSVC_STL_VERSION` and `glibcxx_debug` `_ITERATOR_DEBUG_LEVEL`.
- `Result<std::shared_ptr<PluginLibrary>> PluginLibrary::load(path)` uses `dlopen(RTLD_NOW | RTLD_LOCAL)`; a refusal is
  `Code::unsupported` naming the field and both values. Modules are never unloaded. `adopt(std::unique_ptr<Driver>)`
  wraps a driver compiled into the caller.
- `Driver &driver()` is created once and destroyed with the library object. Every `DeviceRunner` holds the
  `shared_ptr<PluginLibrary>`, so the code outlives every object it made.

## 10. Host and discovery

```cpp
class Host {                          // given to Driver::open; owned by the DeviceRunner; outlives the Device
public:
  virtual ~Host() = default;
  virtual void log(Level level, std::string message) = 0;
  [[nodiscard]] virtual Level log_level() const { return Level::debug; }   // the lowest level the host keeps
  virtual std::filesystem::path data_directory() const = 0;   // per plugin, writable; recordings without a path go here
};

struct DiscoveryContext {
  std::vector<transport::UsbSerialPort> serial_ports;   // list_usb_serial_ports(), taken once per discovery
  std::vector<transport::UsbDevice> usb;                // list_usb_devices()
  std::vector<std::string> configured;          // addresses given to the server (`rfb serve --address`)
  std::vector<std::string> open;                // addresses already open: do not touch them, report them in_use
  std::chrono::steady_clock::time_point deadline;   // discover returns by then with what it has
};

struct Found {
  std::string address; std::string label; std::string serial; bool in_use = false;
  std::string role = {}; // "calibration_module" for a module a VNA is calibrated with, "" otherwise
};
```

- The server creates the `Host` before `Driver::open` and hands it to the `DeviceRunner`. `open`'s `Progress` reports to
  the client that asked; `busy_until` there means "opening takes until then".
- `data_directory()` is `$XDG_DATA_HOME/rfbench/<plugin>` (default `~/.local/share/rfbench/<plugin>`; Windows:
  `XDG_DATA_HOME` when set, else `%LOCALAPPDATA%\rfbench\<plugin>`), created on first use.
- `log_level()` is the level `rfb --log-level` chose; a plugin may skip building messages below it. At `trace` it wraps
  its stream with `transport::traced` ([plugin guide](plugin_guide.md#transport)).
- `discover` never opens a port or address that does not match its rules, nor one in `open`. A configured address
  belongs to the plugin whose name is its prefix; that plugin checks it as its document says (identity query, or
  identity read without opening, like the tinySA's sysfs) and lists it when the check passes.

## 11. Serialization

`rfbench/device/json.hpp` (nlohmann_json is a PUBLIC dependency) is the one codec, encoding the types as
[the protocol](protocol.md#json-encoding-of-model-types) describes.

```cpp
nlohmann::json to_json(Value const &value);
Result<Value> value_from_json(nlohmann::json const &json, Type type);
Result<Value> value_from_json(nlohmann::json const &json);           // no schema type: number with fraction -> double
nlohmann::json to_json(Values const &values);                        // {id: value}
Result<Values> values_from_json(nlohmann::json const &json);         // {id: value}, without a schema type
Result<Values> values_from_json(nlohmann::json const &json, std::vector<Parameter> const &parameters);
nlohmann::json to_json(Schema const &schema);
Result<Schema> schema_from_json(nlohmann::json const &json);
nlohmann::json to_json(Error const &error);
std::string encode_frame(Frame const &frame, std::string_view device,            // binary message of the protocol
                         nlohmann::json const &extra = nullptr);                 // extra: added header fields
Result<std::pair<std::string, Frame>> decode_frame(std::string_view bytes);      // device id and frame
std::string_view enum_name(Code code);                                          // the Code's name in the protocol
std::optional<Code> code_from_name(std::string_view name);
std::string_view outcome_name(Outcome outcome);
bool nested_too_deep(std::string_view text);
std::string format_iso_utc(std::chrono::system_clock::time_point const &time);   // ISO 8601 UTC with microseconds
Result<std::chrono::system_clock::time_point> parse_iso_utc(std::string_view text);
```
