# Device model and plugin interface

This is the contract between a device plugin and the rest of RFBench. A plugin describes its device as a **schema** of
parameters, actions and streams, answers **read** and **write** of parameter values, runs **actions**, and delivers
**frames** of measured data. The core knows nothing about what a parameter means; semantic **tags** let layer 2 find the
parameters it needs ([architecture](architecture.md)).

All types live in namespace `rfbench::device`, in the library `rfbench_device` (`sdk/device/`, headers in
`sdk/device/src/include/rfbench/device/`: `device.hpp` for §1–§7 and §10, `plugin.hpp` for §9, `clock.hpp` and `runner.hpp` for
§8, `json.hpp` for §11, `helpers.hpp` for the helpers of [the plugin guide](plugin_guide.md#shared-helpers)). `rfbench_device` is a static library built position independent with hidden
visibility, linked into the server and into every plugin module. It depends on `rfbench_transport` (USB enumeration for
discovery).

## 1. Identifiers and addresses

An `Id` is a `std::string`: lowercase ASCII letters, digits, `_`, `.` as the separator of levels and `[n]` for an instance
index (n ≥ 1). Examples: `sweep.start`, `rbw.auto`, `trace[2].mode`, `marker[1].frequency`, `generator.level`.

- An id names the same function for the life of a plugin version.
- Instances are spelled out: a device with 4 traces has `trace[1].mode` … `trace[4].mode`. A count that changes at run time
  changes the schema (§7).

An address is `<plugin>:<locator>[?<key>=<value>[&...]]`, e.g. `tinysa:/dev/ttyACM1?record=/tmp/s.jsonl`,
`sim:analyzer?speed=1000&seed=1`. `Driver::open` receives the whole address. `parse_address(std::string_view)` returns
`Result<Address>` with `plugin`, `locator` and `options` (`std::map<std::string, std::string>`). The characters `?`, `&`, `=`
and `%` inside a locator or a value are percent-encoded (`%3F`, `%26`, `%3D`, `%25`) so that an address can carry another
address (the relay); `parse_address` decodes them.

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

- `std::monostate` means "no value": a value the device does not report now (e.g. a battery level on mains, or a setting the device has no value for until written).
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
  bool shapes_data = false;          // a change alters measured data: frames carry it as provenance (§6)
  std::string tag;                   // semantic tag (§5), "" when none
  std::string group;                 // id of the Group it is shown in, "" = top level
  std::string auto_of;               // for a boolean "auto" switch: the id of the value it automates (rbw.auto -> rbw)
  bool log_scale = false;            // UI hint for sliders and axes
  std::optional<AppliesWhen> applies_when; // in force only while another parameter holds one of these values
  bool advanced = false;             // an expert setting: a UI shows it apart, under "More"
  std::optional<Value> default_value;  // advanced only: what it holds while nothing is set up, when known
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

enum class StreamKind { trace, iq };   // trace: one frame per sweep; iq: consecutive blocks of samples (§6.3)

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

- The schema describes the device **in its current state**: a parameter the current mode does not have is absent, and
  ranges and choices that depend on other settings (bandwidths per sample rate, attenuation with the preamp on) are the
  current ones. A device with modes has a `choice` parameter tagged `device.mode`.
- Every function of the device belongs in the schema eventually: settings, actions, the device's own markers and
  measurements, status values. Coverage is tracked in the plugin's document (`doc/plugins/<plugin>.md`).
- Ranges and allowed values are the device's, read from the device where it reports them. A range with gaps (SDR sample
  rates 0.225–0.3 MHz and 0.9–3.2 MHz) is several `Range`s.
- A complex setting (an SDR's DC offset) is two `real` parameters `<id>.re` and `<id>.im`.
- A parameter the current mode has, but which has an effect only with some value of another one (FM deviation with the
  FM waveform), stays in the schema and names that value in `applies_when`. A UI hides it otherwise, and hides it too
  when the parameter it names is out of force. It can still be read and written.
- A plugin marks what a user rarely needs as `advanced`: DC offset and IQ balance, FFT window, corrections and offsets,
  the gain of one element where an overall gain exists. Where it knows the value such a setting holds while nothing is set
  up, it names it in `default_value`, so that a UI can say which expert settings were changed. No section of a device is
  made of advanced settings only.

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

`wait_until_released` returns once the sessions the driver closed have ended, or false after `timeout`. A driver overrides
it when a session still ends after the `Device` is destroyed or after `open` failed (a disconnect on a thread of its own):
a [plugin host](server.md#process-host) calls it before it answers or ends.

**Open reads, close ends the session.** Opening a device reads its current configuration and changes nothing, so that
someone using the device (its front panel, another program before) is not disturbed. Closing ends the
session — the connection, the stream, the library handle — and changes nothing either; each plugin's document says what
close leaves behind. An operation sends what it needs when it runs (a sweep mode for acquisition, a data format for a
trace read), not open; where an operation changed a state the device cannot report back (an FSH `INIT:CONT`), the end
of a continuous watch puts the device back to its normal state (fsh.md §2d: a single measurement leaves the instrument
in the state its measurement needed).

### 4.1 Threading and exceptions

- `DeviceRunner` (§8) calls every `Device` method from **one thread per open device**. A plugin needs no locks unless it
  starts threads of its own (an SDR's transmit thread), and then it synchronizes them itself.
- `Progress` and `Sink` are called only from inside a `Device` method, on that thread. `Host::log` may be called from any
  thread of the plugin.
- `DeviceRunner` wraps every call in `try`/`catch (...)` and turns an exception into `Error{Code::device_error}`. Plugins
  still return errors instead of throwing.
- In every `Device` call, `stop_requested()` is checked at least every 50 ms, also while waiting for a deaf device: the
  plugin reads in slices of at most 50 ms (`Stream::read_until` keeps partial input between calls; a `Scpi` session's
  `is_aborted` reads a `Progress *current` that the plugin sets at the start of every `Device` call and clears at its end:
  `current` with a stop reason of `close` or `cancel`; a `pause` or `idle` stop waits for the reply in flight, because
  an aborted query's late reply would answer the next one). On `close` the call returns at once, with
  `Error{Code::cancelled}` when it had not finished.
- `Driver` methods are called from the server's worker threads. `open` calls of one driver run one at a time; `discover`
  may run while an `open` of the same driver runs.
- A plugin may run in a process of its own ([server internals](server.md#process-host)); the rules above hold there too.
  Its code does not know: `stop_requested()` reads what the server pushed to the host, `Host::log` lines written while no
  call runs arrive with the next call, and after the `Device` is destroyed, or an `open` failed, the process lives until
  `Driver::wait_until_released` returns, 30 s at most.


### 4.2 read and write

- `read` returns current values. A plugin reads from the device what the device reports and answers from its own copy only
  for values the device cannot report (it sent them itself).
- `write` applies `changes` **in order**. The plugin may reorder entries when the order given cannot be applied (moving the
  window 1–2 GHz to 3–4 GHz by start first) and reports results in request order anyway.
- A write is not atomic: a rejected entry does not undo the applied ones.
- An entry the device or plugin refuses is `rejected` with a message and carries the value the device holds
  (`std::monostate` when it holds none); the call returns `Error` only when it could not be carried out at all (device gone,
  timeout, I/O error).
- `check_change` (`helpers.hpp`) rejects, against the current schema: `unknown parameter`, `read-only`, a wrong type
  (`a boolean is required`, `an integer is required`, …), `a finite number is required` and `not one of the choices`. An
  `integer` takes an int64 only; a `real` takes an int64 or a finite double.
- After applying, the plugin reads back what the changes can affect and reports it in `changed` with the device's actual
  values; an entry the device rounded is `coerced` (RBW 4 kHz → 3 kHz).
- A write reports in `changed` every value it changed, including the values the device recomputed from the written ones
  (a window write in auto RBW reports the RBW the device picked from the span and the sweep time it set from both).
- A write that would leave `sweep.start` above `sweep.stop` (or `sweep.stop` below `sweep.start`) is `coerced`, not
  `rejected`: the written edge wins, the other edge moves toward it as closely as the smallest span the device accepts in
  its current sweep mode allows, and the window entries are `coerced` with the window the device holds, whatever a
  read-back of an entry's own value would say. The plugin computes the window by applying the entries in request order
  (it may send the device's commands in another order), collapsing at the entry that inverts the window, so a write that
  moves both edges ends on the edge written last; a later edge entry that lands as written ends the collapse, and the
  write is then `applied` as usual; a write that inverts the window without a written edge entry (a
  negative `sweep.span`) is `rejected` — there is no edge to keep. A device that has its own rule
  for this follows its own rule; its plugin document states it.
- Whatever can be set is attempted: there are no limits beyond the device's own. The plugin rejects only values the device
  would silently misinterpret, with the reason.
- A number outside the parameter's range is `coerced` to the nearest limit, as the analyzers' front panels do, and the
  result carries the value applied. `rejected` stays for a wrong type, an unknown choice, a non-finite number, a parameter
  not writable in the current mode, and the rules that already reject by design (a negative span, `set generator.level
  first`). A device that answers a number outside its range with an error of its own keeps that answer, and its plugin
  document states it (fsh.md §2c).
- If a sweep started by an earlier `acquire` is still pending and the write changes a `shapes_data` parameter, `write` aborts
  that sweep (or, on a device that cannot abort, waits for its end with `busy_until`) before applying.

### 4.3 Changes made outside RFBench

The device's front panel or another program can change settings. The runner calls `read({})` when the first client starts
watching, and after every `write` the plugin reads back what the write can affect. While watched, `acquire` reports what
the device changes by itself with `Sink::changed`: values that come with every sweep (device markers, native measurement
results, a sweep header that differs from the plugin's copy) and status values it polls at a rate it chooses (battery,
power meter reading, GNSS fix). A change of a `shapes_data` parameter increments the settings sequence; a change of the
schema (a mode switched on the front panel) calls `schema_changed()`. What the device does not report stays unseen until the
next read; the web UI offers a "Refresh" button that reads all values.

### 4.4 run

A short action returns when done. A `long_running` action calls `progress.report`; a `cancellable` one checks
`progress.stop_requested()` and returns `Error{Code::cancelled}` when it is `cancel` or `close`. Queued commands do not
interrupt a running action; only `acquire` is paused for them.

### 4.5 acquire

- Called by the runner while at least one client watches the device. It collects what the device measures and delivers
  frames and changed values until `stop_requested()` is not `none`, then returns. It does not return after every frame.
- `acquire` collects what the device measures **in its current run state** and never changes it. Run, stop, single sweep
  and triggers are ordinary parameters and actions (tag `spectrum.continuous`, action `spectrum.single_sweep`): a single sweep
  action arms the device and returns, and `acquire` delivers the frame. A device that is stopped, or that waits for a trigger while it stays responsive,
  delivers no frames: its `acquire` polls the status values that are due (reporting changes with `changed`) and returns; the
  runner calls it again after 1 s.
- The device measures at its own pace; a sweep of minutes is normal. While the device cannot accept commands (tinySA during
  `scan`), the plugin calls `busy_until` with the expected end and may call it again to extend it; `not_busy` clears it. A plugin
  that called `busy_until` calls `not_busy` as soon as the device accepts commands again (the scan output arrived, the mode
  switch finished), unless it calls `busy_until` for the next deaf period right away. A call may return with busy still set
  only while the device is still deaf (a pending sweep). A
  device waiting deaf for a trigger calls `busy_until(time_point::max(), "waiting for trigger")`. A device that stays
  responsive during a long sweep does not call `busy_until`; it reports sweep progress with `report`.
- `StopReason::pause` (a command is queued): the plugin returns as soon as the device protocol allows **without aborting**
  the sweep or stream in progress. It remembers a sweep as pending, and the next `acquire` collects it; a hardware stream (SDR)
  keeps running, and samples lost meanwhile set `gap` on the next frame. On a deaf device it returns at once, the device
  stays busy, and the next call waits for the end.
- `StopReason::idle` (nobody watches any more): the plugin stops what it started for acquisition (hardware streams), lets a
  deaf sweep finish as on `pause`, and returns.
- `StopReason::close`: the plugin returns at once, abandoning any read in progress.
- `acquire` never aborts a sweep; `write` does (§4.2).
- Data that a vendor library delivers on its own threads is queued by the plugin and delivered from `acquire`.
- A `schema_changed()` inside `acquire` makes the runner request a pause; after `acquire` returns the runner calls `schema()`
  and `read({})`.

### 4.6 Errors and lost devices

- `disconnected`: the device is gone (USB unplugged, TCP closed); the runner closes the device.
- `timeout`: the device did not answer within the plugin's own I/O timeout.
- `Error to_device_error(transport::Error const &)` maps transport errors: `timeout` → `timeout`, `disconnected` → `disconnected`, `in_use` → `busy`, `aborted` →
  `cancelled`, `device` → `device_error`, `failed` → `io_error`.

## 5. Semantic tags

A tag says what a parameter **is**, in its unit, so that layer 2 can find it on any device. A tag is an annotation only: no
validation, no coupling. Untagged parameters are fully usable in the device panel.

| Tag | Type | Meaning |
| --- | --- | --- |
| `spectrum.start`, `spectrum.stop`, `spectrum.center`, `spectrum.span` | real, Hz | sweep window of any frequency sweep: a spectrum analyzer's and a network analyzer's |
| `spectrum.points` | integer | points per trace |
| `spectrum.rbw`, `spectrum.vbw` | real, Hz | resolution and video bandwidth (the resolved number, never "auto") |
| `spectrum.enbw_ratio` | real | equivalent noise bandwidth ÷ RBW of the RBW filter |
| `spectrum.detector` | choice | detector of a channel's trace; options carry `tag_value` (below); a device with several detector traces carries one per channel (Device traces below) |
| `spectrum.trace_mode` | choice | device trace mode: `tag_value` `clear_write`, `max_hold`, `min_hold`, `average`, `view` |
| `spectrum.average_count` | integer | sweeps averaged by the device |
| `spectrum.trace_enabled` | boolean | the device's trace n switch: whether channel `trace[n]` is delivered (Device traces below) |
| `spectrum.sweep_time` | real, s | sweep time |
| `spectrum.level_unit` | choice | the unit of the level axis; `tag_value`s are the unit symbols the device shows (`dBm`, `dBµV`, …) |
| `spectrum.ref_level` | real, the level unit | reference level, in the unit of the device's `spectrum.level_unit` parameter (without one, the unit its plugin document states) |
| `spectrum.display_range` | real, dB | the level span of the display, from the reference level down |
| `spectrum.attenuation` | real, dB | input attenuation |
| `spectrum.preamp` | boolean | preamplifier or LNA |
| `spectrum.continuous` | boolean | the device sweeps continuously; false: it sweeps only when armed |
| `spectrum.single_sweep` | action | arm one sweep; its frame comes from `acquire` |
| `spectrum.trigger` | choice, real | the sweep trigger: mode, source, level, slope and position (Trigger below) |
| `correction.transducer` | boolean, choice, text | transducer factor correction: `correction.transducer[c].state`, `.select` and `.unit` (Transducers below) |
| `device.position` | real, choice, integer | the position a GPS receiver reports: latitude, longitude, altitude, fix and satellites (Position below) |
| `device.fault` | boolean, text, read-only | a fault the device reports: the flag is set, or the text says why; the web UI shows it on the device card and sums a status section up as `ok` without one. Ids: `status.` followed by `pll_unlocked`, `level_error`, `adc_overload`, `adc_overrange`, `receiver_fault`, `over_temperature`, `battery_over_temperature`, `battery_error`, `ref_osc_unlock`, `low_supply`, `data_lost` |
| `device.max_input_level` | real, dBm | the device's maximum safe input level — the damage level of its data sheet, read-only; layer 2 warns when a frame's level nears it ([measurement](measurement.md#input-warning)) |
| `device.mode` | choice | the device's mode; a change changes the schema. Option ids: `analyzer` (spectrum analyzer), `network_analyzer` (VNA), `generator`, `iq`, `other` |
| `generator.frequency`, `generator.level`, `generator.output` | real Hz, real dBm, boolean | signal generator; in a network analyzer mode `generator.level` is the stimulus level of the sweep (no `generator.output`: the stimulus is on while the sweep runs) |
| `iq.center`, `iq.sample_rate` | real, Hz | the center frequency and the sample rate of the `iq` streams; a device with an `iq` stream carries both and every block has their values in its provenance; layer 2 computes the [spectrum](measurement.md#spectrum-from-iq) from them |
| `vna.if_bandwidth` | real, Hz | IF bandwidth of a network analyzer sweep |
| `vna.parameters` | choice | the S-parameters a sweep measures, which also decide which ports transmit; `tag_value` the channel ids joined by `,` (`s11,s21`, `s11,s21,s12,s22`) |
| `vna.calibration` | text | the active error correction of a network analyzer (the type the device or its software names), `None` without |
| `ecal.port_standard` | choice | the standard an electronic calibration module switches to port `n`: ids `none`, `open`, `short`, `load`, `through<m>` (to its port `m`, which switches too) |
| `ecal.stable` | boolean | the module's temperature is stable, so its stored coefficients are valid |
| `ecal.coefficient_set` | choice | the set of stored coefficients the coefficient tables are read from |
| `ecal.coefficients` | table | the stored S-parameters of one standard of the chosen set: columns `frequency` (Hz) and the real and imaginary parts `s11_re`, `s11_im`, for a through also `s21_…`, `s12_…`, `s22_…` |

Detector `tag_value`s describe **what the trace data contains**, not the vendor's name: `peak`, `neg_peak`, `sample`, `rms`,
`average_voltage`, `normal` (alternating max/min, Rosenfell), `auto_peak` (positive and negative peak delivered as two
channels of one frame). The R&S FSH "Auto Peak"
trace holds positive peaks only, so it maps to `peak`. An option without an equivalent has `tag_value` `vendor:<name>`, as
has any `spectrum.trace_mode` option outside the list. New tags are added as they are needed. An SDR's gain, antenna and bandwidth carry no tag: no layer-2 function reads them.

**Device traces.** A device that delivers several detector traces — the RSA's `trace[2]`/`trace[3]` (rsa.md §4), the
sim's `trace[2]` (sim.md) — carries, per channel `trace[n]` (n ≥ 2), the switch `trace[n].enabled` tagged
`spectrum.trace_enabled` (a change of it changes the channel set and is a schema change, §7) and, where the device has
a detector per trace, `trace[n].detector` tagged `spectrum.detector`; channel `trace[1]` is always delivered and has
no switch, and its detector is the parameter `detector` tagged `spectrum.detector`. Layer 2's Traces tab shows these
beside its own traces as the device's (webui.md#layer-2) — every channel `trace[n]` of a stream, with or without a
parameter of its own; a setting that several traces share and the device holds once is shown on the others as a
read-only `trace[n].mode`, `trace[n].detector` or `trace[n].average_count` ([soapy](plugins/soapy.md)). A write of one is an ordinary `device.write` — layer 2's
measurement never changes device settings (measurement.md).

**The input group.** A parameter of the group `input` says where the signal comes in — the receiver and its antenna
port — and the web UI gives the group a chip of its own near the front (webui.md). It carries no tag.

**One spelling per function.** The consistency rule: the same function has the same tag, parameter
id, label, unit and behaviour on every plugin. The table fixes, per tag, the id, the label, the unit and `shapes_data` the
parameter carries; the id is the one most plugins use and a tie goes to the tinySA's or the FSH's, the other columns follow
the same rule where the plugins differed. A plugin without the function has no parameter and no row to fill; a tag no
plugin carries yet keeps its definition above only.

| Tag | id | Label | Unit | shapes_data |
| --- | --- | --- | --- | --- |
| `spectrum.start` | `sweep.start` | Start | Hz | yes |
| `spectrum.stop` | `sweep.stop` | Stop | Hz | yes |
| `spectrum.center` | `sweep.center` | Center | Hz | yes |
| `spectrum.span` | `sweep.span` | Span | Hz | yes |
| `spectrum.points` | `sweep.points` | Points | — | yes |
| `spectrum.rbw` | `rbw` | RBW | Hz | yes |
| `spectrum.vbw` | `vbw` | VBW | Hz | yes |
| `spectrum.enbw_ratio` | `enbw_ratio` | ENBW ratio | — | yes |
| `spectrum.detector` | `detector` (channel `trace[1]`), `trace[n].detector` (channel `trace[n]`, n ≥ 2 — Device traces above) | Detector, Trace n detector | — | yes |
| `spectrum.trace_mode` | `trace[1].mode`, `trace[n].mode` (n ≥ 2, a device with a mode per trace: rsa.md, DPX) | Trace mode, Trace n mode | — | yes |
| `spectrum.average_count` | `trace[1].average_count`, `trace[n].average_count` (n ≥ 2, a count per trace, or shared and read-only: soapy.md) | Sweep count | — | yes |
| `spectrum.trace_enabled` | `trace[n].enabled` (n ≥ 2; channel `trace[1]` is always delivered) | Trace n | — | yes |
| `spectrum.sweep_time` | `sweep_time` | Sweep time | s | yes |
| `spectrum.level_unit` | `unit.power` | Unit | — | yes |
| `spectrum.ref_level` | `ref_level` | Reference level | the level unit | yes where it sets the input range (FSH, RSA), no where it is a display value (tinySA, sim, SDRs) |
| `spectrum.display_range` | `display.range` | Display range | dB | no |
| `spectrum.attenuation` | `attenuation` | Attenuation | dB | yes |
| `spectrum.preamp` | `preamp` | Preamp | — | yes |
| `spectrum.continuous` | `continuous` | Continuous | — | no |
| `spectrum.single_sweep` | `single_sweep` (action) | Single sweep | — | — |
| `spectrum.trigger` | `trigger.mode`, `trigger.source`, `trigger.level`, `trigger.slope`, `trigger.position` | Trigger mode, Trigger source, Trigger level, Trigger slope, Trigger position | — (the level unit, or %, for `trigger.level` where the device states its video trigger level as a percentage; % for `trigger.position`) | yes |
| `correction.transducer` | `correction.transducer[c].state`, `.select`, `.unit` | the transducer's name with on, factor, unit | — | yes |
| `device.position` | `position.latitude`, `position.longitude`, `position.altitude`, `position.fix`, `position.satellites` | Latitude, Longitude, Altitude, Fix, Satellites | °, °, m, —, — | no |
| `device.max_input_level` | `max_input_level` | Max input level | dBm | no |
| `device.mode` | `mode` | Mode | — | yes |
| `generator.frequency` | `generator.frequency` | Frequency | Hz | yes |
| `generator.level` | `generator.level` | Level | dBm | yes |
| `generator.output` | `generator.output` | Output | — | yes |
| `iq.center` | `iq.center`, `rf.frequency` (the SDRs: the derived LO) | Center, Center frequency | Hz | yes |
| `iq.sample_rate` | `iq.sample_rate`, `rf.sample_rate` (the SDRs) | Sample rate | Hz | yes |
| `vna.if_bandwidth` | `if_bandwidth` | IF bandwidth | Hz | yes |
| `vna.parameters` | `s_parameters.select` | S-parameters | — | yes |
| `vna.calibration` | `calibration.active` | Calibration | — | yes |
| `ecal.port_standard` | `port[n].standard` | Port n | — | no |
| `ecal.stable` | `temperature.stable` | Temperature stable | — | no |
| `ecal.coefficient_set` | `coefficients.set` | Coefficient set | — | no |
| `ecal.coefficients` | `coefficients.p<n>_open`, `_short`, `_load`; `coefficients.p<n><m>_through` (n < m) | Port n open, …; Through n-m | — | no |

**Maximum input level.** A plugin carries `device.max_input_level` only when its device's damage level is documented
in the repository, the source cited in the plugin's document; a device without a documented value carries no parameter,
and the server warns on no frame of it. The sim carries it as a plugin-side constant ([sim](plugins/sim.md)).

**S-parameter frames.** A network analyzer's sweep is a frame of the stream `s_parameters`: one channel per measured S-parameter, id `s11`, `s21`, `s12`, `s22` (lowercase, in this
order), `unit` `""`, complex linear values; `x` is the sweep's axis (`Hz` for a frequency sweep, `dBm` for a power sweep, `s` for a zero-span sweep). `Frame::uncalibrated` is true when
no error correction is active. The average count of a device that has one count for every trace is `trace[1].average_count`.

**Units.** A device with a choice of level units carries one `choice` parameter `unit.power` tagged `spectrum.level_unit`;
its choices are the units the device accepts in its current state, `tag_value` and `label` the unit symbol as the
instrument shows it. The selected unit is the unit of every level the device reports in it: the `unit` string of the
parameter tagged `spectrum.ref_level`, the `unit` of a trace frame's channel and of its y axis, and `provenance` carries
`unit.power` (a `shapes_data` parameter). A write of `unit.power` is a schema change (`WriteReport::schema_changed`, §7):
the unit strings of the schema follow, so clients re-read them. Differences stay in dB and are untouched:
`spectrum.display_range`, `ref_level.offset`, attenuation, the ENBW ratio; a limit threshold in dB stays dB. A device
without a unit command has no such parameter and stays in the unit its plugin document states (dBm for the analyzers,
dBFS for the SDRs); layer 2 reads the unit from the frame and does not assume dBm.

**Transducers.** A device that holds transducer factors carries, per transducer `c`, the parameters
`correction.transducer[c].state` (boolean: the factor is applied to the measurement), `correction.transducer[c].select`
(choice: the factor the device holds — its choices are the factor names the device reports, read at open and on a
refresh, and the label of a choice carries no extension) and `correction.transducer[c].unit` (read-only text: the unit
of the selected factor). All three carry the tag `correction.transducer` and are `shapes_data`: the factor moves every
level, and with a field-strength factor the unit of the axis and of the frames follows it (Units above). A state or
select change that changes the level unit or the unit choices is a schema change (`WriteReport::schema_changed`, §7;
`Sink::schema_changed()` in `acquire`, §4.3). A device without transducers has none of these parameters.

**Position.** A device with a GPS receiver carries five read-only parameters tagged `device.position`:
`position.latitude` (real, °, label Latitude), `position.longitude` (real, °, label Longitude), `position.altitude`
(real, m, label Altitude), `position.fix` (choice, label Fix) and `position.satellites` (integer, label
Satellites); with them the receiver switch `gps.receiver` (boolean, read_write, label GPS receiver) and the
receiver's frequency correction, both untagged: a read-only `gps.correction` (real, no unit, label Frequency
correction) on the FSH, the plugin's own `gnss.*` parameters on the RSA (the read-write choice
`gnss.freq_correction` among them). A device without a
receiver carries none of them. The five travel in the provenance of every frame (§6.2); none of these is
`shapes_data`: a position change raises no settings sequence. A fix is valid when the device's own validity answer
says so, whatever its quality answer names it. While no fix is valid the coordinates and the
satellite count carry no value (`std::monostate`) and `position.fix` carries the state that says so; the
`tag_value`s of `position.fix` are `none` (no valid position) and `vendor:<id>` for the device's own fix
states until two devices share a scale.

**Trigger.** A device that can hold its sweep against a trigger condition carries the `spectrum.trigger`
parameters it has; the set, the ids, the labels, the units and the `tag_value`s are fixed once here and each
device maps its own names onto them (the consistency rule above). A device without one of the functions
carries no parameter for it.

- `trigger.mode` — how the device runs its sweeps against the trigger: `auto` sweeps freely, `normal` holds
  every sweep until its trigger condition, `single` waits for one trigger condition and then stops until it
  is armed again. The `tag_value`s are the ids; a device that names the modes differently maps onto them
  (the RSA's `freeRun` is `auto`, its `triggered` is `normal`).
- `trigger.source` — what the trigger waits for: `free_run` (no trigger, the sweeps start on their own),
  `video` (a level trigger on the detected signal — the video or the IF power), `external` (a trigger
  input). An option without an equivalent carries the `tag_value` `vendor:<name>` (the FSH's `internal`,
  the RSA's `time`).
- `trigger.level` — the threshold of the `video` trigger, in the unit the device's trigger takes: the device's level
  unit like `spectrum.ref_level` (dBm where the device has no unit choice) where the threshold is an absolute level
  (tinySA, RSA), and a percentage of the reference level, 0–100, where the device states it as one (the R&S FSH's
  `TRIG:LEV:VID`, K40: the video trigger runs in zero span; fsh.md §3).
- `trigger.slope` — the edge of the trigger signal a sweep starts on: `rising`, `falling`; without an
  equivalent, `vendor:<name>` (the RSA's `either`).
- `trigger.position` — where in the acquired record the trigger point sits, in %; only a device that has
  one carries it. A device whose trigger offers a delay instead of a position carries `trigger.delay`
  (real, s, label Trigger delay); no supported device offers one, so no plugin fills a row for it and the
  spelling table gains its entry only when one does.

All trigger parameters are `shapes_data`: they decide whether and when `acquire` delivers frames. A device
waiting for a trigger delivers no frames and reports the wait as §4.5 says — `busy_until(time_point::max(),
"waiting for trigger")` while it waits deaf; a device that stays responsive during the wait follows §4.5's
poll-and-return rule, or — as the FSH documents in fsh.md §2d — keeps its call alive with progress reports.

The trigger is per acquisition, not per trace: every layer-2 trace of a stream (measurement.md#traces) comes from the
same triggered acquisition, as on the R&S and Keysight instruments where the trigger belongs to the measurement
channel.

**Device marker results.** A device that computes a marker result of its own — a frequency counter, a noise
marker, N dB down — offers it as an **action**, not as a layer-2 marker and not as a polled value: the action places
the marker, switches the function on, runs one sweep synchronised to its end (the manuals' condition for a valid
result), reads the result and puts the marker and the function back as it found them; open and close change nothing,
and the device's markers are switched on by a user write or by that action only. The action is `long_running` and
`cancellable`; a result the device reports no value for carries `std::monostate`. The ids, the arguments and the
results are fixed once here and carry no tag — no layer-2 consumer keys on them yet, and a tag comes when the UI
offers them (the consistency rule above):

| Action | Arguments | Results |
| --- | --- | --- |
| `frequency_counter` | `frequency` (real, Hz): the marker position | `frequency` (real, Hz): the counted frequency |
| `noise_marker` | `frequency` (real, Hz) | `noise` (real, unit `""`): the noise power density in the device's level unit per Hz |
| `ndb_down` | `frequency` (real, Hz); `db` (real, dB): the distance below the marker, negative for an N dB up measurement | `left_frequency`, `right_frequency`, `bandwidth` (real, Hz) |

The R&S FSH carries the three (fsh.md §4); a device without one of the functions carries no action for it. All three
take arguments, and the web UI runs them from the Markers chip (webui.md#screens) with the active marker's position as
`frequency` and, for `ndb_down`, its `db`; the API and the tests run them too.

**Receiver controls of the SDRs.** The two SDR drivers of the soapy plugin carry these functions on both units
where the function is the same; the ids, labels and units are fixed once here (the consistency rule above) and are
untagged — no layer-2 consumer needs them yet — except `rf.sample_rate`, tagged `iq.sample_rate` (the SDRs also tag
their `rf.frequency` `iq.center`). A function one driver does not carry has no
parameter on that device; the per-device rows, ranges and the device calls behind them are in
[doc/plugins/soapy.md](plugins/soapy.md).

| id | Type, unit | Label | shapes_data | Carried by |
| --- | --- | --- | --- | --- |
| `rf.sample_rate` | real, Hz | Sample rate | yes | both — the capture rate: derived from the window while `rf.sample_rate.auto` is on, the fixed rate when it is off |
| `rf.sample_rate.auto` | boolean | Sample rate auto | no | both — `auto_of` `rf.sample_rate`; on (the default): the derivation picks the rate (§3b of soapy.md) |
| `rf.bandwidth` | real, Hz | Bandwidth | yes | both — the analogue RX bandwidth: it follows the rate while `rf.bandwidth.auto` is on, the fixed value when it is off |
| `rf.bandwidth.auto` | boolean | Bandwidth auto | no | both — `auto_of` `rf.bandwidth` |
| `rf.dc_offset_mode` | boolean | DC offset mode | yes | both — automatic DC offset correction of the RX path (Lime: `setDCOffsetMode`; the LibreSDR would use its libiio DC tracking attributes, one switch for both, but the firmware does not carry them, so the row is absent on it — soapy.md §7) |
| `status.temperature` | real, °C | Temperature | no | both — the RF chip's temperature (the LMS7002M / the AD9361), a status value §4.3 polls |

The rules of the two pairs: a write of `rf.sample_rate` or `rf.bandwidth` while its auto is on turns the auto off and
applies the value (the front panel's manual override); with the rate fixed, the window must fit the capture's usable
band and is coerced when it does not, and the stepped sweep does not run (soapy.md §3b step 4). `rf.sample_rate` and
`rf.bandwidth` keep their `shapes_data`: the frames carry the rate and bandwidth they ran under. The LibreSDR adds
device-specific status values the Lime does not carry — `status.board_temperature` (its XADC) and its supply sensors
(`status.xadc_voltage0`…`status.xadc_voltage8`, `status.adm1177_current0`, `status.adm1177_voltage0`,
`status.ad9361_phy_voltage2`); they are defined in soapy.md §4, not here, because no second device shares the
function.

**Reference of the instruments.** The frequency-reference choice is the shared id `clock.source`, fixed once here
(the consistency rule above) and untagged, like the receiver-control rows. The per-device choices, labels and the calls
behind them are in the plugin documents; the LibreVNA's 10 MHz reference output is `reference.output`.

| id | Type, unit | Label | shapes_data | Carried by |
| --- | --- | --- | --- | --- |
| `clock.source` | choice | Clock source | FSH and LibreVNA yes, RSA and SDR no | FSH (`internal`, `external` — fsh.md §4), RSA (`internal`, `external`, `gnss`, `user` — rsa.md §4), SDR (the device's `listClockSources`: `internal`, `external`; Lime only — soapy.md §4), LibreVNA (`internal`, `external`, `auto` — librevna.md §4); a device whose reference offers no choice carries none |
| `reference.output` | choice, MHz | Reference output | yes | LibreVNA (`0`, `10`, `100` — librevna.md §4); a device whose reference output is off only, or none, carries none |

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
  bool gap = false;                                  // data was lost in the device or driver before this frame (overflow)
  bool uncalibrated = false;
  bool overload = false;
};
```

- A frame carries everything one sweep or one block measured: S11 and S21 of one VNA sweep, two coherent SDR channels, a
  peak and a negative peak trace, the traces of a device that measures several at once. A change of the channel set (an SDR
  channel enabled) is a schema change. A layer-2 processed frame is the exception: its channels are one per non-blank
  layer-2 trace plus the raw channels no non-blank trace sources ([measurement.md#traces](measurement.md#traces)), not one per
  `Stream::channels` entry.
- A stream whose frames carry `y` states `y_unit`, the unit of that axis (the conformance suite holds the two together), so
  a client picks the way to show a stream before its first frame: rows in `s` are a history over time, newest first;
  rows in a level unit are an image over the level, row 0 the top.
- `sequence` lets every consumer detect frames dropped on the way (a jump); `gap` reports data lost before the frame was made.

**Zero span.** `spectrum.span` 0 is zero span: the level at the center frequency against time. The trace frame's `x` is
`Grid{0, sweep_time, count}` in `s` — `count` the frame's points, `sweep_time` the `spectrum.sweep_time` value the sweep ran
under — with one channel per trace in the level unit. The provenance carries the settings of the sweep as always (§6.2),
`sweep.span` 0 and `sweep_time` among them. A plugin whose device has no native zero span offers it from IQ: the receiver
measures the level at the center — its LO may sit outside the window, as the soapy derivation places it to keep the DC
spike out (§3b of plugins/soapy.md) — the level is filtered to the RBW, and the power envelope over the sweep time is
decimated to the points by the detector; the frame is the same. Clients show a zero-span frame of any device the same way,
through the frame's `x` unit only.

### 6.1 Settings sequence

The plugin keeps a counter, starting at 1 after `open`, that it increments whenever a `shapes_data` parameter changes: by a
write, a mode change, or a change it detected on the device. `WriteReport::settings_sequence` and `Sink::changed` carry the
value after the change; a frame carries the value that was current when its sweep started. A client that wrote a setting
ignores frames with a lower value; the first complete frame with the new value is the first valid one.

### 6.2 Provenance

`Frame::provenance` holds the value of every `shapes_data` parameter for that sweep, as the device applied them. The plugin
may take them from its read-back after the last write; it need not query the device per sweep. The values of the parameters
tagged `device.position` travel with them when the device offers them (§5 Position): the position the plugin's copy
holds when the sweep starts (the plugin need not query the device per frame), an entry
without a value carrying `std::monostate`.

### 6.3 IQ streams

A stream of kind `iq` delivers consecutive blocks of complex samples (`std::complex<float>`). The channel's unit states the scale: unit `""` is full scale 1.0, `V` is volts at 50 Ω (the RSA). `x` is a `Grid`
in `s` measured from the start of the stream, so the position of every block is exact; the center frequency and the sample
rate are `shapes_data` parameters in the provenance, tagged `iq.center` and `iq.sample_rate` (§5). When the settings sequence
changes, the stream restarts and `x` starts again at 0. Clients receive IQ frames only when they ask for them (protocol `device.watch`).

For every `iq` stream `S` of a device that carries both tags the server adds the trace stream `S.spectrum` with
`source` `S` and the same channels to the schema it gives its clients ([measurement](measurement.md#spectrum-from-iq)). A
plugin declares no such stream; the relay drops the other server's.

## 7. Schema changes

`schema()` does no device I/O: it returns the schema built from what `open`, `read` and `write` learned. A write that changes
the schema queries what the new schema needs (ranges, choices) before it returns.

Any change of the schema (mode, instance count, channel set, a range or choice list that depends on another setting) sets
`WriteReport::schema_changed`, or makes `acquire` call `sink.schema_changed()`. The runner then calls `schema()` and
`read({})` and reports both to its owner whole.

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

class Clock {             // injectable for tests; clock.hpp
public:
  virtual ~Clock() = default;
  virtual std::chrono::steady_clock::time_point now() const = 0;
};
class SteadyClock final : public Clock {   // now() = std::chrono::steady_clock::now()
public:
  std::chrono::steady_clock::time_point now() const override;
};
class ManualClock final : public Clock {   // tests; thread safe; starts at steady_clock::time_point{}
public:
  std::chrono::steady_clock::time_point now() const override;
  void advance(std::chrono::nanoseconds step);
};

struct WatchdogTiming {              // the watchdog's two spans (§8); the defaults are §8's, a test lowers both so that
  std::chrono::milliseconds heartbeat_span{30'000};   // a call past its expected end reports within milliseconds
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

- Calls return at once; `done` callbacks run on the runner thread and must not block.
- The runner calls `RunnerEvents` and `done` without holding any lock of its own; they may call `DeviceRunner` methods,
  which only enqueue. `close()` and the destructor must not be called on the runner thread.
- **Timed waits** (watchdog, acquire re-call and back-off, sim sweeps) wait at most 10 ms of real time per pass
  (`condition_variable::wait_for`, so a command or close wakes them) and then compare `clock.now()` with their deadline.
  Tests advance a `ManualClock` and wait for the expected event with a real-time limit of 5 s.
- `cancel(op)` of the running action makes `stop_requested()` return `cancel`; of a queued one, it marks it cancelled, and
  the runner thread removes it and calls `done` with `Error{Code::cancelled}`; otherwise it does nothing. No method calls
  `done` or an event on the caller's thread.
- The runner keeps the last settings sequence it saw (`WriteReport`, `Sink::changed`, `Frame`), starting at 1, and emits it
  with values that have no sequence of their own (the reads at start and watch).
- On start the runner thread calls `schema()` and `read({})` and emits `schema(...)`; a failure there emits `closed(error)`.
- `watch()` taking the count from 0 to 1 queues a `read({})` whose result is emitted with `values(...)`, then starts
  `acquire`. `unwatch()` taking it to 0 requests `StopReason::idle`.
- `stop_requested()` returns the first that holds: `close`, `cancel` (the running action), `idle` (count 0, in `acquire`),
  `pause` (a command queued, or `schema_changed()` called, in `acquire`), else `none`. When the count reaches 0 after `acquire` returned on `pause`, the
  runner calls `acquire` once more with `stop_requested()` already `idle` before it goes idle.
- After `closed(error)`, queued and new commands stay queued and are cancelled by `close()`.
- The runner sets `Frame::sequence` before emitting `frame(...)`.
- The runner emits `acquire_started()` before every `acquire` call, so that an owner can time the frames a call delivers.
- `read` results are passed to `done` only; `values` events come from writes, `Sink::changed` and the reads above.
- Commands run in arrival order. While `acquire` runs, a new command makes the runner request `StopReason::pause`, wait for
  `acquire` to return, run every queued command, then call `acquire` again if the watch count is still positive.
- After a successful `write` the runner emits `values(report.changed, report.settings_sequence)` before calling `done`. If
  `report.schema_changed`, it emits `schema(...)` before `values`.
- After a `write` that returned an error other than `disconnected` the device may have taken a part of it, a mode switch
  included: the runner calls `schema()` and `read({})` and emits `schema(...)` before calling `done`, unless it is closing.
- `busy` is exactly what the plugin last reported: emitted on every `busy_until` and `not_busy`. The runner infers nothing.
- **Unresponsive**: a watchdog thread checks the running call. A call of `report`, `busy_until`, `not_busy`, `frame`,
  `changed` or `schema_changed` by the plugin is a heartbeat (`stop_requested()` is not one) that moves the expected end to
  the later of now + 30 s and the last `busy_until` value since the last `not_busy` (across calls); call start counts as the
  first heartbeat. Only the watchdog thread emits `unresponsive`: `since` (the expected end) once when the call passes its expected end
  + 10 s, and `nullopt` at its first pass after the call returned or sent a heartbeat. A call whose last `busy_until` was
  `time_point::max()` is never reported. The runner does not kill threads. The two spans are the runner's
  `WatchdogTiming`: its defaults are the 30 s and 10 s above, and a test lowers both so that an unresponsive call
  reports within milliseconds of real time.
- `acquire` returning without a stop: on success it is called again after 1 s (timed wait), or at once after a write or an
  action, which may have started the device; on `disconnected` the runner closes the device and emits
  `closed(error)`; on another error it logs it with `Host::log` (except an error returned after `close()` was requested) and calls again after
  1 s, doubling to at most 10 s while errors repeat.
- `close()` requests `StopReason::close`, cancels queued commands with `Error{Code::cancelled}`, waits for the running call to
  return, destroys the `Device`, emits `closed(nullopt)` unless `closed(error)` was already emitted, and ends the thread.

## 9. Plugin modules

Plugins are shared libraries (`rfbench_plugin_<name>.so`) loaded into the server process. They are built in this tree, or
with the same toolchain family as the server.

```cpp
inline constexpr std::uint32_t abi_version = 3;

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

- `static Result<std::shared_ptr<PluginLibrary>> PluginLibrary::load(std::filesystem::path const &path)` uses
  `dlopen(path, RTLD_NOW | RTLD_LOCAL)`; a refusal is `Code::unsupported` with a message naming the field and both values.
  Modules are never unloaded (no `dlclose`).
- `Driver &PluginLibrary::driver()` returns the driver, created once and destroyed with `destroy` when the library object is
  destroyed. Every `DeviceRunner` holds the `shared_ptr<PluginLibrary>` of its device, so the code outlives every object it
  made.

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

- The server creates the `Host` before `Driver::open` and hands it to the `DeviceRunner` with the device. The `Progress`
  given to `open` reports to the client that asked to open; `busy_until` there means "opening takes until then".
  `data_directory()` is `$XDG_DATA_HOME/rfbench/<plugin>` (default `~/.local/share/rfbench/<plugin>`; on Windows `XDG_DATA_HOME` when set, else `%LOCALAPPDATA%\rfbench\<plugin>`), created on first use.
- `log_level()` is the lowest level the host keeps, the level `rfb --log-level` chose; a plugin may skip building a message
  below it. At `trace` a plugin wraps the stream it opened with `transport::traced` ([plugin guide](plugin_guide.md#transport)),
  whose lines it logs at `trace`.
- `discover` never opens a port or address that does not match its rules, and never one in `open`. A configured address
  belongs to the plugin whose name is its prefix; that plugin checks it as its plugin document says (by connecting and asking for the identity, or
  from an identity it reads without opening, like the tinySA's sysfs) and lists it when the check passes.

## 11. Serialization

`rfbench/device/json.hpp` (in `rfbench_device`, with nlohmann_json as a PUBLIC dependency)
converts the types of this document as [the protocol](protocol.md#json-encoding-of-model-types) describes. The server uses this
one codec.

```cpp
nlohmann::json to_json(Value const &value);
Result<Value> value_from_json(nlohmann::json const &json, Type type);
Result<Value> value_from_json(nlohmann::json const &json);           // no schema type: number with fraction -> double
nlohmann::json to_json(Values const &values);                        // {id: value}
Result<Values> values_from_json(nlohmann::json const &json);         // {id: value}, without a schema type
nlohmann::json to_json(Schema const &schema);
Result<Schema> schema_from_json(nlohmann::json const &json);
nlohmann::json to_json(Error const &error);
std::string encode_frame(Frame const &frame, std::string_view device,            // binary message of the protocol
                         nlohmann::json const &extra = nullptr);                 // extra: added header fields
Result<std::pair<std::string, Frame>> decode_frame(std::string_view bytes);      // device id and frame
std::string_view enum_name(Code code);                                          // the Code's name in the protocol
std::string format_iso_utc(std::chrono::system_clock::time_point const &time);   // ISO 8601 UTC with microseconds
Result<std::chrono::system_clock::time_point> parse_iso_utc(std::string_view text);
```

## 12. Later additions (additive, not implemented yet)

- **Transmit.** `Stream::direction` (`out` default, `in`); inside `acquire` the plugin pulls queued input frames with
  `std::shared_ptr<Frame const> Sink::take(Id const &stream)` (nullptr when none); `DeviceRunner::send(stream, frame)`
  returns `false` when its bounded queue is full; the runner keeps `acquire` running while input is queued. The protocol gets
  a binary frame from a client to the server and a credit event.
- **Recording of any device.** A `Device` decorator that records calls and `Sink` output with the codec of §11, and a replay
  `Device`, for plugins without a byte stream (SoapySDR, RSA).
