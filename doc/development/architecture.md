# Architecture

The current component plan is the [MVP plan](mvp_plan.md); this document describes the design as it stands.

## Processes

```
 GUI (browser)   scripts   rfb CLI
       └───────────┴─────────┘
                    │ API: JSON-RPC + binary frames over WebSocket (frozen server)
           ┌────────┴─────────────────────────────┐
           │ rfb (engine)                         │
           │ instruments, capability instances,   │
           │ measurements, safety, transport      │
           │ built-in and loaded plugins          │
           └──────────────────┬───────────────────┘
                              │ in process
                       drivers of plugins
```

- The engine links the core targets, and each target is developed and tested in isolation with dependencies that point
  only downwards (§1 of the [MVP plan](mvp_plan.md)); the CTest test `layering` checks the target graph against those
  edges. Plugins link `rfbench_sdk` and `rfbench_transport` and nothing of `core/`.
- The engine owns the instruments it uses ([sessions](../functional/instruments.md#sessions-and-sharing)).
- The JSON-RPC server and the GUI are frozen: built only with `RFBENCH_SERVER=ON`, waiting to return as the web API. The frozen code
  takes no changes and does not follow the ABI work, so `RFBENCH_SERVER=ON` does not compile until it is ported.

## Source layout

| Folder | Contents |
| --- | --- |
| `sdk/` | what a plugin author compiles against: `rfbench_plugin_api` (`plugin.h`), `rfbench_sdk` (`driver.hpp`), and the transport library `rfbench_transport` in `sdk/transport/` |
| `core/dsp/` | `rfbench_dsp`: the spectrum from IQ as pure functions (FFT powers, segment plan, trace detector) |
| `core/host/` | `rfbench_host`: plugin loading and search, `Instrument`, its capability adapters (incl. the `IqSpectrum` derived from IQ), `Result`, installation, log, version |
| `core/acquisition/` | `rfbench_acquisition`: `InstrumentControl`, `InstrumentLifecycle` and its transition table, `Engine`, the epoch, the arbiter, safety, `BufferPool`, `Subscriber` |
| `core/analysis/` | `rfbench_analysis`: markers and measurements over results |
| `core/rfb/` | the engine executable `rfb` |
| `core/server/` | the frozen API server |
| `gui/` | the frozen web GUI (TypeScript), bundled into static files that the engine serves |
| `plugins/` | drivers, one folder per plugin |
| `schema/` | the OpenRPC schema and the code generator |
| `tests/` | unit tests, one executable per target; hardware tests in `tests/hardware/` |

## Plugins

The interface between the engine and a plugin is C: `sdk/include/rfbench/plugin.h` is all a plugin compiles against,
and a plugin can be written in C23 or C++26 and built with GCC 14 or newer. A module exports one function,
`rfbench_plugin_entry`, which returns the plugin's description (`RfbenchPlugin`). The ABI revision
`RFBENCH_PLUGIN_ABI_REVISION` (0 until the freeze) is exchanged both ways: the host carries its revision in
`RfbenchHost.revision`, which the entry point checks first and refuses a host of another one with a logged reason; the
description carries the plugin's revision in `RfbenchPlugin.revision`, and the engine refuses a plugin of another one.
The engine's refusal names both revisions and `rfb devices` lists it; a plugin that refuses the host logs the revision
it was built for.

Within a revision, structures only grow at the end, and each carries `struct_size`: the caller sets it to the size it
was compiled with, and the callee uses only the fields both sizes cover. A change that cannot be made by appending
raises the revision; until the freeze the revision may change freely and nothing is compatible with an older module.
The entry point gets a host for logging, so that a plugin that cannot work here (its vendor library is missing) returns
no description and says why. A driver that asks for isolation loads its vendor library in `open`, never when its module
loads.

Rules the header states in full, in short: text is `const char *`, valid until the next call on the instrument, never a
fixed array; time is `RfbenchTimestamp` (UTC nanoseconds, a femtosecond fraction, the time source); growable arrays of
structures are arrays of pointers; an enumeration value in a result that the engine does not know becomes the UNKNOWN
member of that enumeration and is logged once per instrument and field, and a request value the driver does not know is
refused with `UNSUPPORTED` naming the field. Data travels in an `RfbenchBuffer` (memory of `data`, `capacity_bytes`,
`channels`, `format`, `channel_stride_bytes`, `scale` and `offset`): the engine owns it and the driver only writes; the
formats are CF32, CI16, CI8, F32, I16 and I8, complex and real, with `scale` and `offset` for the integer ones; a trace
delivers its negative peaks as the second channel of its levels buffer.

`RFBENCH_PLUGIN_DEFINE_ENTRY` defines the entry point (and `RFBENCH_PLUGIN_CHECK_HOST` is its revision check), and
`rfbench_add_plugin` in `cmake/plugins.cmake` builds the same sources twice:

- a **module** (`rfbench_plugin_<name>.so`, `.dll` on Windows) that the engine loads at run time
  ([plugin search](#plugin-search));
- a **built-in** plugin (`rfbench_plugin_<name>_builtin`, a static library) whose entry point is named after the
  plugin (`rfbench_plugin_entry_<name>`). `rfbench_link_builtin_plugins(<program> <name>...)` links it into a
  program, with a generated source that records each entry point before `main`.

The engine calls an entry point only after the module's loader has returned, one at a time and outside the lock that
guards the plugin list, and checks the description (size, revision, name, drivers); it refuses a module that is not loadable, is no plugin, returns
a description of another revision, a bad description or a name already taken, and keeps the reason in `plugin_errors()`. `shutdown_plugins()`,
called before `main` returns while every module is still loaded, calls each plugin's `shutdown`, the last added first.
No function of the interface throws or calls back into the registry.

A plugin contributes any of:

- **drivers**: each has a name, discovers the instruments it can reach and opens one, returning an instrument that
  lists the capability IDs it offers and enumerates its capability instances — the concrete ports and channels of a
  class, `{id, index, name, flags}` such as `iq.v1#0 "rx0"` — with `capability_count`, `capability_info` and
  `capability_ops`, which gives the instance's own self with its function table; every call on a capability carries that
  self, so two instances of one class answer differently;
- **SCPI profiles**: data files installed next to the module, which the generic SCPI driver reads (the SoapySDR plugin
  reads its Soapy profiles from next to its own module, which it finds with `dladdr`; the built-in variant has none);
- **measurements**: host implementations registered by measurement ID, with the capability IDs they need.

What a plugin adds beyond the schema (device settings, its own measurements) describes itself: a descriptor gives each
setting's or parameter's name, type, unit, range or allowed values and help text. The API has generic calls that list
descriptors and get, set or run by name, and clients build their objects from the descriptors at run time. Device
operations with no value (a zero, an autoset, a force trigger) are described among the settings with type
`RFBENCH_VALUE_ACTION` and run by name; running one is a control call on the driver. The acquisition layer does not arbitrate
actions yet: they reach the driver through the host's `DeviceSettings.run`, without the epoch and mode-change checks a set gets
(plan §6, S5d). A driver reports what the device did
by itself through `RfbenchHost.event`, which names the capability instance the event concerns (or the whole instrument).
The `sim` plugin is the reference device: beyond its fixed spectrum, IQ and dual-source instruments it opens an
instrument from a scenario — JSON in the address, in a file, or the built-in `sim:scenario` — that names its capability
instances, limits, signals, device settings, actions and faults (timeouts, a disconnect after N calls or N blocks, a bad
reply, an output that applies above the ask); the parser validates every key and value and refuses what it does not know,
naming the key.

## Capabilities in code

Each capability of the [instrument model](../functional/instruments.md) is a C structure of function pointers with a
versioned ID (`spectrum.v1`) in `sdk/include/rfbench/plugin.h`, written by hand until the code generator of step 12
produces it from the schema. A published capability keeps its meaning: a change in meaning makes a new version with a new ID, a driver may
offer several versions, and the engine adapts an older version to the newer one where it can, so a plugin built against
`spectrum.v1` keeps working when `spectrum.v2` appears. Within a version, a capability's function table and settings
grow only at their end, like every structure. C++ wrappers serve both sides: a driver author implements a C++
class and the header-only `driver.hpp` fills the C tables (exceptions become `RFBENCH_ERROR_INTERNAL`), and the engine
calls the capability through the C++ objects of `instrument.hpp` (`Instrument`, `Spectrum`, `Iq`, `SignalSource`,
`Waveform`, `PowerSensor`, `SParameters`, `DeviceSettings`), which address a capability by its class and instance number
(`Instrument::capabilities()` lists the instances). `waveform.v1` (an oscilloscope's triggered multi-channel record with
per-channel scale and offset, a time axis and segments with their timestamps) and `power_sensor.v1` (an absolute reading
at a frequency) are the ABI of plan §2.1's new classes, implemented in the simulator until hardware arrives; `s_parameters.v1` (a
VNA's complex S-parameters over a frequency sweep, one CF32 channel per parameter) follows the same way. The host maps
an enumeration value of a result that it does not know to the enumeration's UNKNOWN member and logs it once per
instrument and field. Settings go
through one call per capability that takes the requested settings, with a bit for each group to change, and returns
every setting as applied, so that drivers can apply coupled settings in the order the device needs. The header states
the rules for threads, memory and errors.

## Results and buffers

The memory model of plan §2.2 has zero copies from the driver to the consumer. Per instrument, `InstrumentControl` owns a
`BufferPool` (`buffer_pool.hpp`) with a fixed byte budget: `try_acquire` never waits, reuses a released block by best fit — a freed
big block serves a later smaller request — and releases its free blocks to the system until a wanted size that none of them fits
makes room in the budget, so a changed block size never exhausts the pool for good; it returns nothing when even that does not fit.
Blocks start on a 64-byte boundary and return to the pool through a release that allocates nothing and cannot throw; the pool's
state lives on in that release, so a block may outlive the pool. The
control thread leases a block, hands it to the driver through the capability's `RfbenchBuffer`, and closes the block and the
sanitized metadata into an immutable `Result` (`result.hpp`) that owns the block and returns it to the pool when the last owner lets
go. The `Result` is a `ResultHeader` (capability instance, settings generation, timestamp with its source, flags, unit,
calibration state) plus the metadata of the class that produced it — one small group per class (`spectrum`, `iq`,
`waveform`, `power`), not one fat struct; the variant is as large as its largest group, so a new class grows the results of
every class only when its group is the largest yet — and `std::span`
views of the channels; a channel is a strided view, and the AUTO_PEAK trace keeps its
negative peaks in channel 1. A waveform record adds the segment dimension (channel c of segment s starts at the channel's bytes
plus `segment_stride_bytes` × s, with the per-channel descriptions and the trigger time of every segment as owned copies) and a
power reading closes as a `Result` with no data block at all. Subscribers and waiting acquires get the same `std::shared_ptr<Result const>`, so the address the
driver wrote is the address the consumer reads; the engine's trace-mode fold writes its result over the sweep in the same block.

When the pool is exhausted the producer drops the trace — it never blocks, and on the hot path it allocates no sample memory
outside the pool, only the small bookkeeping of a result (its pool reference, header strings and shared handle, the queue node) —
and marks the next delivered `Result` with `RFBENCH_RESULT_GAP`. `Subscriber` (`subscriber.hpp`) is a consumer's queue with two
policies: `latest` holds one result and counts the replaced ones, `lossless(n)` holds n and drops the oldest on overflow, telling
it with `RFBENCH_RESULT_GAP` on the next delivered result and a skipped counter. Publishing takes the queue's mutex, wakes its
condition variable and never waits for the reader; there are no lock-free structures.

## Instrument lifecycle

An instrument lives in the states of plan §2.6 — Closed, Opening, Open, Busy, Streaming, Disconnected, Hung, Closing — and the transition table of
`core/acquisition/instrument_lifecycle.hpp` is the single source of their rules: a data table with one rule per (state, call) pair, its outcome and
the state the call enters. `InstrumentControl` enforces it, so every user call meets a defined outcome and nothing ever hangs or throws across the API:
a refused call answers at once on its own thread with `RFBENCH_ERROR_WRONG_STATE` (a closed or closing instrument) or `RFBENCH_ERROR_DISCONNECTED` (the
device is gone); `RFBENCH_ERROR_TIMEOUT` stays an acquire's runtime answer, not a state's. A request that was accepted and that a close then
overtakes answers `RFBENCH_ERROR_ABORTED`, because closing is the engine aborting everything it had taken. The fire-and-forget calls `abort`,
`remove_subscriber`, `release` and `close` are allowed in every state and never answer with an error. A driver call that fails `DISCONNECTED` moves
the instrument to Disconnected, from which only `close` (or an `Engine` reopen) takes it, and once Closing begins nothing pulls the instrument back
out of it.

A driver call that never returns is the failure review §3.6 feared, and the watchdog answers it: a call that runs past ten times
the timeout it carries, with a floor of 1 s, moves the instrument to Hung. Every driver call is given the budget of what it does, so no
healthy path trips it: a round is timed with the acquire slice, and the calls a round still contains — a stream start, a settings read,
a second acquire after the block grew, a derived spectrum's retune — widen the running call's deadline to their own budget first. The
watchdog watches one call ID and its deadline at a time, so the end of a call, the start of the next, or a deadline its own round
extended in the watchdog's gap cancels the verdict. It declares Hung, answers the caller of the request that hung, and fails every
waiting acquire and queued request as if the device were gone, and abandons the control thread where it stands: a driver that returns
late from a hung call delivers nothing more — its request is answered (no caller is ever left hanging, and no answer is ever doubled),
and the wrapper runs no aftermath at all: no mode-switch outputs-off, no identity or capabilities re-read, no publish to a subscriber
after close; the wrapper touches the leaked library no more, and any driver call the late round still makes inside its own call belongs
to the call that hung — outside the watchdog's and the aborter's reach like it. The driver instance is leaked on
purpose and the `InstrumentControl` pins itself, so the parked thread keeps valid memory if the call ever returns; a `close` that
a hang answer's callback makes from the watchdog thread returns at once: it cannot join itself, and waiting for a close another
thread runs there would stop that close from joining the watchdog. Nothing may
reach the stuck library again — outputs cannot be switched off and that is logged as an error, not hidden — and `close` of a Hung
instrument returns at once without joining the abandoned thread — it detaches it, so even the process exit does not wait — taking
the state to Closed so the `Engine` frees the address. Only a control no `shared_ptr` owns cannot pin itself, and its `close` waits
for the abandoned call to return rather than free memory that thread may still write: a driver stuck forever then keeps the destructor
waiting, which is the truth of a stuck library without process isolation, and better than a use-after-free. Close that races the watchdog
waits for the call's outcome, never longer than the watchdog limit, and takes the Hung path if the call crosses it. The watchdog measures
the calls made through the engine's
driver-call wrapper — the sweeps, the acquires and every settings call; the few engine-internal calls that run outside a wrapper
(the mode-switch kill, the outputs-off and stream stops at close) sit outside its reach, and a driver that hangs in one of those
waits for the process isolation of the plan's later step. Isolating hung drivers in a child process is that step (before S8b),
not built; the sim's scenario faults `hang_calls` and `hang_control_calls` park a data call and a settings call until the test
releases them, which is how `tests/ut_scenarios.cpp` proves close and shutdown return within limits and the hung request's caller
is answered.

`Engine` (`core/acquisition/engine.hpp`) is the one place that opens and closes instruments: it holds each address exactly once, answers a second
open of a held address — also one still Opening — with `RFBENCH_ERROR_IN_USE` and one whose close is running with `RFBENCH_ERROR_BUSY`, closes
idempotently, and on shutdown closes its instruments in the reverse order of opening with every output switched off first, which
`InstrumentControl::close` already does before the driver closes. A disconnect during a sweep, a stream or a configuration leaves the instrument Disconnected and its handle keeps the
address; `Engine::reopen` closes the dead handle and opens the address again, switching the outputs off on the returned device before any other
call reaches it. A Hung instrument cannot be reopened — its library is stuck in the leaked call and a fresh open would wait behind it — so
Hung is final for that instrument object and only a process restart, or driver isolation, clears its address. There is no background reconnect:
reopening is an explicit call. The sim's scenario fault `until_reopen` moves a device's return
to a later open of the address, so the whole cycle runs deterministically; the tests are one parameterized case per pair of the table on a gated
fake driver (`tests/ut_lifecycle.cpp`) and the §2.6 scenarios per capability class through the Engine.

## Transport library

`rfbench_transport` (`sdk/transport/`) is a static library of byte streams that plugins link; the core does not use
it. A `Stream` has `write`, `read_until` (a delimiter and a timeout) and `discard_input`. Its implementations are
`SerialPort` (POSIX, raw mode, opened exclusively), `record`, which wraps a stream and appends every write and read to a
JSON Lines file, and `replay`, which serves such a file to the driver that made it: a write must equal the recorded one,
a read returns the recorded reply at once, and a read with no reply recorded next times out as a silent device does.
`TcpSocket` (a raw socket, connected with a timeout, without Nagle's delay) is a stream like the serial port, so its
sessions are recorded and replayed the same way. `list_usb_serial_ports` reads the USB IDs, serial number and product
string of `ttyACM*` and `ttyUSB*` from sysfs without opening a port, so that a driver opens only ports with its own IDs,
and `list_usb_devices` does the same for every USB device. A driver reads a reply in slices of 10 ms and looks at its
abort flag between them. `ChildProcess` runs a program that a driver needs to reach its device (LibreVNA-GUI as a SCPI
server), with the parent-death signal so that it ends with the thread that started it, also when the engine is killed.

`Scpi` (`scpi.hpp`) is the core of the generic SCPI driver: commands, queries, the instrument's errors and completion
by polling over any stream, every wait in slices of 10 ms that end at the driver's abort. A command is followed by the
error query; a query without a reply in time is checked against the errors, so that a refused query fails at once as a
device error. Completion is polled (`poll` repeats a query until its expected reply) instead of a blocking `*OPC?`. What
differs between instruments is data in a `ScpiDialect`: the terminator, the error query and whether it reads the error
queue (`SYST:ERR?`) or only the event status register (`*ESR?`), and the reply timeout. The SCPI profiles of the
[roadmap's step 16](../roadmap.md#phase-2-breadth) fill a `ScpiDialect` and map capabilities to commands; a driver for
a dialect a profile cannot express, as the LibreVNA's, is C++ on top of `Scpi`.

## Isolated drivers

A driver runs in the engine's process. The `RFBENCH_DRIVER_ISOLATE` flag of its description reserves the right to run
in a separate process reached over a protocol; the engine ignores the flag today. The RSA driver already sets it: the vendor
library keeps process-wide state (one analyzer per process), so its isolation is asked for and not yet given.

## Threads and performance

A device takes one command at a time, so each instrument has one **control thread** that owns its commands; drivers
need no locking of their own for control. Everything else runs in parallel:

- a driver declares whether its library allows reads while a control call runs (`RFBENCH_INSTRUMENT_CONCURRENT_READ`:
  SoapySDR does, the RSA API does not), and the engine serializes the two only when it does not; the read itself runs on
  the thread that asks for it. A dedicated stream thread that reads into pool buffers is the plan of §2.3 and not built
  yet. The SoapySDR driver shares its stream itself: a read holds it for one `readStream` call of at most 10 ms, a
  control call that changes the stream takes it between two such calls, and the read waits meanwhile in steps of 1 ms
  that keep to its timeout and abort;
- results are reference-counted (`std::shared_ptr<Result const>`) and shared without copies between the sweep and the
  subscriber queues;
- the deferred parallel work — a work-stealing DSP pool, SIMD FFTs and the GPU backend
  ([D9](../roadmap.md#open-decisions)) — is in the [plan's deferred list](mvp_plan.md#8-deferred-with-a-trigger-and-an-extension-point),
  with the triggers that bring it back.

Control steps are bounded: waiting for data takes at most 10 ms at a time, a large transfer (a long trace over GPIB or
USB serial, a binary block from a slow instrument) is read in chunks with queued aborts and changes served between
them, a sweep's completion is polled (status byte, event register) or signalled (service request) instead of waited for
with `*OPC?`, and an abort travels on the protocol's out-of-band channel (the HiSLIP asynchronous channel, the VXI-11
abort channel, the USBTMC control endpoint); a raw socket or a serial port gets the instrument's abort command between
steps. The driver's `abort` itself must not block (plugin.h): the engine repeats it every 10 ms on a thread that holds the
instrument's lock, and a blocking abort would stall the whole engine behind it. A blocking driver call (connecting to an RSA, restarting its stream after a setting change, a SCPI reply that has
not started) keeps the control thread for its own duration; the instrument reports itself `busy` meanwhile (`sweeping` while it only sweeps), and queued
requests run afterwards. A driver restarts its acquisition itself when a setting needs it (every setting on the RSA, and on an
SDR through the SoapySDR driver, since a SoapySDR module does not say which samples follow a retune), drops the samples taken before the change, and marks each block with the generation of the
settings it was taken with. A spectrum driver whose start inside acquire is longer than a healthy acquire slice (the RSA enables
the spectrum and runs the device) declares a `start` in its `spectrum.v1` table: the engine calls it, with a call's own budget,
before the first acquire after open and after every configure or settings read, which may all have halted the sweep (plugin.h). The throughput targets are in
[interfaces](../functional/interfaces.md#performance-targets).

`InstrumentControl` (`instrument_control.hpp`) is that control thread and the core of an open instrument: the request
queue, the epoch and arbiter, the lifecycle, the watchdog, the safety limit and the `BufferPool`. Around it stand the
capability controllers, one class per capability and one controller per instance the driver declares
(`capability_controllers.cpp`): `SpectrumController`, `IqController`, `WaveformController`, `PowerSensorController` and
`SParametersController` stream results from the pool to their `Subscriber` queues and waiting acquires — every class reaches consumers the way
traces always did — and `SignalSourceController` and `DeviceSettingsController` queue their calls; the stimulus of `SParametersController` is held to the maximum output level like a source level. A consumer
addresses a class by instance through `control->spectrum(i)`, `iq(i)`, `waveform(i)`, `power_sensor(i)`, `s_parameters(i)`, `signal_source(i)` or
`device_settings(i)`; the answer is nullptr when the instrument has no such instance, and a controller lives as long as
the core, also after close, so a refused call still answers with the state's error.

Adding a capability class means writing its controller and naming it in the core: a row of the registration table, a
forward declaration and a typed accessor per instance in `instrument_control`; the control thread, the queue, the epoch,
the lifecycle, the watchdog and the safety limit themselves do
not change. A controller needs: the class ID it serves and its host capability handle (the core takes the handle back at
close and the controller answers by state from then on); lifecycle-and-epoch-gated queueing of the class's calls through
the core's queue and driver-call wrapper; and, if it streams, one `round()` that takes one result from the driver inside
the wrapper (its watchdog budget, abortable), an `active()` gate on the class's and the instance's ACTIVE flags, and the release of its
handles. Work one class's call owes another — a device setting reads the signal source's level for the safety rules, and reloads the
spectrum's generation after a change — goes through the core's accessors; the core is the one place that names every class, and it also
knows which instrument has a native spectrum. The core's scheduler round-robins the streaming controllers: while anybody waits for a class's results, its
controller gets a slice of at most 100 ms, then the queue and the other classes are served again, so a long sweep never
holds the thread from a configure or from another class; a stream in its retry pause is slept through, not spun on. A class or instance
whose ACTIVE flag is off is not polled: its subscribers
are paused, its acquires fail at once with `RFBENCH_ERROR_WRONG_MODE` (review §3.6 pt 1), and a driver stream it leaves running is
stopped; a mode switch that turns it
back on resumes the subscriptions that stayed attached, on a freshly started stream. A round passes silently — nobody is failed — when a slice did not
finish, when the pool has no free block (the next delivered result then carries `RFBENCH_RESULT_GAP`), or when the result
came in a stale settings generation; each controller watches its class's generation and reloads its settings on a
mismatch. A result carries the metadata group of its own class only (the variant in `result.hpp`), read through the
`spectrum()`, `iq()`, `waveform()` and `power()` accessors; the variant is as large as its largest group.

The core holds the instrument's maximum output level and runs the fixed safety rules of plan §2.4
on the control thread, where nothing else can change the instrument between a check and a call, over every source
configure and over every device setting flagged `RFBENCH_SETTING_OUTPUT`: a level above the limit, NaN included, is
refused, switching an output on at a level above the limit or at a level the engine cannot read is refused with the
engine's own `safety_limit_status`, and a device that applied a state over the limit with its output on gets its
outputs switched off and the request fails the same way — for a device setting the level the engine knows is the
instrument's signal source's. `outputs_off` queues the driver's `outputs_off` as the
engine's own request after those queued before, so that a request of the leaving controller cannot switch an output on
after it. After every driver call it asks the instrument whether the driver reported a mode switch; when it did, the
engine switches every output off first — unless the configure or set that switched modes itself asked to switch an
output on at a guarded level and applied it, which is the state its requester wants; a failed asked call verified
nothing and gets the kill — then reads the
identity, tells the controllers which classes are active now, and hands the capabilities usable now to the listener the
owner gave it. An instrument that has
`iq.v1` and no `spectrum.v1` gets the engine's `IqSpectrum` (`derived_spectrum.hpp`) from `Instrument`, a `spectrum.v1`
built with the tables of `driver.hpp`, so that the controllers, the server and the GUI handle it as any other
spectrum; its streaming is gated by `iq.v1`'s ACTIVE flag, since it is the IQ stream, and a mode switch that leaves it unpolled stops
that stream through the table's optional `stop`, so no class keeps a driver stream running that nothing polls. It retunes segment by segment and reads the samples in `acquire`, on the control thread, in reads no longer
than the segment needs, and computes each segment there with pocketfft (header-only, single-threaded, the frames of a
segment in one batched call). A retune, which restarts the SoapySDR driver's stream, takes 30 to 135 ms, far longer than the
computation of a segment, so no thread pool is used yet; the stream thread and the DSP pool are on the
[plan's deferred list](mvp_plan.md#8-deferred-with-a-trigger-and-an-extension-point). The trace modes are applied by the
spectrum controller to the traces of every `spectrum.v1`, on the control
thread, because the cost of a fold is far below that of a sweep. Its settings generation is its own: it grows with every change of its
settings and of the IQ settings by others, its own retunes keep it, and it drops blocks of another IQ generation than
the one it tuned. A device setting is a request like the others (`describe`, `get`, `set`);
a change reads the spectrum settings back afterwards, so that the thread knows the new
settings generation and drops the traces of the old one, and `IqSpectrum` reads the IQ settings back at every configure,
so that a change of the stream by a device setting starts its own new generation. Requests from any thread
queue and run in order, and their answers come back through done callbacks, which run on the control thread and which
an event loop posts to itself; results reach consumers only through `Subscriber` queues that the reader drains with
`next(timeout)` on its own thread, so the control thread never runs a consumer's code. Each request carries its client,
so a client can abort its own, and an abort fails the waiting acquires of every class. A second thread repeats
the driver's abort every 10 ms until the aborted call returns. A third thread is the watchdog: a driver call that runs
past ten times the timeout it carries (never below 1 s) moves the instrument to Hung — see
[instrument lifecycle](#instrument-lifecycle). Closing refuses new requests, aborts the running call, joins the threads,
switches every output off, stops a running IQ stream and then closes the driver (plan §2.3's order).

Every request that changes the instrument is stamped with the control epoch of its submission and checked against the
`ControlArbiter` on the control thread before it touches the driver: a request of an old epoch, or from a client that may
not configure, fails with `RFBENCH_ERROR_IN_USE` and does not reach the driver. The MVP's implementation `ExclusiveControl`
holds one controller per instrument, and any client may change an instrument that has no controller yet. A `take` with
force and a `release` raise the epoch, fail the queued changes the arbiter no longer allows and put an outputs-off ahead of
the queue, so it runs before any request of the new epoch. A read-modify-write of the settings is one such request
(`update_settings`), so that nothing runs between its read and its write. Reads, acquires and the engine's own
`outputs_off` need no control.

The frozen API server (`rfbench_server`, Boost.Beast, built only with `RFBENCH_SERVER=ON`) has one event loop thread
for its connections, sessions and instrument registry. The control threads' callbacks post their results into it, and
discovering, opening and closing instruments, which may take seconds, run on one worker thread that keeps them in
order, so the loop never waits for a device. The same port serves the GUI's files over HTTP from
`<datadir>/rfbench/gui`, found relative to the executable like the plugins; a path that resolves outside that directory
gets 404. With a certificate, every connection on the port is TLS (Beast's `ssl_stream` over OpenSSL, TLS 1.3, no
session tickets), so a session holds a plain or a TLS WebSocket and the code that reads and writes it visits either.
`session.hello` reads the token store at every call on the loop thread, so that `rfb token`, a separate process, takes
effect at once.

## Plugin search

The engine loads every `rfbench_plugin_*.so` (`.dll` on Windows) file in `<libdir>/rfbench/plugins` of its own
installation, found relative to its executable, then in the user's plugin directory (`$XDG_DATA_HOME/rfbench/plugins`, or `~/.local/share/rfbench/plugins`; other platforms
follow when they are supported), then any `--plugin-path` directory. On a name clash the built-in plugin
wins, then the installed one, then the user's, so that a user directory cannot replace a plugin of the installation. A
refused module stays listed with its reason. Other files there are plugins' own dependencies, found next to the module
that needs them and never in the current folder.

## Logging

The engine and every driver log through the core's logger, each message tagged with its instrument. The log goes to
stderr, above the level threshold that `rfb --log-level` sets. A log file and log messages over the API return with
the web API.

## Targets

The engine and plugins are built for 64-bit targets; the plugin structures are laid out without padding there.

## Units and time

Frequencies are `double` Hz, levels are `double` in the unit their name says, times are `RfbenchTimestamp`: UTC
nanoseconds, a femtosecond fraction of the nanosecond for the rates where a nanosecond is already too coarse, and the
source of the time (unknown, host clock, instrument clock, GNSS reserved).

## Platform code

Platform-specific code lives in `core/host/library.cpp` (loading modules) and, as it grows, in files named after the
platform service they wrap; no other file uses `#ifdef _WIN32`.
